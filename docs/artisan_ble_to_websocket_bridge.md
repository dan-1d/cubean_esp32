# TC4 BLE → Artisan WebSocket bridge

`utilities/artisan_ble_to_websocket_bridge/` is a Rust program for Windows that connects to the
CuLink ESP32 over Bluetooth LE and serves the TC4 data to
[Artisan Scope](https://artisan-scope.org/) as its **WebSocket** device
(device id 111).

It replaces the serial/COM-pair bridge for users who do not want Python, a
virtual COM-port driver, or a .NET runtime.

## Data flow

```
 CuLink ESP32                      artisan-ble-to-websocket-bridge (Windows)                Artisan Scope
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
{"id":12345,"data":{"beanTemp":204.5,"ambientTemp":-1.0,"heat":80,"air":55,"fan":55,"units":"C"}}
```

Node mapping: `beanTemp` = TC4 BT, `ambientTemp` = TC4 ET (always `-1.0`),
`heat` = field 4, `air` (and the legacy alias `fan`) = field 5. `units` reflects
`--units`.

Every command with an `id` is answered: `getData` with data, everything else
with `{"id":...,"result":"ok"}`. `setControlParams` is translated only with
`--control` (`burner`→`OT1`, `exhaustFan`/`fan`→`OT2`, `drum`→`DRUM`,
`filter`→`FILTER`).

## Heat and Air as Artisan events

Heat/air are exposed through Artisan's **extra WebSocket device 112**
(`+WebSocket 34`), which reads channels 3/4. Because Artisan's extra-device path
uses per-channel requests, `channel_requests` for channels 3 and 4 must be
`getData`.

Artisan's four **Quantifiers** can then source their values from extra channels
(`source = 2 + x`, where `x` is the zero-based extra channel):

| Event | Extra channel | Quantifier source |
|---|---|---|
| Heat | 3 (`x=0`) | **2** |
| Air | 4 (`x=1`) | **3** |

With event types named `Heat` and `Air` (`[events] etypes=...`), Artisan
automatically records a Heat or Air event whenever the corresponding value
changes. The shipped machine profile configures this; `--dummy` varies both
values so the behaviour can be tested without hardware.

The Artisan machine profile
(`artisan_config/Machines/Skywalker Cubean/cubean_websocket.aset`) is a
QSettings INI machine profile for Artisan 5. Install it by copying the
`Machines/Skywalker Cubean` folder into the Artisan installation's `Machines`
folder and selecting **Skywalker Cubean → cubean websocket** from the
**Machines** menu. Do not use *File → Load Settings*: that path requires a
top-level `Mode` key, which machine profiles intentionally omit.
The profile includes `[ExtraComm]` with one entry per extra device, because
Artisan's sampling loop requires `len(extraser) == len(extradevices) ==
len(extratimex)`; a missing `[ExtraComm]` raises “extra devices lengths don't
match” on connect. One-element list values are stored as QSettings
`@Variant(...)`; a plain `extradevices=112` is read as a string and Artisan's
`toList()` splits it into three characters.

The profile also pins the layout and machine defaults:

* root `controlsflags=1, 1, 1` — Controls panel visible
* root `ETcurve=false`, `ETlcd=false` — no ET plot and no ET LCD (no ET probe)
* `[events] eventsbuttonflag=0`, `minieventsflags=0, 0, 0` — no event button
  bar and no Events Editor
* `[events] showEtypes=false, false, false, false, false` — event-type display
  checkboxes off
* `[ExtraEventButtons]` empty — removes stale custom buttons such as the
  “Drum ON/OFF” rows (their type became Air when the event names changed)
* `[Sliders] slidervisibilities=1, 1, 0, 0` — only the Heat and Air slider groups
  (sliders 3/4, including “Damper”, are hidden)
* `[Style] glow=1` — Glow enabled by default
* `[MachineSetup] capacity=0.3`, `heating_type=3` (Electric), mirrored by
  `roastersize_setup`/`roasterheating_setup` in `[General]`

## Device id

Artisan's device id is an index into its driver registry, not a free
configuration value: `[Device] id=111` selects `WebSocket`. Ids `0` and `1` are
the Fuji PID and Omega HH806AU drivers. The WebSocket tab's own `machineID`
(sent as `roasterID`) is free-form and may be `0` or `1`.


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
[`utilities/artisan_ble_to_websocket_bridge/README.md`](../utilities/artisan_ble_to_websocket_bridge/README.md).
