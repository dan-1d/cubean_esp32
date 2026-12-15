# TC4 BLE → Artisan WebSocket bridge

`utilities/tc4_ws_bridge/` is a Rust program for Windows that connects to the
CuLink ESP32 over Bluetooth LE and serves the TC4 data to
[Artisan Scope](https://artisan-scope.org/) as its **WebSocket** device
(device id 111).

It replaces the serial/COM-pair bridge for users who do not want Python, a
virtual COM-port driver, or a .NET runtime.

## Data flow

```
 CuLink ESP32                      tc4-ws-bridge (Windows)                Artisan Scope
┌───────────────┐   BLE NUS      ┌──────────────────────────────┐      ┌────────────────┐
│ TC4 respond to │   TX notify    │  btleplug (WinRT) BLE central │      │  WebSocket     │
│ READ with      │ ─────────────► │  line buffer -> TC4 parser    │      │  device (111)  │
│ 0,ET,BT,heat,  │                │  metrics cache (last sample)  │ ───► │  polls getData │
│ fan\r\n        │   RX write     │  tokio-tungstenite server     │ ◄─── │  JSON          │
└───────────────┘ ◄───────────── └──────────────────────────────┘      └────────────────┘
                                   ws://127.0.0.1:8765/
```

## Why a bridge is needed

The firmware is **polled**: it sends `0,<ET>,<BT>,<heat>,<fan>\r\n` only after a
TC4 `READ`. Artisan's WebSocket device instead sends
`{"command":"getData","id":...,"roasterID":...}` and waits up to 500 ms for a
reply with the same `id`. The bridge therefore:

1. owns the BLE link and writes `READ` on a background interval (`--poll-ms`),
2. parses the replies into a cached sample,
3. answers `getData` immediately from the cache (well inside Artisan's timeout).

Samples older than `--stale-ms` are reported as `-1.0` rather than stale
temperatures.

## Protocol contract

| Artisan setting | Value |
|---|---|
| Device | WebSocket (id 111) |
| URL | `ws://127.0.0.1:8765/` (host/port configurable; any path accepted) |
| `id_node` | `id` |
| `command_node` | `command` |
| `data_node` | `data` |
| `request_data_command` | `getData` |
| `request_timeout` | 0.5 s |

Request / reply:

```json
{"command":"getData","id":12345,"roasterID":0}
{"id":12345,"data":{"beanTemp":204.5,"ambientTemp":-1.0,"heat":80,"fan":55,"units":"C"}}
```

Node mapping: `beanTemp` = TC4 BT, `ambientTemp` = TC4 ET (always `-1.0`),
`heat` = field 4, `fan` = field 5. `units` reflects `--units`.

Every command with an `id` is answered: `getData` with data, everything else
with `{"id":...,"result":"ok"}`. `setControlParams` is translated only with
`--control` (`burner`→`OT1`, `exhaustFan`/`fan`→`OT2`, `drum`→`DRUM`,
`filter`→`FILTER`).

## Windows specifics

* BLE uses WinRT (`Windows.Devices.Bluetooth.*`) through `btleplug`; it works on
  Windows 10 1809+ and Windows 11 (WinRT is the API, unrelated to the old
  Windows RT OS).
* Known Win11 quirks are absorbed: scan filters are not used (scan-all, match
  locally by name/address/NUS service), connection is wrapped in a 10 s timeout,
  and reconnects re-scan.
* The exe built with `+crt-static` links the MSVC/UCRT runtime statically and
  needs no non-OS DLLs, no .NET, and no Python.
* The WebSocket server binds `127.0.0.1` by default, so no Windows Firewall
  prompt is expected; `--host 0.0.0.0` is opt-in for remote Artisan.

## Testing

* `cargo test` on any host covers the TC4 parser, metrics/staleness, JSON
  protocol, control translation, and a real WebSocket round trip.
* `cargo check --target x86_64-pc-windows-msvc --all-targets` compiles the BLE
  code (and `btleplug`/`windows`) on Linux.
* Hardware validation (scan → connect → notify → `READ`) must run on Windows.

Build, run, and Artisan setup instructions are in
[`utilities/tc4_ws_bridge/README.md`](../utilities/tc4_ws_bridge/README.md).
