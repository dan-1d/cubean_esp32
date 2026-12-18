//! Artisan WebSocket protocol handling.
//!
//! Artisan's `wsport` (device id 111) sends JSON requests such as
//! `{"command":"getData","id":123,"roasterID":0}` and blocks up to
//! `request_timeout` (500 ms by default) for a reply carrying the same `id`.
//! The reply shape is `{"id":123,"data":{...}}`, where the keys inside `data`
//! are the node names configured in Artisan (`channel_nodes`).

use serde_json::{json, Map, Value};

use crate::config::Options;
use crate::metrics::Metrics;

pub const ID_NODE: &str = "id";
pub const COMMAND_NODE: &str = "command";
pub const DATA_NODE: &str = "data";

/// Result of handling one inbound message.
#[derive(Debug, Default)]
pub struct Outcome {
    pub reply: Option<Value>,
    pub commands: Vec<String>,
}

/// Handle one inbound WebSocket text message.
///
/// Returns `None` when the message is not a JSON object, or carries neither a
/// command nor an id (nothing to answer).
pub fn process_request(text: &str, metrics: &Metrics, opts: &Options) -> Option<Outcome> {
    let request: Value = serde_json::from_str(text).ok()?;
    if !request.is_object() {
        return None;
    }

    let id = request.get(ID_NODE).cloned();
    let command = request
        .get(COMMAND_NODE)
        .and_then(Value::as_str)
        .unwrap_or("")
        .trim()
        .to_owned();

    if command.is_empty() && id.is_none() {
        return None;
    }

    let mut reply = Map::new();
    if let Some(id) = id {
        reply.insert(ID_NODE.to_owned(), id);
    }

    let mut commands = Vec::new();
    match command.as_str() {
        "getData" => {
            reply.insert(DATA_NODE.to_owned(), data_value(metrics, opts));
        }
        "getControlParams" => {
            let snapshot = metrics.snapshot(opts.stale_after());
            reply.insert(
                DATA_NODE.to_owned(),
                json!({
                    "burner": snapshot.status.heat,
                    "exhaustFan": snapshot.status.fan,
                }),
            );
        }
        "setControlParams" => {
            if opts.control {
                commands = translate_control(request.get("params").unwrap_or(&Value::Null));
            }
            reply.insert("result".to_owned(), Value::String("ok".to_owned()));
            if !opts.control {
                reply.insert("control".to_owned(), Value::String("disabled".to_owned()));
            }
        }
        _ => {
            // startRoasting/stopRoasting/addEvent/keepAlive and unknown
            // commands are acknowledged so a blocking Artisan send() unblocks.
            reply.insert("result".to_owned(), Value::String("ok".to_owned()));
        }
    }

    Some(Outcome {
        reply: Some(Value::Object(reply)),
        commands,
    })
}

fn data_value(metrics: &Metrics, opts: &Options) -> Value {
    let snapshot = metrics.snapshot(opts.stale_after());
    let mut data = Map::new();
    data.insert("beanTemp".to_owned(), json!(snapshot.status.bt));
    data.insert("ambientTemp".to_owned(), json!(snapshot.status.et));
    data.insert("heat".to_owned(), json!(snapshot.status.heat));
    data.insert("fan".to_owned(), json!(snapshot.status.fan));
    data.insert("air".to_owned(), json!(snapshot.status.fan));
    data.insert("units".to_owned(), json!(opts.units.as_str()));
    if snapshot.stale {
        data.insert("stale".to_owned(), json!(true));
    }
    Value::Object(data)
}

/// Map Artisan `setControlParams` parameters to TC4 command lines.
///
/// Only the parameters with a direct TC4 equivalent are translated; state
/// flags without one are left alone.
pub fn translate_control(params: &Value) -> Vec<String> {
    let mut commands = Vec::new();

    let number = |key: &str| params.get(key).and_then(Value::as_f64);

    if let Some(value) = number("burner") {
        commands.push(format!("OT1;{}", percent(value)));
    }
    if let Some(value) = number("exhaustFan").or_else(|| number("fan")) {
        commands.push(format!("OT2;{}", percent(value)));
    }
    if let Some(value) = number("drum") {
        commands.push(format!("DRUM;{}", u8::from(value > 0.0)));
    }
    if let Some(value) = number("filter") {
        let level = value.round().clamp(1.0, 5.0) as i32;
        commands.push(format!("FILTER;{level}"));
    }
    if let Some(value) = params.get("burnerState").and_then(Value::as_bool) {
        commands.push(format!("OT1;{}", if value { 100 } else { 0 }));
    }
    if let Some(value) = params.get("coolingFanState").and_then(Value::as_bool) {
        commands.push(format!("COOL;{}", if value { 100 } else { 0 }));
    }

    commands
}

