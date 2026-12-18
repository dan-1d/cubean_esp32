# z_deprecated_artisan_ble_bridge

> **Deprecated.** This utility has been superseded by
> [`utilities/artisan_ble_to_websocket_bridge/`](../artisan_ble_to_websocket_bridge/README.md)
> (Rust), which serves the TC4 stream directly to Artisan Scope's WebSocket
> device without a virtual COM port. Retained for reference only.

Bridges the Cubean ESP32's **TC4/HiBean stream over BLE (Nordic UART Service)**
to a **serial port** that [Artisan Scope](https://artisan-scope.org/) can open in
TC4 mode. The ESP32 already emits the Artisan-compatible TC4 ASCII dialect
(`0,-1.0,BT,heat,fan\r\n`, `# Active channels set to 2100\r\n`, `READ`, `CHAN`,
`OT1`, `OT2`, …), so this tool is a pure transport bridge — it never re-encodes
the data.

## Install

```sh
python3 -m pip install -r requirements.txt
```

## Use (the common case: no options)

```sh
python3 z_deprecated_artisan_ble_bridge.py
```

It scans for `CUBEAN_ESP32` (or any device advertising the NUS service),
connects, and prints the port to select in Artisan:

```
Artisan serial port: /tmp/artisan_tc4
```

Then open Artisan → **TC4/Arduino** device, choose that port, 115200 8N1. The
bridge reconnects automatically if the ESP32 reboots or goes out of range.

### Linux / macOS

The default endpoint is a pseudo-terminal. A stable symlink
(`/tmp/artisan_tc4` by default) is created so the Artisan setting survives
restarts even though the underlying `/dev/pts/N` changes.

### Windows (needs a virtual COM port pair)

Windows has no built-in way to create a COM port pair from user-mode code, so
install one of these virtual serial port programs and create a `pair` or `virtual  null modem cable`. For example, choose to connect `COM10` to `COM11`.

- [SerialTool](https://www.serialtool.com/_en/download.php)
- [Virtual Serial Port Driver](https://www.virtual-serial-port.org/user-guides/standard/installation.html)

Then start the bridge:

```bat
py z_deprecated_artisan_ble_bridge.py --serial COM10
```

The bridge opens the port specified (`COM10`).
Artisan should use the other side (e.g. `COM11`).

Auto-detection (running with no `--serial`) only succeeds when Windows shows
exactly one virtual pair, and some drivers do not report enough detail for the
bridge to recognize their ports. In that case keep using `--serial COM10`, or
run `--list-ports` to see what Windows reports for each COM port.

## Options (only needed for exceptions)

```sh
./z_deprecated_artisan_ble_bridge.py --list              # list nearby BLE devices
./z_deprecated_artisan_ble_bridge.py --list-ports        # list serial ports + virtual-pair detection (diagnostics)
./z_deprecated_artisan_ble_bridge.py F4:12:FA:11:22:33   # pick a device by address or name
./z_deprecated_artisan_ble_bridge.py --serial COM10      # explicit port
./z_deprecated_artisan_ble_bridge.py --dummy             # test the serial side without hardware (CHAN + UNITS;C/F + READ)
./z_deprecated_artisan_ble_bridge.py -v --log bridge.log # verbose logging to a file
```

See [`../../docs/z_deprecated_artisan_ble_bridge.md`](../../docs/z_deprecated_artisan_ble_bridge.md) for
the full design and troubleshooting.
