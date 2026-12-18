//! Background poller: owns the TC4 link, feeds the metrics cache, and applies
//! commands queued by the WebSocket server.

use std::sync::Arc;

use anyhow::Result;
use tokio::sync::mpsc;
use tokio::time::{sleep, MissedTickBehavior};
use tracing::{debug, info, warn};

use crate::config::Options;
use crate::link::{Link, Tc4Link};
use crate::metrics::Metrics;

pub async fn run(
    metrics: Arc<Metrics>,
    mut commands: mpsc::Receiver<String>,
    opts: Options,
) -> Result<()> {
    let mut link: Option<Link> = None;
    let mut commands_open = true;
    let mut ticker = tokio::time::interval(opts.poll_interval());
    ticker.set_missed_tick_behavior(MissedTickBehavior::Delay);

    loop {
        if link.is_none() {
            match Link::connect(&opts).await {
                Ok(mut connected) => {
                    let init = format!("UNITS;{}", opts.units.as_command());
                    if let Err(err) = connected.send_line(&init).await {
                        warn!("sending {init} failed: {err:#}");
                    }
                    info!(source = connected.kind(), "TC4 input connected");
                    link = Some(connected);
                    ticker.reset();
                }
                Err(err) => {
                    warn!("TC4 input unavailable: {err:#}");
                    sleep(opts.reconnect_delay()).await;
                    continue;
                }
            }
        }

        tokio::select! {
            _ = ticker.tick() => {
                let result = {
                    let current = link.as_mut().expect("link present");
                    current.read_status().await
                };
                match result {
                    Ok(status) => {
                        debug!(bt = status.bt, et = status.et, heat = status.heat, fan = status.fan, "TC4 sample");
                        metrics.update(status);
                    }
                    Err(err) => {
                        warn!("TC4 poll failed: {err:#}");
                        link = None;
                        sleep(opts.reconnect_delay()).await;
                    }
                }
            }
            command = commands.recv(), if commands_open && link.is_some() => {
                match command {
                    Some(line) => {
                        let result = {
                            let current = link.as_mut().expect("link present");
                            current.send_line(&line).await
                        };
                        if let Err(err) = result {
                            warn!("TC4 command {line:?} failed: {err:#}");
                            link = None;
                        }
                    }
                    None => commands_open = false,
                }
            }
        }
    }
}
