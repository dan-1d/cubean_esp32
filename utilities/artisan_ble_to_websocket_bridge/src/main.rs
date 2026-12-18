//! `artisan-ble-to-websocket-bridge` entry point.

use std::sync::Arc;

use anyhow::{Context, Result};
use clap::Parser;
use tokio::net::TcpListener;
use tokio::sync::mpsc;
use tracing_subscriber::EnvFilter;

use artisan_ble_to_websocket_bridge::config::Options;
use artisan_ble_to_websocket_bridge::metrics::Metrics;
use artisan_ble_to_websocket_bridge::{poll, server};

#[tokio::main]
async fn main() -> Result<()> {
    let opts = Options::parse();
    init_logging(&opts.log);

    let metrics = Arc::new(Metrics::new());
    let (command_tx, command_rx) = mpsc::channel::<String>(32);

    let listener = TcpListener::bind((opts.host.as_str(), opts.port))
        .await
        .with_context(|| format!("bind {}:{}", opts.host, opts.port))?;
    let bound = listener.local_addr()?;

    // stdout carries only the connection hint; logs go to stderr.
    println!("TC4 WebSocket bridge listening on ws://{bound}/");
    println!(
        "Artisan: Device=\"WebSocket\", Host={}, Port={}, Path=/",
        opts.host,
        bound.port()
    );
    if opts.dummy {
        println!("Mode: dummy (no BLE hardware)");
    }

    let server_task = tokio::spawn(server::serve(
        listener,
        Arc::clone(&metrics),
        command_tx,
        opts.clone(),
    ));
    let poll_task = tokio::spawn(poll::run(Arc::clone(&metrics), command_rx, opts.clone()));

    tokio::select! {
        _ = tokio::signal::ctrl_c() => tracing::info!("shutdown requested"),
        result = server_task => match result {
            Ok(Ok(())) => {}
            Ok(Err(err)) => tracing::error!("server stopped: {err:#}"),
            Err(err) => tracing::error!("server task failed: {err}"),
        },
        result = poll_task => match result {
            Ok(Ok(())) => {}
            Ok(Err(err)) => tracing::error!("poller stopped: {err:#}"),
            Err(err) => tracing::error!("poller task failed: {err}"),
        },
    }

    Ok(())
}

fn init_logging(default_filter: &str) {
    let filter = std::env::var("RUST_LOG").unwrap_or_else(|_| default_filter.to_owned());
    let filter = EnvFilter::try_new(filter).unwrap_or_else(|_| EnvFilter::new("info"));
    let _ = tracing_subscriber::fmt()
        .with_env_filter(filter)
        .with_target(false)
        .with_writer(std::io::stderr)
        .try_init();
}