fn percent(value: f64) -> i32 {
    value.round().clamp(0.0, 100.0) as i32
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::config::Units;
    use crate::tc4::Tc4Status;

    fn options() -> Options {
        use clap::Parser;
        Options::parse_from(["artisan-ble-to-websocket-bridge", "--dummy"])
    }

    fn fresh_metrics() -> Metrics {
        let metrics = Metrics::new();
        metrics.update(Tc4Status {
            et: -1.0,
            bt: 201.5,
            heat: 72.0,
            fan: 33.0,
        });
        metrics
    }

    #[test]
    fn get_data_replies_with_id_and_nodes() {
        let opts = options();
        let metrics = fresh_metrics();
        let outcome = process_request(
            r#"{"command":"getData","id":42,"roasterID":7}"#,
            &metrics,
            &opts,
        )
        .expect("reply");

        let reply = outcome.reply.expect("json");
        assert_eq!(reply["id"], json!(42));
        assert_eq!(reply["data"]["beanTemp"], json!(201.5));
        assert_eq!(reply["data"]["ambientTemp"], json!(-1.0));
        assert_eq!(reply["data"]["heat"], json!(72.0));
        assert_eq!(reply["data"]["fan"], json!(33.0));
        assert_eq!(reply["data"]["air"], json!(33.0));
        assert_eq!(reply["data"]["units"], json!("C"));
    }

    #[test]
    fn stale_get_data_masks_temperatures() {
        let mut opts = options();
        opts.stale_ms = 0;
        let metrics = fresh_metrics();
        let outcome =
            process_request(r#"{"command":"getData","id":1}"#, &metrics, &opts).expect("reply");
        let reply = outcome.reply.expect("json");
        assert_eq!(reply["data"]["beanTemp"], json!(-1.0));
        assert_eq!(reply["data"]["ambientTemp"], json!(-1.0));
        assert_eq!(reply["data"]["stale"], json!(true));
    }

    #[test]
    fn unknown_command_is_acknowledged() {
        let opts = options();
        let metrics = fresh_metrics();
        let outcome =
            process_request(r#"{"command":"keepAlive","id":5}"#, &metrics, &opts).expect("reply");
        let reply = outcome.reply.expect("json");
        assert_eq!(reply["id"], json!(5));
        assert_eq!(reply["result"], json!("ok"));
    }

    #[test]
    fn non_object_and_plain_messages_are_ignored() {
        let opts = options();
        let metrics = fresh_metrics();
        assert!(process_request("READ", &metrics, &opts).is_none());
        assert!(process_request(r#"["x"]"#, &metrics, &opts).is_none());
    }

    #[test]
    fn control_translation_is_opt_in() {
        let mut opts = options();
        let metrics = fresh_metrics();

        let disabled = process_request(
            r#"{"command":"setControlParams","id":1,"params":{"burner":80,"exhaustFan":20}}"#,
            &metrics,
            &opts,
        )
        .expect("reply");
        assert!(disabled.commands.is_empty());
        assert_eq!(disabled.reply.unwrap()["control"], json!("disabled"));

        opts.control = true;
        let enabled = process_request(
            r#"{"command":"setControlParams","id":2,"params":{"burner":80,"exhaustFan":20,"drum":1,"filter":3}}"#,
            &metrics,
            &opts,
        )
        .expect("reply");
        assert_eq!(
            enabled.commands,
            vec!["OT1;80", "OT2;20", "DRUM;1", "FILTER;3"]
        );
    }

    #[test]
    fn control_values_are_clamped() {
        let params = json!({"burner": 140.0, "fan": -5.0, "filter": 9.0});
        assert_eq!(
            translate_control(&params),
            vec!["OT1;100", "OT2;0", "FILTER;5"]
        );
    }

    #[test]
    fn units_are_reported() {
        let mut opts = options();
        opts.units = Units::F;
        let metrics = fresh_metrics();
        let outcome =
            process_request(r#"{"command":"getData","id":1}"#, &metrics, &opts).expect("reply");
        assert_eq!(outcome.reply.unwrap()["data"]["units"], json!("F"));
    }

    #[test]
    fn missing_id_is_tolerated() {
        let opts = options();
        let metrics = fresh_metrics();
        let outcome = process_request(r#"{"command":"getData"}"#, &metrics, &opts).expect("reply");
        let reply = outcome.reply.expect("json");
        assert!(reply.get("id").is_none());
        assert!(reply.get("data").is_some());
    }
}
