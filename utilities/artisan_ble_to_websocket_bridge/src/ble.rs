//! BLE NUS client for Windows (WinRT via `btleplug`).
//!
//! The firmware advertises the Nordic UART Service. We subscribe to TX
//! (notifications), write `READ` to RX, and parse the `0,ET,BT,heat,fan` line
//! that comes back. Notifications are chunked at MTU-3, so the link keeps a
//! byte buffer and extracts complete CR/LF-terminated lines.

use std::pin::Pin;
use std::time::Duration;

use anyhow::{bail, Context, Result};
use async_trait::async_trait;
use btleplug::api::{
    Central, Characteristic, Manager as _, Peripheral as _, ScanFilter, ValueNotification,
    WriteType,
};
use btleplug::platform::{Adapter, Manager, Peripheral};
use futures_util::{Stream, StreamExt};
use tokio::time::{timeout, Instant};
use uuid::Uuid;

use crate::config::Options;
use crate::link::Tc4Link;
use crate::tc4::{parse_status_line, Tc4Status};

const NUS_SERVICE: &str = "6e400001-b5a3-f393-e0a9-e50e24dcca9e";
const NUS_RX: &str = "6e400002-b5a3-f393-e0a9-e50e24dcca9e";
const NUS_TX: &str = "6e400003-b5a3-f393-e0a9-e50e24dcca9e";

type NotificationStream = Pin<Box<dyn Stream<Item = ValueNotification> + Send>>;

pub struct BleLink {
    opts: Options,
    adapter: Adapter,
    peripheral: Peripheral,
    rx: Characteristic,
    notifications: NotificationStream,
    buffer: Vec<u8>,
}

impl BleLink {
    pub async fn connect(opts: &Options) -> Result<Self> {
        let manager = Manager::new().await.context("initialise BLE manager")?;
        let adapters = manager.adapters().await.context("list BLE adapters")?;
        let adapter = adapters
            .into_iter()
            .next()
            .context("no Bluetooth LE adapter found")?;

        let peripheral = find_peripheral(&adapter, opts).await?;
        let (rx, notifications) = attach(peripheral.clone(), opts).await?;

        Ok(Self {
            opts: opts.clone(),
            adapter,
            peripheral,
            rx,
            notifications,
            buffer: Vec::new(),
        })
    }

    async fn reconnect(&mut self) -> Result<()> {
        self.peripheral.disconnect().await.ok();
        let peripheral = find_peripheral(&self.adapter, &self.opts).await?;
        let (rx, notifications) = attach(peripheral.clone(), &self.opts).await?;
        self.peripheral = peripheral;
        self.rx = rx;
        self.notifications = notifications;
        self.buffer.clear();
        Ok(())
    }

    async fn ensure_connected(&mut self) -> Result<()> {
        let connected = self.peripheral.is_connected().await.unwrap_or(false);
        if connected {
            Ok(())
        } else {
            self.reconnect().await
        }
    }

    async fn write_bytes(&mut self, data: &[u8]) -> Result<()> {
        self.peripheral
            .write(&self.rx, data, WriteType::WithoutResponse)
            .await
            .context("write NUS RX")
    }

    /// Pop one CR/LF-terminated line from the notification buffer.
    fn take_line(&mut self) -> Option<String> {
        let end = self
            .buffer
            .iter()
            .position(|byte| *byte == b'\n' || *byte == b'\r')?;
        let line: Vec<u8> = self.buffer.drain(..=end).collect();
        Some(String::from_utf8_lossy(&line).trim().to_owned())
    }
}

#[async_trait]
impl Tc4Link for BleLink {
    async fn read_status(&mut self) -> Result<Tc4Status> {
        self.ensure_connected().await?;
        self.write_bytes(b"READ\n").await?;

        let deadline = Instant::now() + self.opts.read_timeout();
        loop {
            while let Some(line) = self.take_line() {
                if line.is_empty() {
                    continue;
                }
                if let Some(status) = parse_status_line(&line) {
                    return Ok(status);
                }
            }

            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                bail!("timeout waiting for TC4 status");
            }
            match timeout(remaining, self.notifications.next()).await {
                Ok(Some(notification)) => self.buffer.extend_from_slice(&notification.value),
                Ok(None) => bail!("BLE notification stream ended"),
                Err(_) => bail!("timeout waiting for TC4 status"),
            }
        }
    }

    async fn send_line(&mut self, line: &str) -> Result<()> {
        self.ensure_connected().await?;
        let mut data = line.trim().as_bytes().to_vec();
        data.push(b'\n');
        self.write_bytes(&data).await
    }
}

async fn attach(
    peripheral: Peripheral,
    opts: &Options,
) -> Result<(Characteristic, NotificationStream)> {
    timeout(Duration::from_secs(10), peripheral.connect())
        .await
        .context("BLE connect timeout")??;
    peripheral
        .discover_services()
        .await
        .context("discover GATT services")?;

    let tx_uuid = Uuid::parse_str(NUS_TX)?;
    let rx_uuid = Uuid::parse_str(NUS_RX)?;
    let characteristics: Vec<Characteristic> = peripheral.characteristics().into_iter().collect();

    let tx = characteristics
        .iter()
        .find(|characteristic| characteristic.uuid == tx_uuid)
        .cloned()
        .with_context(|| format!("NUS TX characteristic {NUS_TX} not found"))?;
    let rx = characteristics
        .iter()
        .find(|characteristic| characteristic.uuid == rx_uuid)
        .cloned()
        .with_context(|| format!("NUS RX characteristic {NUS_RX} not found"))?;

    peripheral
        .subscribe(&tx)
        .await
        .context("subscribe to NUS TX")?;
    let notifications = peripheral
        .notifications()
        .await
        .context("open NUS TX notification stream")?;

    tracing::info!(name = opts.name, "BLE NUS connected");
    Ok((rx, notifications))
}

async fn find_peripheral(adapter: &Adapter, opts: &Options) -> Result<Peripheral> {
    adapter
        .start_scan(ScanFilter::default())
        .await
        .context("start BLE scan")?;
    tokio::time::sleep(Duration::from_secs(2)).await;

    let wanted_address = opts
        .address
        .as_ref()
        .map(|address| address.trim().to_ascii_uppercase());
    let nus_service = Uuid::parse_str(NUS_SERVICE)?;

    let mut seen = Vec::new();
    let mut chosen = None;

    for peripheral in adapter
        .peripherals()
        .await
        .context("enumerate BLE peripherals")?
    {
        let Ok(Some(properties)) = peripheral.properties().await else {
            continue;
        };

        let address = properties.address.to_string().to_ascii_uppercase();
        let name = properties.local_name.clone().unwrap_or_default();
        seen.push(format!("{name} [{address}]"));

        let address_match = wanted_address
            .as_deref()
            .map(|wanted| wanted == address)
            .unwrap_or(false);
        let name_match = properties
            .local_name
            .as_deref()
            .map(|local_name| local_name.eq_ignore_ascii_case(&opts.name))
            .unwrap_or(false);
        let service_match = properties
            .services
            .iter()
            .any(|service| *service == nus_service);

        let matched = if wanted_address.is_some() {
            address_match
        } else {
            name_match || service_match
        };

        if matched {
            chosen = Some(peripheral);
            break;
        }
    }

    adapter.stop_scan().await.ok();

    chosen.with_context(|| {
        format!(
            "no matching BLE device (name {:?}, NUS service); discovered: [{}]",
            opts.name,
            seen.join(", ")
        )
    })
}
