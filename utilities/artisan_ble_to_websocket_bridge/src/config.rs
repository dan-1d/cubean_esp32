//! Command-line options shared by the server and poller.

use std::time::Duration;

use clap::Parser;

#[derive(Debug, Clone, Copy, PartialEq, Eq, clap::ValueEnum)]
pub enum Units {
    C,
    F,
}

impl Units {
    pub fn as_command(self) -> &'static str {
        match self {
            Units::C => "C",
            Units::F => "F",
        }
    }

    pub fn as_str(self) -> &'static str {
        self.as_command()
    }
}

/// Bridge CuLink's TC4/BLE stream into Artisan Scope's WebSocket device.
#[derive(Debug, Clone, Parser)]
#[command(
    name = "artisan-ble-to-websocket-bridge",
    version,
    about = "Bridge CuLink TC4 data from BLE NUS to Artisan Scope's WebSocket device"
)]
pub struct Options {
    /// WebSocket bind address (Artisan connects to this host).
    #[arg(long, default_value = "127.0.0.1")]
    pub host: String,

    /// WebSocket bind port (set the same port in Artisan's WebSocket device).
    #[arg(long, default_value_t = 8765)]
    pub port: u16,

    /// Advertised BLE name to connect to.
    #[arg(long, default_value = "CUBEAN_ESP32")]
    pub name: String,

    /// Optional BLE address, e.g. F4:12:FA:11:22:33 (overrides name matching).
    #[arg(long)]
    pub address: Option<String>,

    /// Poll the TC4 link at this interval.
    #[arg(long, default_value_t = 200)]
    pub poll_ms: u64,

    /// Report -1.0 for temperature when the last sample is older than this.
    #[arg(long, default_value_t = 2000)]
    pub stale_ms: u64,

    /// Temperature unit requested from the firmware and published to Artisan.
    #[arg(long, value_enum, default_value_t = Units::C)]
    pub units: Units,

    /// Translate Artisan `setControlParams` commands to TC4 OT1/OT2/etc.
    #[arg(long, default_value_t = false)]
    pub control: bool,

    /// Synthesize TC4 data; no BLE hardware required (works on Linux too).
    #[arg(long, default_value_t = false)]
    pub dummy: bool,

    /// Time to wait for the reply to a TC4 `READ` after polling.
    #[arg(long, default_value_t = 400)]
    pub read_timeout_ms: u64,

    /// Delay before retrying the BLE connection/poll after an error.
    #[arg(long, default_value_t = 3000)]
    pub reconnect_ms: u64,

    /// Log filter (env-filter syntax); RUST_LOG overrides this.
    #[arg(long, default_value = "info")]
    pub log: String,
}

impl Options {
    pub fn poll_interval(&self) -> Duration {
        Duration::from_millis(self.poll_ms.max(20))
    }

    pub fn stale_after(&self) -> Duration {
        Duration::from_millis(self.stale_ms)
    }

    pub fn read_timeout(&self) -> Duration {
        Duration::from_millis(self.read_timeout_ms.max(50))
    }

    pub fn reconnect_delay(&self) -> Duration {
        Duration::from_millis(self.reconnect_ms.max(200))
    }

    pub fn ws_url_hint(&self) -> String {
        format!("ws://{}:{}/", self.host, self.port)
    }
}
