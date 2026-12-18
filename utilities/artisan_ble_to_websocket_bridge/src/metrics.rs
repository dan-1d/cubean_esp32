//! Last-sample cache shared between the BLE poller and the WebSocket server.

use std::sync::RwLock;
use std::time::{Duration, Instant};

use crate::tc4::{Tc4Status, INVALID};

#[derive(Debug, Clone, Copy)]
pub struct Snapshot {
    pub status: Tc4Status,
    /// `None` before the first sample, then the time the sample was received.
    pub received_at: Option<Instant>,
    /// True when no fresh sample exists (never received or older than the
    /// configured staleness window). Temperature fields are then `-1.0`.
    pub stale: bool,
}

pub struct Metrics {
    inner: RwLock<Snapshot>,
}

impl Metrics {
    pub fn new() -> Self {
        Self {
            inner: RwLock::new(Snapshot {
                status: Tc4Status::INVALID_STATUS,
                received_at: None,
                stale: true,
            }),
        }
    }

    /// Store a fresh sample.
    pub fn update(&self, status: Tc4Status) {
        if let Ok(mut slot) = self.inner.write() {
            *slot = Snapshot {
                status,
                received_at: Some(Instant::now()),
                stale: false,
            };
        }
    }

    /// Return the current sample, masking temperatures as `-1.0` when stale.
    ///
    /// `heat`/`fan` are retained on staleness: they describe the last command
    /// state and are not sensor readings that can "go bad".
    pub fn snapshot(&self, stale_after: Duration) -> Snapshot {
        let Ok(slot) = self.inner.read() else {
            return Snapshot {
                status: Tc4Status::INVALID_STATUS,
                received_at: None,
                stale: true,
            };
        };

        let stale = slot
            .received_at
            .map(|received| received.elapsed() > stale_after)
            .unwrap_or(true);

        if stale {
            Snapshot {
                status: Tc4Status {
                    et: INVALID,
                    bt: INVALID,
                    heat: slot.status.heat,
                    fan: slot.status.fan,
                },
                received_at: slot.received_at,
                stale: true,
            }
        } else {
            Snapshot {
                stale: false,
                ..*slot
            }
        }
    }
}

impl Default for Metrics {
    fn default() -> Self {
        Self::new()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::tc4::{Tc4Status, INVALID};

    #[test]
    fn starts_stale() {
        let metrics = Metrics::new();
        let snapshot = metrics.snapshot(Duration::from_secs(60));
        assert!(snapshot.stale);
        assert_eq!(snapshot.status.bt, INVALID);
    }

    #[test]
    fn returns_fresh_sample() {
        let metrics = Metrics::new();
        metrics.update(Tc4Status {
            et: -1.0,
            bt: 200.0,
            heat: 75.0,
            fan: 40.0,
        });
        let snapshot = metrics.snapshot(Duration::from_secs(60));
        assert!(!snapshot.stale);
        assert_eq!(snapshot.status.bt, 200.0);
        assert_eq!(snapshot.status.heat, 75.0);
    }

    #[test]
    fn masks_stale_temperatures() {
        let metrics = Metrics::new();
        metrics.update(Tc4Status {
            et: -1.0,
            bt: 200.0,
            heat: 75.0,
            fan: 40.0,
        });
        let snapshot = metrics.snapshot(Duration::from_millis(0));
        assert!(snapshot.stale);
        assert_eq!(snapshot.status.bt, INVALID);
        // heat/fan survive staleness.
        assert_eq!(snapshot.status.heat, 75.0);
        assert_eq!(snapshot.status.fan, 40.0);
    }
}
