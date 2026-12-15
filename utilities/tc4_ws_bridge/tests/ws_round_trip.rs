//! End-to-end WebSocket round trip against the in-process server.

use std::sync::Arc;

use futures_util::{SinkExt, StreamExt};
use serde_json::json;
use tokio::net::TcpListener;
use tokio::sync::mpsc;
use tokio_tungstenite::tungstenite::Message;

use clap::Parser;
use tc4_ws_bridge::config::Options;
use tc4_ws_bridge::metrics::Metrics;
use tc4_ws_bridge::tc4::Tc4Status;
use tc4_ws_bridge::{poll, server};

#[tokio::test]
async fn get_data_round_trip() {
    let metrics = Arc::new(Metrics::new());
    metrics.update(Tc4Status {
        et: -1.0,
        bt: 195.5,
        heat: 60.0,
        fan: 20.0,
    });

    let listener = TcpListener::bind(("127.0.0.1", 0)).await.expect("bind");
    let port = listener.local_addr().expect("addr").port();

    let opts = Options::parse_from(["tc4-ws-bridge", "--dummy"]);

    let (command_tx, mut command_rx) = mpsc::channel::<String>(8);
    tokio::spawn(server::serve(
        listener,
        Arc::clone(&metrics),
        command_tx,
        opts,
    ));

    let (mut client, _response) =
        tokio_tungstenite::connect_async(format!("ws://127.0.0.1:{port}/"))
            .await
            .expect("connect");

    client
        .send(Message::text(
            json!({"command": "getData", "id": 99, "roasterID": 0}).to_string(),
        ))
        .await
        .expect("send");

    let message = client.next().await.expect("frame").expect("message");
    let text = message.to_text().expect("text");
    let reply: serde_json::Value = serde_json::from_str(text).expect("json");

    assert_eq!(reply["id"], json!(99));
    assert_eq!(reply["data"]["beanTemp"], json!(195.5));
    assert_eq!(reply["data"]["ambientTemp"], json!(-1.0));
    assert_eq!(reply["data"]["heat"], json!(60.0));
    assert_eq!(reply["data"]["fan"], json!(20.0));

    assert!(
        command_rx.try_recv().is_err(),
        "no control commands expected"
    );
}

#[tokio::test]
async fn dummy_source_round_trip() {
    let metrics = Arc::new(Metrics::new());
    let listener = TcpListener::bind(("127.0.0.1", 0)).await.expect("bind");
    let port = listener.local_addr().expect("addr").port();

    let opts = Options::parse_from([
        "tc4-ws-bridge",
        "--dummy",
        "--poll-ms",
        "20",
        "--stale-ms",
        "5000",
    ]);
    let (command_tx, command_rx) = mpsc::channel::<String>(8);

    tokio::spawn(poll::run(Arc::clone(&metrics), command_rx, opts.clone()));
    tokio::spawn(server::serve(
        listener,
        Arc::clone(&metrics),
        command_tx,
        opts,
    ));

    // Let the dummy poller produce at least one sample.
    tokio::time::sleep(std::time::Duration::from_millis(120)).await;

    let (mut client, _response) =
        tokio_tungstenite::connect_async(format!("ws://127.0.0.1:{port}/"))
            .await
            .expect("connect");

    client
        .send(Message::text(
            json!({"command": "getData", "id": 7}).to_string(),
        ))
        .await
        .expect("send");

    let message = client.next().await.expect("frame").expect("message");
    let reply: serde_json::Value =
        serde_json::from_str(message.to_text().expect("text")).expect("json");

    let data = &reply["data"];
    assert_eq!(reply["id"], json!(7));
    assert!(data["beanTemp"].as_f64().unwrap() > 0.0);
    assert!(data["heat"].as_f64().unwrap() >= 0.0);
    assert!(data["air"].as_f64().unwrap() >= 0.0);
    assert_eq!(data["air"], data["fan"]);
}
