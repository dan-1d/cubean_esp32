# HiBean / TC4 over BLE

HiBean (and Artisan in TC4 mode) control the roaster over a Bluetooth LE Nordic
UART Service (NUS) using a small line-oriented ASCII dialect. This firmware
implements that path with three components layered on top of the existing
`cubean_uart_interface` and `cubean_metric_handler`:

| Component | Responsibility |
|---|---|
| `cubean_ble_stream` | BLE configuration and the NUS GATT server; sends notifications |
| `cubean_tc4_protocol` | Converts captured UART metrics to/from TC4/HiBean ASCII |
| `cubean_tc4_bridge` | Wires the UART, metric handler, codec and BLE stream together |

```
 UART0 RX (GPIO44) ──► cubean_uart_interface ──► cubean_metric_handler ─► RoasterMetrics
                                                                     │
                                     cubean_tc4_protocol::format_status│
                                                                     ▼
 HiBean ◄── NUS TX notify ◄── cubean_ble_stream::notify("0,ET,BT,heat,fan\r\n")
   │
   └──► NUS RX write ──► cubean_tc4_protocol::parse_command ──► RoasterCommand
                                                            └──► uart.send()
```

`main/cubean_bridge_demo.cpp` performs the bring-up (guarded by
`CONFIG_CUBEAN_BLE_ENABLE`).

The same bridge and TC4 codec also drive a **direct USB** path to a host
computer: `cubean_usb_serial_stream` implements the same `ITc4Transport`
interface over the ESP32-S3 native USB-Serial/JTAG peripheral (`main/cubean_bridge_demo.cpp`,
`docs/usb_serial_artisan.md`). Only the transport differs; the TC4/HiBean ASCII
handling is shared.

## BLE service (identical to the reference firmware)

| Item | UUID |
|---|---|
| Service (NUS) | `6e400001-b5a3-f393-e0a9-e50e24dcca9e` |
| RX characteristic (WRITE / WRITE_NR) | `6e400002-b5a3-f393-e0a9-e50e24dcca9e` |
| TX characteristic (READ / NOTIFY) | `6e400003-b5a3-f393-e0a9-e50e24dcca9e` |

Notifications are chunked to `MTU - 3` bytes. Inbound writes are copied into a
FreeRTOS queue and dispatched from a dedicated task, mirroring the reference
firmware's `MyCallbacks` + `processBleQueueBurst()`.

## TC4/HiBean ASCII format

| Direction | Data |
|---|---|
| Status (reply to `READ`) | `0,<ET>,<BT>,<heat>,<fan>\r\n` (ET is always `-1.0`: no ET probe) |
| Channels (reply to `CHAN`) | `# Active channels set to 2100\r\n` (fixed mask; channel 1 = ET, channel 2 = BT) |

The field order is the TC4 channel convention both hosts apply: comma field 1
(TC4 channel 1) is **ET**, field 2 (channel 2) is **BT**, then heat and fan.
Putting BT in the second field makes HiBean display the bean temperature as ET
and `0` as BT. This roaster has a single (bean) probe, so ET carries the `-1.0`
"probe invalid" sentinel used by community HiBean firmware; it is not
unit-converted when `UNITS;F` is selected. `CHAN` always answers `2100` because
the READ layout never changes.

If you add the device through HiBean's **Custom TC4** setup instead of the
`Cubean Comm Mod` entry, map the profile fields explicitly: `bean_temperature`
→ index `2`, `environment_temperature` → index `1` (zero-based comma fields).
That mapping is a user setting; a profile with `bean_temperature` on index 1
reproduces the swapped BT/ET symptom without any firmware fault.

Commands (case-insensitive): `READ`, `CHAN`, `UNITS;<C|F>`, `OT1;<0-100>`
(heat), `OT2;<0-100>` (fan), `DRUM;<0|1>`, `FILTER;<1-5>`, `COOL;<0-100>`,
`OFF`, `ESTOP`, and the Artisan PID forms `PID;ON`, `PID;OFF`, `PID;SV;<n>`,
`PID;KP;<n>`, `PID;KI;<n>`, `PID;KD;<n>`, `PID:<heat>;<fan>;<setpoint>`.

The conversion follows the TC4 channel convention (channel 1 = ET, channel 2 =
BT; commands as in the `TC4-shield/.../aArtisan/commands.txt` grammar). Note that
the community Cubean/Skywalker firmware duplicated the bean temperature into both
the ET and BT fields, which hid any ordering bug; this firmware sends the
explicit `-1.0` ET sentinel instead.

PID commands are acted on by the `cubean_pid` component (attached to the bridge
by the application): `PID;ON` enables automatic heater control, `PID;OFF`
returns to manual with the heater off, `PID;SV;<n>` sets the setpoint and
`PID;KP/<KI/KD>;<n>` retune the running controller. The Artisan form
`PID:<heat>;<fan>;<setpoint>` applies heat and fan manually and stores the
setpoint. `OT1`, `COOL`, `OFF` and `ESTOP` always take the heater back to manual
control. See `docs/pid_control.md` for the algorithm, defaults and fail-safe.

In **monitor-only** mode the ESP32 does not drive the roaster; the factory panel
does. There the `heat`/`fan` fields of the status line echo the latest control
frame tapped from the factory panel, so a connected host sees the panel's real
settings rather than the ESP32's own `commanded_` state. The TC4 status line has
no field for drum, cooling state or filter: those are decoded from the panel tap
and logged at debug level only, matching the reference firmware, which reports
them over a separate JSON/WebSocket API rather than the TC4 `READ` line.

## Configuration

`make menuconfig-roastersim` → **Cubean BLE TC4 stream (HiBean/Artisan)**:

- `CUBEAN_BLE_ENABLE` — start the bridge from `app_main` (requires Bluetooth +
  NimBLE; default `y` when Bluetooth is available).
- `CUBEAN_BLE_DEVICE_NAME` — advertised name (default `CUBEAN_ESP32`).
- `CUBEAN_BLE_PREFERRED_MTU` — requested ATT MTU (default 158).
- `CUBEAN_BLE_STREAM_INTERVAL_MS` — 0 = strictly polled (HiBean writes `READ`);
  non-zero additionally pushes a status line at that period.

`sdkconfig.defaults` enables Bluetooth with the NimBLE host so the BLE component
is built. `sdkconfig.qemu.defaults` disables Bluetooth: QEMU does not emulate it,
so the BLE component compiles a null stream there and the firmware still links.
The simulated-roaster overlay (`sdkconfig.roastsim.defaults`) enables
`CONFIG_CUBEAN_ROASTSIM_ENABLE`, which feeds this transport (and the USB-Serial
transport) from synthetic data instead of the roaster UART. It does not change
the polled-vs-stream decision: a simulator build is strictly polled
(`CUBEAN_BLE_STREAM_INTERVAL_MS=0`) just like production, and
`CONFIG_CUBEAN_ROASTSIM_INTERVAL_MS` only sets the synthetic frame cadence.

## Validation

- `make build-roastersim` — hardware tree (NimBLE backend) compiles and links.
- `make configure-qemu` + `cmake --build build-qemu` — emulated tree (null stream)
  compiles and links.
- Host-side: `cubean_tc4_protocol` is pure C++ and its status/command codec can be
  compiled and asserted with a normal C++17 compiler (no ESP-IDF required).
- On hardware, connect with nRF Connect or HiBean to `CUBEAN_ESP32`, subscribe to
  the TX characteristic, write `READ` to RX and observe `0,...,...\r\n` on TX.
