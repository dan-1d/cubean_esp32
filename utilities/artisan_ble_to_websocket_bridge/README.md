# artisan_ble_to_websocket_bridge

Rust bridge that exposes the CuLink ESP32's **TC4/HiBean stream over BLE
(Nordic UART Service)** to [Artisan Scope](https://artisan-scope.org/) running as
its **WebSocket** device (device id 111).

Unlike Artisan's TC4 serial mode, Artisan's WebSocket device is a **client**:
it connects to `ws://<host>:<port>/<path>` and polls JSON. This program is the
**WebSocket server** and the **BLE central** at the same time:

```
CuLink ESP32 --BLE NUS (0,ET,BT,heat,fan)--> artisan-ble-to-websocket-bridge --ws://127.0.0.1:8765/--> Artisan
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
cd utilities/artisan_ble_to_websocket_bridge
cargo test
cargo build --release
./target/release/artisan-ble-to-websocket-bridge --dummy
```

BLE input is compiled only for Windows (`#[cfg(windows)]`), so the Linux build
is for tests and the dummy source only.

### Windows (native)

```bat
cd utilities\artisan_ble_to_websocket_bridge
cargo build --release
target\release\artisan-ble-to-websocket-bridge.exe
```

### Cross-compile a Windows exe from Linux

```sh
cd utilities/artisan_ble_to_websocket_bridge
rustup target add x86_64-pc-windows-msvc
python3 -m pip install --user cargo-xwin      # or: cargo install --locked cargo-xwin
RUSTFLAGS="-C target-feature=+crt-static" \
  cargo xwin build --release --target x86_64-pc-windows-msvc
# -> target/x86_64-pc-windows-msvc/release/artisan-ble-to-websocket-bridge.exe
```

`+crt-static` makes the runtime self-contained. Drop it if you accept a
dependency on `vcruntime140.dll` (VC++ Redistributable).

### Docker (Linux and Windows from a Linux host)

A container with Rust, clang/LLVM and `cargo-xwin` builds both targets and can
package the Windows release. Run from the repository root:

```sh
make bridge-image            # build the image (utilities/artisan_ble_to_websocket_bridge/Dockerfile)
make bridge-test             # cargo test (Linux)
make bridge-build-linux      # -> utilities/artisan_ble_to_websocket_bridge/target/release/artisan-ble-to-websocket-bridge
make bridge-build-windows    # -> utilities/artisan_ble_to_websocket_bridge/target/x86_64-pc-windows-msvc/release/artisan-ble-to-websocket-bridge.exe
make bridge-check-windows    # type-check the BLE/WinRT code (all targets)
make bridge-package-windows  # full dist/ folder + artisan-ble-to-websocket-bridge-win64-v<version>.zip
```

Equivalent `docker compose` commands (also from the repository root):

```sh
docker compose run --rm bridge cargo test --locked
docker compose run --rm bridge cargo build --release --locked
docker compose run --rm -e RUSTFLAGS="-C target-feature=+crt-static" bridge \
  cargo xwin build --release --locked --target x86_64-pc-windows-msvc
docker compose run --rm bridge ./package_windows.sh
```

The repository is bind-mounted at `/project`, so artifacts are written to the
host's `target/` and `dist/` trees. The cargo registry and the `xwin` MSVC
CRT/SDK cache (`XWIN_ARCH=x86_64`) persist in named volumes; the image
pre-downloads the CRT/SDK so the first build does not wait on it.

## Run

```bat
artisan-ble-to-websocket-bridge.exe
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
   | 4 (extra) | `air` | – |

   `ambientTemp` is always the `-1.0` sentinel because the roaster has a single
   bean probe; Artisan will show that channel as invalid, matching the TC4
   serial path.

4. Add WebSocket extra device **112** (`+WebSocket 34`) so Artisan reads
   channels 3/4. Set `channel_requests` to `getData` for channels 3 and 4
   (Artisan's extra-device path uses per-channel requests). That produces the
   **Heat** and **Air** curves.

5. Heat/Air as events: Artisan’s four **Quantifiers** can be sourced from extra
   channels. Map quantifier 1 → source `2` (Heat) and quantifier 2 → source `3`
   (Air), with min `0`, max `100`, coarse off. Name custom event types 1 and 2
   `Heat` / `Air` in the Events dialog. Artisan then records a **Heat** or
   **Air** event automatically whenever that channel value changes.

### Machine profile installation

A ready-made Artisan 5 machine profile is
[`../../artisan_config/Machines/Skywalker Cubean/cubean_websocket.aset`](../../artisan_config/Machines/Skywalker%20Cubean/cubean_websocket.aset):

1. Copy the `Machines/Skywalker Cubean` folder into the Artisan installation's
   `Machines` folder (next to `artisan.exe`; may require administrator rights).
2. Restart Artisan, open the **Machines** menu, and choose
   **Skywalker Cubean → cubean websocket**.

(The `cubean_serial.aset` profile in the same folder is the USB-serial
counterpart and is not used by the BLE/WebSocket bridge.)

It configures the WebSocket device (id 111), channel nodes, extra device 112
(Heat/Air), event names, and the two quantifiers. It also makes the layout
deterministic: **Controls** visible, the event button bar and **Events Editor**
hidden, only the **Heat** and **Air** slider groups shown, the **ET curve and
ET LCD hidden**, all `showEtypes` display flags off, **Glow** enabled, and stale
custom event buttons removed (the old “Drum ON/OFF” rows were leftover extra
buttons whose type index 1 changed from Drum to Air when the event types were
renamed; they are not useful for this read-only bridge). Machine defaults are
set to **0.3 kg** capacity and **Electric** heating. `[ExtraComm]` contains
one entry per extra device; Artisan builds one internal serial-port object per
extra device slot even when the device is a WebSocket, and its sampling loop
requires `Extra-Serial`, `Extra-Devices`, and `Extra-Temp` lengths to match.
One-element list keys (e.g. `extradevices`) are stored as QSettings
`@Variant(...)` values: a plain `extradevices=112` is read by Qt as a *string*,
which Artisan's `toList()` then splits into `['1','1','2']` (three devices).

> Do **not** use *File → Load Settings* on this file. Artisan machine profiles
> intentionally have no top-level `Mode` key, and that path rejects files
> without it. There is also no “Machines → Import” command in Artisan 5.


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
  "air":55,
  "fan":55,
  "units":"C"
}}
```

* `beanTemp` ← TC4 field 3 (BT), `ambientTemp` ← field 2 (ET), `heat` ← field 4,
  `air`/`fan` ← field 5.
* `id` is echoed exactly (Artisan blocks until it sees it).
* `startRoasting`, `stopRoasting`, `addEvent`, `keepAlive` and unknown commands
  are acknowledged with `{"id":...,"result":"ok"}` so a blocking `send()`
  unblocks.
* `setControlParams` is translated only with `--control`:
  `burner`→`OT1`, `exhaustFan`/`fan`→`OT2`, `drum`→`DRUM`, `filter`→`FILTER`,
  `burnerState`→`OT1`, `coolingFanState`→`COOL`. The production firmware is
  monitor-only, so control is experimental.

## Troubleshooting

* **Config → Events raises `list index out of range`** — Artisan’s Events dialog
  reads five `showEtypes` entries (event types 1–4 plus the untyped “--” type).
  An earlier profile supplied only four. The shipped profile has five; replace
  it and restart Artisan.
* **Artisan error “extra devices lengths don't match”** — the machine profile
  must define `[ExtraComm]` with one entry per extra device, because Artisan
  creates an extra serial-port object for every extra slot (even WebSocket
  ones). The shipped profile does this. If you loaded an older profile, replace
  it, restart Artisan, and reselect **Machines → Skywalker Cubean → cubean
  websocket**; if the error persists, use Artisan's **Config → Extra Devices →
  Reset** first. The error
  text reports `Extra-Serial=0 Extra-Devices=3 Extra-Temp=3` when a profile
  without `[ExtraDev]`/`[ExtraComm]` left Artisan's three default extra devices
  in place.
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
dist/artisan-ble-to-websocket-bridge-win64/
  artisan-ble-to-websocket-bridge.exe
  Machines/Skywalker Cubean/cubean_websocket.aset
  INSTALL-ARTISAN.txt
  README.md
  QUICKSTART.txt
dist/artisan-ble-to-websocket-bridge-win64-v0.1.0.zip
```

The script validates the Artisan profile (`artisan/validate_aset.py`, with
`PROFILE` pointing into `artisan_config/Machines/Skywalker Cubean/`) before
packaging. Copy the folder or zip to the Windows PC. The archive is gitignored;
re-run the script to refresh it.

## Tests

```sh
cargo test                                                  # parser, protocol, metrics, WS round trip
cargo check --target x86_64-pc-windows-msvc --all-targets   # verifies the BLE/WinRT code
```

BLE-on-hardware validation must run on Windows; everything else runs on Linux.

