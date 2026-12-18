//! Bridge CuLink TC4/HiBean data (BLE NUS) to Artisan Scope's WebSocket device.
//!
//! The ESP32 firmware speaks the TC4 ASCII dialect (`0,<ET>,<BT>,<heat>,<fan>`)
//! over the Nordic UART Service. Artisan Scope's "WebSocket" device instead
//! polls a JSON endpoint. This crate parses the TC4 stream into a small metrics
//! cache and answers Artisan's `getData` requests from it.
//!
//! Modules:
//! * [`tc4`]      - status-line parser
//! * [`metrics`]  - last-sample cache with staleness detection
//! * [`protocol`] - Artisan JSON request/response handling
//! * [`server`]   - WebSocket server (tokio-tungstenite)
//! * [`link`]     - TC4 input abstraction (dummy on all hosts, BLE on Windows)
//! * [`poll`]     - background poller feeding the cache
#![forbid(unsafe_code)]

pub mod config;
pub mod dummy;
pub mod link;
pub mod metrics;
pub mod poll;
pub mod protocol;
pub mod server;
pub mod tc4;

#[cfg(windows)]
pub mod ble;
