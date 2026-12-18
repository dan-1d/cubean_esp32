# Direct USB-Serial TC4 (Artisan over the native USB port)

This is the second way to drive the roaster from a host: alongside HiBean over
BLE, **Artisan Scope can open the ESP32-S3's USB port directly** and exchange the
TC4 ASCII dialect over USB-Serial/JTAG. No Python bridge and no virtual COM
pair — just a USB cable. It is enabled by default
(`CONFIG_CUBEAN_USB_SERIAL_ENABLE=y`) and runs **at the same time** as BLE: one
roaster link and one bridge feed both transports, so a USB host (Artisan) and a
BLE host (HiBean) share the same data and command state.

```
 Artisan Scope (TC4, serial /dev/ttyACM0)                 Roaster HW Control
        │                                                        ▲
        │ USB-Serial/JTAG (GPIO19/20, native USB)                │ UART0, 8N1 9600
        ▼                                                        │ GPIO43 TX / GPIO44 RX
 ┌──────────────────────────────── cubean_esp32 ───────────────────────────────┐
 │ cubean_usb_serial_stream   cubean_tc4_bridge   cubean_uart_interface        │
 │  TC4 bytes  ◄────────────► (parse/format TC4) ◄────────► Cubean 11-byte frames │
 └──────────────────────────────────────────────────────────────────────────────┘
```

## Why the USB port is not a UART

The ESP32-S3's **USB-Serial/JTAG** peripheral is a hardware USB device controller
on the D+/D- pins (GPIO19/20). The host sees a CDC-ACM serial port
(`/dev/ttyACM0` on Linux/macOS, a `COMx` on Windows). The component drives it
with the ESP-IDF `usb_serial_jtag` driver (`esp_driver_usb_serial_jtag`), **not**
a `uart_*` controller.

That is why the roaster link moved: it used to hijack the native-USB D+/D- pins
(GPIO19/20) as a plain UART. Now:

| Link | Peripheral | Pins |
|---|---|---|
| Roaster HW Control | **UART0** | GPIO44 (RX); GPIO43 (TX in full control / panel RX in monitor) |
| Host computer (Artisan) | **USB-Serial/JTAG** | GPIO19/20 (USB D+/D-) |

Freeing 19/20 to be a real USB device is what makes this direct connection
possible.

## Roaster link pin map

| Mode | Roaster RX | Roaster TX | Panel RX |
|---|---|---|---|
| Full control | UART0 RX = GPIO44 | UART0 TX = GPIO43 | — |
| Monitor only | UART0 RX = GPIO44 | unassigned | UART1 RX = GPIO43 |

GPIO44 is always the roaster's incoming data line (the roaster `Tx` input) and
GPIO43 is either the panel's `Tx` tap (monitor mode) or CuLink's `TX` to the
roaster's `Rx` (full control). The CuLink carrier's single 4-pin JST-XH harness
is `1=GND, 2=Roaster Rx/Panel Tx` (GPIO43), `3=Roaster Tx` (GPIO44), `4=+5V`;
the panel is disconnected in full-control mode. This mapping is identical on
every board, so the carrier uses the `s3-zero` board preset.

The roaster and panel Tx lines must be level-shifted to 3.3 V with the
1 kΩ / 1.8 kΩ divider described in the top-level `README.md`.

## TC4 ASCII on the wire

Identical to the BLE path (both use `components/cubean_tc4_protocol`):

| Direction | Data |
|---|---|
| Status (reply to `READ`) | `0,<ET>,<BT>,<heat>,<fan>\r\n` (ET is always `-1.0`: no ET probe) |
| Channels (reply to `CHAN`) | `# Active channels set to 2100\r\n` (fixed mask; channel 1 = ET, channel 2 = BT) |
| Commands (host → ESP32) | `READ`, `CHAN`, `UNITS;<C\|F>`, `OT1;<n>`, `OT2;<n>`, `DRUM;<n>`, `FILTER;<n>`, `FILT;<w>`, `COOL;<n>`, `OFF`, `ESTOP`, `PID;…`, `PID:…` |

