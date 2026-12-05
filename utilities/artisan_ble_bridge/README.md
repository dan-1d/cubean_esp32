# artisan_ble_bridge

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
python3 artisan_ble_bridge.py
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
install the open-source [com0com](https://com0com.sourceforge.net/) null-modem
emulator once and create a pair:

```bat
setupc.exe install PortName=COM10 PortName=COM11
py artisan_ble_bridge.py
```

The bridge detects the pair, opens one end, and tells you which port Artisan
should use (e.g. `COM11`).

## Options (only needed for exceptions)

```sh
./artisan_ble_bridge.py --list              # list nearby BLE devices
./artisan_ble_bridge.py F4:12:FA:11:22:33   # pick a device by address or name
./artisan_ble_bridge.py --serial COM10      # explicit port
./artisan_ble_bridge.py --dummy             # test the serial side without hardware (CHAN + UNITS;C/F + READ)
./artisan_ble_bridge.py -v --log bridge.log # verbose logging to a file
```

See [`../../docs/artisan_ble_bridge.md`](../../docs/artisan_ble_bridge.md) for
the full design and troubleshooting.
