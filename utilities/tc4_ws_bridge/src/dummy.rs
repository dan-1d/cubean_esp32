//! Synthetic TC4 input, so the bridge can be exercised without BLE hardware.

use std::time::Instant;

use anyhow::Result;
use async_trait::async_trait;

use crate::link::Tc4Link;
use crate::tc4::{Tc4Status, INVALID};

const CYCLE_SECONDS: f64 = 120.0;
const FLOOR_C: f64 = 20.0;
const SPAN_C: f64 = 10.0;

/// Generates a slow 20..30 C triangle wave, in the unit last requested with
/// `UNITS;`. ET stays at the `-1.0` sentinel, matching the single-probe device.
pub struct DummyLink {
    start: Instant,
    units_f: bool,
}

impl DummyLink {
    pub fn new() -> Self {
        Self {
            start: Instant::now(),
            units_f: false,
        }
    }

    fn temperature_c(&self) -> f64 {
        let phase = (self.start.elapsed().as_secs_f64() % CYCLE_SECONDS) / CYCLE_SECONDS;
        let ramp = if phase < 0.5 {
            phase * 2.0
        } else {
            2.0 - phase * 2.0
        };
        FLOOR_C + SPAN_C * ramp
    }
}

impl Default for DummyLink {
    fn default() -> Self {
        Self::new()
    }
}

#[async_trait]
impl Tc4Link for DummyLink {
    async fn read_status(&mut self) -> Result<Tc4Status> {
        let celsius = self.temperature_c();
        let bt = if self.units_f {
            celsius * 1.8 + 32.0
        } else {
            celsius
        };
        Ok(Tc4Status {
            et: INVALID,
            bt,
            heat: 0.0,
            fan: 0.0,
        })
    }

    async fn send_line(&mut self, line: &str) -> Result<()> {
        let upper = line.trim().to_ascii_uppercase();
        if let Some(rest) = upper.strip_prefix("UNITS;") {
            self.units_f = rest.trim_start().starts_with('F');
        }
        Ok(())
    }
}
