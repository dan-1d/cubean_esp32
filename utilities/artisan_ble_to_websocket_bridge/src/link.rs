//! TC4 input abstraction.
//!
//! The poller owns a [`Link`]; the WebSocket server never touches the BLE
//! peripheral directly. This keeps all access to the TC4 stream sequential and
//! lets the Linux build compile and test the bridge without `btleplug`/DBus.

use anyhow::Result;
use async_trait::async_trait;

use crate::config::Options;
use crate::dummy::DummyLink;
use crate::tc4::Tc4Status;

#[async_trait]
pub trait Tc4Link: Send {
    /// Poll for one status sample (writes `READ` to the BLE link).
    async fn read_status(&mut self) -> Result<Tc4Status>;

    /// Write one TC4 command line (without terminator).
    async fn send_line(&mut self, line: &str) -> Result<()>;
}

pub enum Link {
    Dummy(DummyLink),
    #[cfg(windows)]
    Ble(crate::ble::BleLink),
}

impl Link {
    pub async fn connect(opts: &Options) -> Result<Self> {
        if opts.dummy {
            return Ok(Self::Dummy(DummyLink::new()));
        }

        #[cfg(windows)]
        {
            Ok(Self::Ble(crate::ble::BleLink::connect(opts).await?))
        }
        #[cfg(not(windows))]
        {
            anyhow::bail!("BLE input requires the Windows build; use --dummy on this platform")
        }
    }

    pub fn kind(&self) -> &'static str {
        match self {
            Self::Dummy(_) => "dummy",
            #[cfg(windows)]
            Self::Ble(_) => "ble",
        }
    }
}

#[async_trait]
impl Tc4Link for Link {
    async fn read_status(&mut self) -> Result<Tc4Status> {
        match self {
            Self::Dummy(link) => link.read_status().await,
            #[cfg(windows)]
            Self::Ble(link) => link.read_status().await,
        }
    }

    async fn send_line(&mut self, line: &str) -> Result<()> {
        match self {
            Self::Dummy(link) => link.send_line(line).await,
            #[cfg(windows)]
            Self::Ble(link) => link.send_line(line).await,
        }
    }
}
