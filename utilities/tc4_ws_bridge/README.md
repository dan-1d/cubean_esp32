# tc4_ws_bridge

Rust bridge that exposes the CuLink ESP32's **TC4/HiBean stream over BLE
(Nordic UART Service)** to [Artisan Scope](https://artisan-scope.org/) running as
its **WebSocket** device (device id 111).

Unlike Artisan's TC4 serial mode, Artisan's WebSocket device is a **client**:
it connects to `ws://<host>:<port>/<path>` and polls JSON. This program is the
**WebSocket server** and the **BLE central** at the same time:

```
CuLink ESP32 --BLE NUS (0,ET,BT,heat,fan)--> tc4-ws-bridge --ws://127.0.0.1:8765/--> Artisan
```

No Python, no .NET, no virtual COM port driver, and no serial-pair software is
required.

## Requirements

| | |
|---|---|
| Target OS | Windows 10 1809+ or Windows 11, with a Bluetooth LE adapter |
| Build host | Rust 1.85+ |
| Cross-build from Linux | `clang`, `cargo-xwin` (downloads MSVC headers/import libraries used for linking) |

The Windows exe built with `+crt-static` depends only on DLLs shipped with
Windows (WinRT/COM, `ws2_32`, kernel32). It does **not** need the VC++
Redistributable, .NET, or Python installed.

BLE itself necessarily uses the Windows Bluetooth stack (WinRT
`Windows.Devices.Bluetooth.*`), accessed through the `windows` crate; nothing is
shipped alongside the exe.

## Build

### Linux (tests and `--dummy` mode)

```sh
cd utilities/tc4_ws_bridge
cargo test
cargo build --release
./target/release/tc4-ws-bridge --dummy
```

BLE input is compiled only for Windows (`#[cfg(windows)]`), so the Linux build
is for tests and the dummy source only.

### Windows (native)

```bat
cd utilities\tc4_ws_bridge
cargo build --release
target\release\tc4-ws-bridge.exe
```

### Cross-compile a Windows exe from Linux

```sh
cd utilities/tc4_ws_bridge
rustup target add x86_64-pc-windows-msvc
python3 -m pip install --user cargo-xwin      # or: cargo install --locked cargo-xwin
RUSTFLAGS="-C target-feature=+crt-static" \
  cargo xwin build --release --target x86_64-pc-windows-msvc
# -> target/x86_64-pc-windows-msvc/release/tc4-ws-bridge.exe
```

`+crt-static` makes the runtime self-contained. Drop it if you accept a
dependency on `vcruntime140.dll` (VC++ Redistributable).

## Run

```bat
tc4-ws-bridge.exe
```

It scans for `CUBEAN_ESP32` (or any device advertising the NUS service), connects,
polls TC4 `READ` at the configured interval, and serves Artisan on
`ws://127.0.0.1:8765/`:

```
TC4 WebSocket bridge listening on ws://127.0.0.1:8765/
Artisan: Device="WebSocket", Host=127.0.0.1, Port=8765, Path=/
```

### Options

| Option | Default | Meaning |
|---|---|---|
| `--host` | `127.0.0.1` | WebSocket bind address; localhost avoids a firewall prompt |
| `--port` | `8765` | WebSocket port (set the same in Artisan) |
| `--name` | `CUBEAN_ESP32` | BLE advertised name to match |
| `--address` | – | BLE address, e.g. `F4:12:FA:11:22:33` (overrides name matching) |
| `--poll-ms` | `200` | TC4 `READ` poll interval |
| `--stale-ms` | `2000` | Age after which temperatures are reported as `-1.0` |
| `--units` | `C` | `C` or `F`; sent as `UNITS;` and published in the JSON |
| `--control` | off | Translate Artisan `setControlParams` to TC4 commands |
| `--dummy` | off | Synthesize data; no BLE needed |
| `--read-timeout-ms` | `400` | Wait for the firmware's reply to `READ` (Artisan times out at 500 ms) |
| `--reconnect-ms` | `3000` | Retry delay after BLE errors |
| `--log` | `info` | `tracing` env-filter; `RUST_LOG` overrides |

## Artisan Scope setup

1. **Config → Device** → set the device to **WebSocket** (id 111).
2. Open the **WebSocket** tab and set:

   | Field | Value |
   |---|---|
   | Host | `127.0.0.1` |
   | Port | `8765` |
   | Path | `/` (the bridge accepts any path) |
   | Message ID node | `id` |
   | Command node | `command` |
   | Data node | `data` |
   | Request data command | `getData` |
   | Request timeout | `0.5` |

3. Map the channels:

   | Artisan channel | Node name | Mode |
   |---|---|---|
   | 1 (Bean / BT) | `beanTemp` | `C` (or `F` to match `--units F`) |
   | 2 (ET) | `ambientTemp` | `C` (always `-1.0`: no ET probe) |
   | 3 (extra) | `heat` | – |
   | 4 (extra) | `fan` | – |

   `ambientTemp` is always the `-1.0` sentinel because the roaster has a single
   bean probe; Artisan will show that channel as invalid, matching the TC4
   serial path.

A starting Artisan machine profile is provided in
[`artisan/tc4_websocket.aset`](artisan/tc4_websocket.aset). Import it with
Artisan's **Machines → Import** and verify the WebSocket fields after import;
the manual table above is authoritative.

For extra channels 3/4, add an **extra WebSocket device** (112/113) in Artisan
with `channel_requests` set to `getData` for those channels and the node names
`heat` / `fan`.

## Wire protocol

Request (Artisan → bridge):

```json
{"command":"getData","id":12345,"roasterID":0}
```

Reply (bridge → Artisan) within Artisan's 500 ms timeout:

```json
{"id":12345,"data":{
  "beanTemp":204.5,
  "ambientTemp":-1.0,
  "heat":80,
  "fan":55,
  "units":"C"
}}
```

* `beanTemp` ← TC4 field 3 (BT), `ambientTemp` ← field 2 (ET), `heat` ← field 4,
  `fan` ← field 5.
* `id` is echoed exactly (Artisan blocks until it sees it).
* `startRoasting`, `stopRoasting`, `addEvent`, `keepAlive` and unknown commands
  are acknowledged with `{"id":...,"result":"ok"}` so a blocking `send()`
  unblocks.
* `setControlParams` is translated only with `--control`:
  `burner`→`OT1`, `exhaustFan`/`fan`→`OT2`, `drum`→`DRUM`, `filter`→`FILTER`,
  `burnerState`→`OT1`, `coolingFanState`→`COOL`. The production firmware is
  monitor-only, so control is experimental.

## Troubleshooting

* **No BLE device found** — use `--address`; make sure the adapter is enabled
  and the ESP32 is powered. Windows 11 sometimes omits advertised names, so
  address matching is the reliable fallback.
* **Artisan shows no data / `-1`** — confirm Artisan's `request_data_command` is
  `getData` and the node names match; watch the bridge log (`--log debug`).
* **Artisan reports timeouts** — the firmware is polled; if the BLE round-trip
  exceeds 500 ms, lower `--poll-ms` or raise `--read-timeout-ms` (but keep the
  total under 500 ms).
* **Firewall prompt** — binding to `127.0.0.1` normally avoids it. Use
  `--host 0.0.0.0` only if Artisan runs on another machine.
* **Data flickers to `-1.0`** — the sample is older than `--stale-ms`; check the
  BLE link (the poller logs reconnect attempts).

## Package for a Windows machine

```sh
./package_windows.sh
```

The script rebuilds the `win-x64` exe (via `cargo-xwin` on Linux, or `cargo` on
Windows) with `+crt-static`, then stages and zips:

```
dist/tc4-ws-bridge-win64/
  tc4-ws-bridge.exe
  artisan/tc4_websocket.aset
  README.md
  QUICKSTART.txt
dist/tc4-ws-bridge-win64-v0.1.0.zip
```

Copy the folder or zip to the Windows PC. The archive is gitignored; re-run the
script to refresh it.

## Tests

```sh
cargo test                                                  # parser, protocol, metrics, WS round trip
cargo check --target x86_64-pc-windows-msvc --all-targets   # verifies the BLE/WinRT code
```

BLE-on-hardware validation must run on Windows; everything else runs on Linux.

