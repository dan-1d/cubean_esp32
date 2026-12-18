# z_deprecated_artisan_ble_bridge (`utilities/z_deprecated_artisan_ble_bridge/`)

> **Deprecated.** Superseded by
> [`utilities/artisan_ble_to_websocket_bridge/`](../utilities/artisan_ble_to_websocket_bridge/README.md)
> — see [`artisan_ble_to_websocket_bridge.md`](artisan_ble_to_websocket_bridge.md).
> Retained for reference only.

`z_deprecated_artisan_ble_bridge.py` exposes the Cubean ESP32's TC4/HiBean stream, delivered
over BLE **Nordic UART Service (NUS)**, as a **serial port** that
[Artisan Scope](https://artisan-scope.org/) can open in TC4 mode.

```
   Cubean ESP32                         host (this utility)              Artisan Scope
 ┌────────────────┐   BLE NUS      ┌──────────────────────────┐        ┌───────────────┐
 │ TC4/HiBean     │  TX (notify)   │  bleak client            │  PTY / │  TC4 device   │
 │ bridge         │ ─────────────► │  (NUS chunk reassembly)  │  COM   │  (serial)     │
 │ (tc4_protocol)   │  RX (write)    │  line buffering          │ ◄────► │               │
 └────────────────┘ ◄───────────── └──────────────────────────┘        └───────────────┘
```

## Why it is only a transport bridge

The firmware already speaks the Artisan TC4 ASCII dialect
(`components/cubean_tc4_protocol/src/tc4_protocol.cpp`):

| Direction | Payload |
|---|---|
| Status (reply to `READ`) | `0,<ET>,<BT>,<heat>,<fan>\r\n` (ET is always `-1.0`: no ET probe) |
| Channels (reply to `CHAN`) | `# Active channels set to 2100\r\n` (fixed mask; channel 1 = ET, channel 2 = BT) |
| Commands (Artisan → ESP32) | `READ`, `CHAN`, `UNITS;<C\|F>`, `OT1;<n>`, `OT2;<n>`, `DRUM;<n>`, `FILTER;<n>`, `FILT;<w>`, `COOL;<n>`, `OFF`, `ESTOP`, `PID;…`, `PID:…` |

Those are the same strings described in the reference
`TC4-shield/.../aArtisan/commands.txt`. The ESP32 chunks notifications to
`MTU - 3` bytes and splits inbound writes on `\r`/`\n`, so the utility:

* forwards **BLE NUS TX notification bytes** straight to the serial port, and
* buffers **Artisan serial bytes** into CR/LF-terminated lines, then writes each
  line (with `\n`) to **NUS RX** using Write Without Response.

## Endpoints

| Platform | Endpoint | What Artisan opens |
|---|---|---|
| Linux / macOS | PTY created by the utility (`pty.openpty`) | the printed `/dev/pts/N`, or the stable symlink `/tmp/artisan_tc4` |
| Windows | one end of a **virtual COM port pair** | the other end of the pair (e.g. `COM11`) |
| Any | `--serial PORT` (real device or explicit pair end) | the paired port / configured device |

### Windows: virtual COM port pair

A COM port is a kernel device; user-mode Python cannot create one. Windows
ships no virtual null-modem, so a driver is required. Install one of these
virtual serial port programs and create a connected pair (e.g. COM10 <-> COM11):

* [SerialTool](https://www.serialtool.com/_en/download.php)
* [Virtual Serial Port Driver](https://www.virtual-serial-port.org/user-guides/standard/installation.html)

Then run the bridge with no arguments. It detects exactly one virtual COM port
pair, opens the lower-numbered end, and prints the port Artisan should use. If
more than one pair exists, choose explicitly:

```bat
py z_deprecated_artisan_ble_bridge.py --serial COM10
```

## Automatic behaviour

| Concern | Default |
|---|---|
| Device selection | scan for `CUBEAN_ESP32` **or** any device advertising `6e400001-…` |
| Multiple matches | strongest RSSI |
| Serial endpoint | PTY + stable symlink (POSIX); single virtual COM port pair (Windows) |
| Baud | 115200 (irrelevant for PTYs / virtual pairs) |
| ESP32 reboot / out of range | reconnect every `--retry` seconds; the serial port stays open |
| Artisan not reading | stale BLE chunks are dropped (Artisan polls with `READ`) |

## Usage examples

```sh
# common case: discover, connect, create/announce the serial port
python3 z_deprecated_artisan_ble_bridge.py

# Linux/macOS output:
#   Artisan serial port: /tmp/artisan_tc4

# list devices, then target one by address
python3 z_deprecated_artisan_ble_bridge.py --list
python3 z_deprecated_artisan_ble_bridge.py F4:12:FA:11:22:33

# explicit serial endpoint (Windows virtual pair end, or a real /dev/tty*)
python3 z_deprecated_artisan_ble_bridge.py --serial COM10

# Windows diagnostics: show COM ports with description/hwid + virtual guess
python3 z_deprecated_artisan_ble_bridge.py --list-ports

# validate the serial/Artisan side with no ESP32 or roaster present
python3 z_deprecated_artisan_ble_bridge.py --dummy

# verbose logging to a file
python3 z_deprecated_artisan_ble_bridge.py -v --log bridge.log
```

`--dummy` implements the Artisan TC4 handshake locally, so you can confirm
Artisan receives data before connecting hardware:

- `CHAN` → `# Active channels set to 2100`
- `UNITS;<C|F>` → selects the reported temperature scale (the dummy starts in °C)
- `READ` → `0,-1.0,25.0,0,0` in °C, or `0,-1.0,77.0,0,0` after `UNITS;F`

## Requirements

`utilities/z_deprecated_artisan_ble_bridge/requirements.txt`:

```
bleak>=0.22
pyserial>=3.5
```

## Troubleshooting

* **`bleak is required`** — `pip install -r requirements.txt`.
* **No matching BLE device** — use `--list`; pass the advertised name or address.
  On Linux, ensure the user can access Bluetooth (`bluetooth` group / `rfkill`).
* **Windows: no virtual COM port pair found** — install [SerialTool](https://www.serialtool.com/_en/download.php)
  or [Virtual Serial Port Driver](https://www.virtual-serial-port.org/user-guides/standard/installation.html)
  and create a pair, or pass `--serial COMx`. Run `--list-ports` to see what
  Windows reports for each COM port (description/hwid and whether it is
  detected as virtual); the auto-detector needs exactly one virtual pair. If
  several pairs exist, pass `--serial` for the bridge's end and give Artisan the
  other end.
* **Artisan does not list `/dev/pts/N`** — point Artisan at the printed symlink
  (`/tmp/artisan_tc4`); some builds only enumerate `/dev/tty*` ports.
* **Data looks stale in Artisan** — Artisan must poll with `READ`; the ESP32 is
  configured for polled mode by default (`CONFIG_CUBEAN_BLE_STREAM_INTERVAL_MS=0`).