This is the TC4 channel order both hosts apply: comma field 1 (TC4 channel 1) is
**ET**, field 2 (channel 2) is **BT**, followed by heat and fan. Artisan's
`ARDUINOTC4` meter sends `CHAN;1200` and then reads `res[1]` as ET and `res[2]`
as BT, which is exactly this layout with its defaults **ET Channel = 1** and
**BT Channel = 2** — no `swapETBT` and no other Artisan change is needed.

This roaster has a single (bean) probe, so the ET slot carries the `-1.0`
"probe invalid" sentinel used by community HiBean firmware; it is not
unit-converted when `UNITS;F` is selected. `CHAN` always answers `2100`, because
the READ field layout never changes (echoing an arbitrary requested mask only
risks confusing the host's channel mapping).

The USB-Serial link is **strictly polled**: the ESP32 writes a status line only
in direct reply to `READ` (and the channel handshake in reply to `CHAN`). It
never pushes unsolicited sample data. The BLE transport, by contrast, may also
stream status lines to HiBean between reads. This is enforced per transport via
`ITc4Transport::wants_unsolicited_status()`: BLE opts in, USB-Serial does not.

## Line framing, and why RX and TX are separate tasks

The host's writes have no relation to the TC4 line framing: one USB transfer can
carry `READ\n`, a fragment of it (`REA`), or a dozen polls back to back. Windows
USBSER.SYS coalesces small writes, so a transfer can even end in the middle of a
command and deliver the remainder much later. `cubean_usb_serial_stream`
therefore reassembles the byte stream with `cubean_tc4_protocol`'s
`Tc4LineAssembler`:

- only CR/LF-terminated lines are passed to the bridge, so a split command is
  put back together instead of being parsed as two fragments;
- there is **no idle timeout** — a partial line is held until its terminator
  arrives, however long that takes (flushing after 100 ms of silence was what
  dropped one `READ` per ~1024 bytes of host traffic, i.e. every ~205 polls);
- an unterminated command is never executed, and a line that grows past 256
  bytes without a CR/LF is dropped while the assembler resynchronises at the
  next terminator (so a peer that never terminates cannot grow the buffer
  without bound).

Replies are queued, not written inline: `send()` puts a whole status line into a
FreeRTOS stream buffer and a dedicated `cubean_usb_tx` task drains it into the
`usb_serial_jtag` driver. The `cubean_usb_rx` task never waits on the host, so a
host that stops reading its port (Artisan modal dialog, Windows suspend) costs a
dropped status line at most — inbound commands keep being received. Writing from
the RX task instead made a stalled host stall the command path, which looks like
a lockup from Artisan's side.

In **monitor-only** mode the factory panel owns the roaster, so the `heat`/`fan`
fields of the status line echo the panel's latest control frame rather than the
ESP32's own `commanded_` state. The TC4 status line has no drum, cooling or
filter field; those panel values are decoded and logged at debug level only (the
reference firmware reports them over a separate JSON/WebSocket API).

PID commands are applied by the attached `cubean_pid` controller exactly as for
BLE (see `docs/pid_control.md`).

## Console consequence (important)

UART0 now carries the roaster's binary frames and the USB-Serial/JTAG port
carries TC4 bytes, so **neither can also carry the ESP-IDF log console** on a
build that uses both links. The `usb_serial_jtag` driver also cannot be installed
while the USB-Serial/JTAG console is active.

The direct-USB build therefore disables the console
(`sdkconfig.usb-serial.defaults`):

```
CONFIG_ESP_CONSOLE_NONE=y
CONFIG_ESP_CONSOLE_SECONDARY_NONE=y
```

For a build that needs logs, route them to a spare UART (for example UART2 on
pins that are not used by the roaster) via *Component config → ESP System
Settings → Channel for console output → Custom*, or temporarily keep the
defaults for bring-up and accept that TC4 data and logs share the USB port.

The ESP32-S3 ROM bootloader still prints its boot banner on UART0 (GPIO43) at
115200 baud for a moment after reset; the roaster runs at 9600, so it sees that
banner as line noise only.

## Build and configure

```sh
make set-target                                  # esp32s3
make menuconfig-roastersim                                  # see below
make build-roastersim
make flash-monitor-roastersim                               # PORT=/dev/ttyACM0 by default
```

In `make menuconfig-roastersim`:

- *Cubean USB-Serial TC4 (direct to host)* → **Start the direct USB-Serial/JTAG
  TC4 bridge in app_main** (`CONFIG_CUBEAN_USB_SERIAL_ENABLE`).
- *Cubean UART interface* → *Operating mode* → full control or monitor only.
- Component config → ESP System Settings → Channel for console output → **None**
  (required; see the console note above). This also makes the
  `CUBEAN_USB_SERIAL_ENABLE` option selectable, since it is only offered when the
  USB-Serial/JTAG console is off.

`sdkconfig.usb-serial.defaults` is a reference snippet with these values, meant
to seed a fresh configuration (pass both files via `-D SDKCONFIG_DEFAULTS=...`,
e.g. `sdkconfig.defaults;sdkconfig.usb-serial.defaults`). It is not merged into
an existing `sdkconfig` automatically.

## Artisan Scope setup

1. Plug the ESP32-S3's native USB port into the host. It enumerates as
   `/dev/ttyACM0` (Linux/macOS) or a `COMx` (Windows).
   - Linux: `ls /dev/ttyACM*`; add your user to the `dialout` group if needed.
   - Windows: check Device Manager → Ports (COM & LPT).
2. Artisan → **Config → Port** → select that port; **Meter** → `TC4`.
3. Artisan writes `CHAN` / `READ` and reads `0,-1.0,<BT>,<heat>,<fan>` back; `OT1;…` etc.
   reach the roaster in full-control mode.

> **The COM port is not stored in the machine profile.** `cubean_serial.aset`
> deliberately omits `[SerialPort] comport`: Artisan reads that key with the
> *current* port as its default (`settingsLoad`), so a hardcoded `COMx` would
> overwrite every host's port when the profile is loaded. Set the port once via
> **Config → Port... → ET/BT** — its Comm Port field is populated from the OS
> port list — and Artisan remembers it. If that tab shows only "Settings for
> non-Modbus devices", the selected device is a non-serial one (e.g. WebSocket
> 111, left active by `cubean_websocket.aset`); switch back to the serial
> profile first.

