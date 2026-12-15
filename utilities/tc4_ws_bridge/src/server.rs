//! WebSocket server exposing the metrics cache to Artisan Scope.

use std::sync::Arc;

use anyhow::{Context, Result};
use futures_util::{SinkExt, StreamExt};
use tokio::net::{TcpListener, TcpStream};
use tokio::sync::mpsc;
use tokio_tungstenite::tungstenite::handshake::server::{ErrorResponse, Request, Response};
use tokio_tungstenite::tungstenite::Message;

use crate::config::Options;
use crate::metrics::Metrics;
use crate::protocol::process_request;

/// Accept connections forever; one task per client.
pub async fn serve(
    listener: TcpListener,
    metrics: Arc<Metrics>,
    commands: mpsc::Sender<String>,
    opts: Options,
) -> Result<()> {
    loop {
        let (stream, peer) = listener.accept().await.context("accept WebSocket client")?;
        let metrics = Arc::clone(&metrics);
        let commands = commands.clone();
        let opts = opts.clone();
        tokio::spawn(async move {
            if let Err(err) = handle_client(stream, metrics, commands, opts).await {
                tracing::debug!(%peer, "WebSocket connection ended: {err:#}");
            }
        });
    }
}

async fn handle_client(
    stream: TcpStream,
    metrics: Arc<Metrics>,
    commands: mpsc::Sender<String>,
    opts: Options,
) -> Result<()> {
    let mut websocket = tokio_tungstenite::accept_hdr_async(
        stream,
        |request: &Request, response: Response| -> std::result::Result<Response, ErrorResponse> {
            tracing::info!(
                path = %request.uri().path(),
                agent = ?request.headers().get("user-agent"),
                "Artisan/WebSocket client connected"
            );
            Ok(response)
        },
    )
    .await
    .context("WebSocket handshake")?;

    while let Some(frame) = websocket.next().await {
        let frame = frame.context("WebSocket read")?;
        match frame {
            Message::Text(text) => {
                answer(text.as_str(), &mut websocket, &metrics, &commands, &opts).await?;
            }
            Message::Binary(bytes) => {
                if let Ok(text) = std::str::from_utf8(&bytes) {
                    answer(text, &mut websocket, &metrics, &commands, &opts).await?;
                }
            }
            Message::Ping(payload) => websocket.send(Message::Pong(payload)).await?,
            Message::Close(_) => break,
            _ => {}
        }
    }

    Ok(())
}

async fn answer(
    text: &str,
    websocket: &mut tokio_tungstenite::WebSocketStream<TcpStream>,
    metrics: &Metrics,
    commands: &mpsc::Sender<String>,
    opts: &Options,
) -> Result<()> {
    let Some(outcome) = process_request(text, metrics, opts) else {
        return Ok(());
    };

    for command in outcome.commands {
        if commands.send(command).await.is_err() {
            break;
        }
    }

    if let Some(reply) = outcome.reply {
        let payload = serde_json::to_string(&reply)?;
        websocket.send(Message::text(payload)).await?;
    }

    Ok(())
}