The USB CDC baud rate is irrelevant (the host and ESP32-S3 negotiate the USB
link); Artisan's "115200 8N1" setting is harmless.

## Differences from the BLE path

| | BLE (HiBean) | Direct USB (Artisan) |
|---|---|---|
| Host connection | Bluetooth LE (NUS) | USB cable |
| Host tooling | `artisan_ble_to_websocket_bridge` | none |
| ESP32 transport | `cubean_ble_stream` | `cubean_usb_serial_stream` |
| TC4 codec / bridge | shared | shared |
| Runs simultaneously | yes — one bridge, one roaster link | yes |
| Log console | UART0 | UART0 (the USB-Serial/JTAG port carries TC4) |

Both transports are attached to a single `Tc4Bridge`, so commands from either
host drive the same roaster and both see one consistent `commanded_` state. The
default roast-simulator build feeds both the same synthetic profile.

## Validation

- `make build-roastersim` — the hardware tree compiles the `usb_serial_jtag` transport.
- `make configure-qemu && cmake --build build-qemu` — QEMU does not emulate
  USB-Serial/JTAG, so the option is left off and the driver is simply never
  started; the firmware still links.
- On hardware: open the port in Artisan TC4 mode and confirm status lines stream
  back for each `READ`, and `OT1;50` updates the roaster.
