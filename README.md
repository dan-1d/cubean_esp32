# __CuLink__ Cubean Coffee Roaster with ESP32

Goal: Use an ESP32-series microcontroller (ESP32S3) to control the Cubean (ITOP CBR-3) coffee roaster, and connect via Bluetooth LE to other applications and devices.

CuLink can be used in two ways:
- **Full control** of Cubean (send commands and receive data)
- **Monitor-only** mode: receive data from roaster, and listen to control panel commands


## Concepts

The Cubean sensors and actuators are controlled by a PCB (`HW Control`). 
HW Control is connected to a `System Controller` with a UART connection.
The protocol between the HW Control and System Controller is described in: `https://skywiki.coffee/books/modifications/page/cubean`

This ESP32 system operates as the System Controller (in Full control mode) or listens to the factory control panel System Controller (in Monitor-only mode).

A Roast Controller is a user-facing device that displays sensor data during the roast (temperature), and produces control commands to the System Controller.
A required Roast Controller is the Artisan Scope: `https://github.com/artisan-roaster-scope/artisan`

The System Controller connects to the Roast Controller through several means:
- Bluetooth data stream: to connect to external systems
- Internal software interface: when the ESP32 acts as the roast controller directly, a separate software module is executing as Roast Controller

The Bluetooth LE data stream must encapsulate the underlying wire protocol between the Roast Controller and System Controller.

## Protocols between Roast Controller and System Controller
The Cubean ESP32 System Controller supports the following protocols
- TC4-style via Bluetooth LE (HiBean)
- TC4-style via USB serial direct to host computer (Artisan Scope)

## PID temperature control
CuLink can hold a bean-temperature setpoint itself, so Artisan/HiBean PID
commands work without an extra controller. The `cubean_pid` component runs a
`PID_v1`-compatible loop (manual/automatic modes, retuning, anti-windup) on the
decoded bean temperature and drives the heater. It starts in manual mode and
fails safe (heater off, back to manual) when the roaster stops reporting, and it
only runs in full-control mode. Defaults are compile-time values in
`components/cubean_pid/include/cubean_pid_config.hpp` (no Kconfig menu); see
`docs/pid_control.md`.

## Electrical Connections
The ESP32-S3 has two independent links:

- **Roaster link — real UART0.** Uses the ESP32-S3 default UART0 pins
  **GPIO43 (TX)** and **GPIO44 (RX)**. (Earlier builds reused the native-USB
  D+/D- pins GPIO19/20 as a plain UART; that is no longer the case.)
- **Host link — native USB-Serial/JTAG.** The USB-Serial/JTAG peripheral on
  GPIO19/20 appears on the host computer as a USB serial port (`/dev/ttyACM0`
  or a COM port). Artisan Scope opens it **directly** in TC4 mode, sending and
  receiving the TC4 ASCII lines over USB — no UART and no Python bridge. See
  `docs/usb_serial_artisan.md`.

> **Console note.** UART0 is now the roaster link and the USB-Serial/JTAG port
> is the TC4 host link, so neither can also carry the ESP-IDF log console on a
> build that uses both. The direct-USB build disables the console; see
> `docs/usb_serial_artisan.md` and `sdkconfig.usb-serial.defaults`.


**Voltage Warning**
UART input signals into the ESP32 MUST use a voltage divider to bring the roaster's +5 digital signal to 3.3V max.

A 1K and 2K resistor divider on the roaster's `Tx` pins (connected to CuLink's `Rx` pins) should be used.

```text
Roaster_Tx: (+5V digital signal)
  |
 (1k)
  |
  -------- CuLink Rx input pin (~3.3V)
  |
 (2k)
  |
 GND
```

### Full Control Mode
- Connect roaster's `HW Control Tx UART pin` to CuLink UART0 **RX (GPIO44)** (through the 1K/2K divider)
- Connect roaster's `HW Control Rx UART pin` to CuLink UART0 **TX (GPIO43)**

### Monitor Mode
- Connect roaster's `HW Control Tx UART pin` to CuLink **UART0 RX (GPIO43)** (through the divider)
- Connect factory control panel System Controller's `Tx UART pin` to CuLink **UART1 RX (GPIO44)** (through the divider)
- Maintain the factory connection between the factory control panel and HW Control Unit

In monitor mode both lines are inputs, so the `cubean_uart_interface` component
opens **two RX-only UARTs**: the roaster status stream on `UART0` (GPIO43) and the
factory panel's command stream on `UART1` (GPIO44). Both TX pins are left
unassigned. Transmitting is disabled (`can_transmit() == false`, `send()` returns
`false`). Select the mode in `make menuconfig-roastersim` → *Cubean UART interface* →
*Operating mode* (or via `CONFIG_CUBEAN_UART_MODE_MONITOR`); the panel endpoint is
configured with `CONFIG_CUBEAN_UART_PANEL_RX_GPIO` (default 44) and
`CONFIG_CUBEAN_UART_PANEL_PORT` (default 1, must differ from the roaster UART
port).

### Panel state and temperature-curve selection (future consideration)

The factory panel's 11-byte control frames carry more than heat and fan. Byte
`[7]` — the same `family | state` byte CuLink writes when it is the System
Controller — is decoded by `ControllerToRoasterFrame::deserialize()` as:

| Nibble | Field | Values |
|---|---|---|
| high | temperature family | `0x20` LOW (below ~80 °C), `0x30` HIGH |
| low | roaster state | `0x0` idle, `0x5` active, `0x6` active-cooling-auto, `0x8` bean-cooling-low-temp, `0xE` bean-cooling-high-temp |

`[2]` is the air-filter level (1–5), `[4]` heat (0–100), `[5]` fan (0–100) and
`[6]` the drum/mode byte (`0x02` running, `0x00` stopped).

In monitor mode CuLink currently mirrors the panel's `[4]`/`[5]` heat and fan
into the TC4/HiBean status line (`0,-1.0,BT,heat,fan`) so a connected host sees
the panel's real settings. The drum, cooling-state and filter bytes are decoded
but only logged at debug level, because the TC4 `READ` line has no fields for
them (the reference firmware reports them over a separate JSON/WebSocket API).

CuLink now uses the panel's `[7]` family nibble to decode temperature whenever a
fresh panel frame is available (2 s TTL, matching the reference's
`PANEL_TTL_MS`). The accepted families are `0x00`/`0x20`/`0x60` = LOW (below
~80 °C) and `0x30`/`0x70` = HIGH (above ~80 °C); an unrecognised nibble uses the
reference fallback (LOW poly3 vs HIGH poly3, whichever is closer to 80 °C). The
state nibble (idle / active / cooling) is still only logged; using it to label or
gate reported values remains future work.

When no panel is fresh (full-control mode, or the panel is unplugged),
`MetricHandler` uses the reference automatic selector: 78/80 °C thresholds with a
2 °C margin, continuity inside the boundary band, a 2-sample debounce with a
1.5 s cooldown between switches, a 4 °C/s rate limit, EMA 0.3 and a 50 °C
plausibility guard. It also adds a raw-domain guard: codes ≥ 3820 can only be
LOW and codes ≤ 1800 can only be HIGH, so a roaster booting very hot locks the
correct range on the first sample. Codes in between are fundamentally ambiguous
from a single reading; the BOOT/"B" button is the manual override until signal
capture identifies a native range/family byte.

### Temperature curve button (GPIO0)

If the roaster is already in the upper part of the temperature range when the
firmware boots, the automatic continuity selection still starts on the LOW curve
and can report ~8 °C for a roaster above ~80 °C. The board's BOOT/"B" button
(GPIO0 on both the ESP32-S3-Zero and the ESP32-S3-DevKitC-1, active low) is used
as a manual override:

| Press | Forced curve |
|---|---|
| 1st | HIGH (upper range) |
| 2nd | LOW (lower range) |
| 3rd | HIGH ... |

The button is polled by `cubean_curve_button` (20 ms poll, 60 ms debounce) and
sets the curve through `Tc4Bridge::set_temperature_curve()`. Each press is logged
(`button pressed: temperature curve -> HIGH (upper range)`). Configure it in
`make menuconfig-roastersim` → *Cubean curve button* (`CONFIG_CUBEAN_CURVE_BUTTON_*`). The
setting is not persisted: a reboot returns to automatic selection. Holding BOOT
while resetting still enters the ROM download mode, as on any ESP32-S3 board.


## Supported Boards
- ESP32-S3 (all boards below are ESP32-S3)

| Board | `BOARD=` | Status LED | Curve button | Roaster UART |
| --- | --- | --- | --- | --- |
| Waveshare ESP32-S3-Zero | `s3-zero` (default) | WS2812 on GPIO21 | BOOT on GPIO0 | UART0 GPIO43/44 |
| ESP32-S3-DevKitC-1 **v1.1** | `s3-devkitc1` | WS2812 on GPIO38 | BOOT on GPIO0 | UART0 GPIO43/44 |
| ESP32-S3-DevKitC-1 **v1.0** | `s3-devkitc1-v10` | WS2812 on GPIO48 | BOOT on GPIO0 | UART0 GPIO43/44 |

> The DevKitC-1 revision is printed on the board (and differs only in the RGB
> LED GPIO: v1.1 = GPIO38, v1.0 = GPIO48). If you pick the wrong preset the
> board boots normally but the status LED stays dark. You can also switch it
> under *Cubean board* → *ESP32-S3-DevKitC-1 revision* in menuconfig.

All boards use the same ESP32-S3 target and the native USB-Serial/JTAG host
link (GPIO19/20). The board preset only supplies pin defaults; every pin can be
overridden in `make menuconfig-roastersim` → *Cubean board* / *Cubean status
LED* / *Cubean curve button* / *Cubean UART interface*.

```bash
make build-roastersim BOARD=s3-devkitc1       # simulated-roaster firmware
make build-production BOARD=s3-devkitc1       # real-roaster production firmware
make menuconfig-roastersim BOARD=s3-devkitc1
```

Each board gets its own build tree (`build/` for `s3-zero`, `build-s3-devkitc1/`
otherwise) and sdkconfig (`sdkconfig` / `sdkconfig.s3-devkitc1`), so switching
boards never reuses another board's pin configuration.

> **DevKitC-1 wiring note.** The on-board USB-to-UART bridge is wired to
> GPIO43/44. It can share the roaster RX line (the 1K/2K divider still works),
> but its idle-high TX output fights a panel tap driven onto GPIO44. If you keep
> the bridge connected, move the roaster/panel RX pins in *Cubean UART
> interface* (e.g. `CONFIG_CUBEAN_UART_TX_GPIO` / `PANEL_RX_GPIO`) to free pins
> - avoid 0/3/45/46 (strapping), 19/20 (native USB), 26-37 (flash/PSRAM on
> WROOM modules). The native USB-Serial/JTAG port stays the TC4/Artisan link.

# Bluetooth Design

## References
- ESP32```https://dev.to/effessdev/esp-idf-bluetooth-le-tutorial-53c```
- ESP32 BLE use with Artisan communication, wifi setup, etc.. ```https://github.com/IiemB/Croaster/tree/master```


# Build Environment

ESP-IDF **v6.1.1** (latest stable) is used within a Docker container to build the project.

The container is based on Espressif's official `espressif/idf:v6.1.1` image (Ubuntu 24.04, toolchains and Python environment preinstalled). A multi-stage build keeps the core toolchain in a separate stage, so re-building the leaf build container (extra tooling, user mapping) never re-downloads or re-builds the ESP-IDF toolchain.

Layout:
- `Dockerfile`: stage `flash` (esptool + serial monitor, used only for `make flash-roastersim`/`make monitor-roastersim`) and stage `dev` (Espressif's image plus host-side tooling such as `clang-format`/`clang-tidy`/`clang-tools`, a non-root user matching the host UID/GID, and ccache). `dev` is the last stage, so a plain `docker build .` produces the build image; `make image` builds it through compose.
- `.env`: single source of truth for `IDF_VERSION`, `ESPTOOL_VERSION` and `ESP_IDF_MONITOR_VERSION` (read by `docker compose` and included by the Makefile; the Dockerfile ARG defaults mirror it for standalone builds — bump both together).
- `compose.yaml`: `idf` service for build/configure, `flash` service (profile `flash`) that maps the USB-serial/JTAG device and runs the small `flash` stage.
- `Makefile`: thin wrappers around `idf.py` inside the container.

Quick start:

```sh
make image                 # build the build image via compose (first run pulls ~4 GB; ~9 GB on disk)
make set-target            # idf.py set-target esp32s3
make build-roastersim          # idf.py build (simulated-roaster firmware)
make flash-monitor-roastersim  # flash + serial monitor on /dev/ttyACM0 (PORT=... to override)
make run-qemu                  # run the firmware in the emulated ESP32-S3 (see below)
make menuconfig-roastersim     # interactive configuration
make shell                 # arbitrary work inside the environment
```

`make help` lists all targets. The ccache directory lives in a named Docker volume (`CCACHE_MAXSIZE=5G`), so rebuilds are fast even across containers; the image sets `CCACHE_COMPILERCHECK=content` because Docker reports unstable toolchain mtimes, which would otherwise force a 100% cache miss on every build. `HOST_UID`/`HOST_GID` (default: your `id -u`/`id -g`) are exported to compose so the container user always matches the host, also when the image is built through compose rather than `make image`.

### Flashing over USB

The firmware is flashed through the ESP32-S3's USB-serial/JTAG port. Flashing
does not need the ESP-IDF toolchain: `make build-roastersim` already writes
`build/flash_args` (offsets plus flash mode/frequency/size) and the port is a
plain serial port to `esptool`. The `flash` compose service therefore runs a
separate `flash` Dockerfile stage (`python:3.14-slim` + `esptool` +
`esp-idf-monitor`, ~200 MB) instead of the ~9 GB build image, so the Docker
engine that owns the USB device never needs a copy of the toolchain. Builds stay
wherever your active `docker` context points; the two versions
(`ESPTOOL_VERSION`, `ESP_IDF_MONITOR_VERSION`) are pinned to the ones shipped
inside `espressif/idf:${IDF_VERSION}`, live in `.env`, and must be bumped
together with it. The flasher base image is digest-pinned (`python:3.14-slim`),
and every `make flash-*`/`make monitor-*` runs `docker compose run --build
flash`, so the flasher image is built in the device engine on first use and
refreshed whenever a version (or the Dockerfile) changes; cached layers make the
check cheap. The project tree is mounted read-only in that container.

Two host-side conditions must hold:

1. **The engine must see the device.** Docker Desktop (and any other engine that
   runs in a VM) has no access to the host's `/dev/ttyACM0`; `make flash-roastersim` then
   fails with `error gathering device information while adding custom device
   "/dev/ttyACM0": no such file or directory`. The device targets therefore use
   the native engine by default (`DEVICE_CONTEXT=default`), independent of the
   `docker` context that is active for builds. Point `DEVICE_CONTEXT` at another
   context if your daemon listens elsewhere:

   ```sh
   make flash-roastersim DEVICE_CONTEXT=default   # the default; override when needed
   ```

2. **The container user must own the port's group.** The device node keeps the
   gid that owns it on the host (`plugdev`/46 on Debian/Ubuntu, `dialout`/20
   elsewhere), so the Makefile derives the gid from `$(PORT)` and adds it via
   `group_add` (`DEVICE_GID`). Override it only for unusual setups:

   ```sh
   make flash-roastersim DEVICE_GID=20
   ```

`PORT`, `DEVICE_GID`, `DEVICE_CONTEXT` and `HOST_UID`/`HOST_GID` are forwarded to
compose, so `make flash-roastersim PORT=/dev/ttyUSB0` maps and uses the right node, and files
the containers write stay owned by you. `make check-port` validates all of the
above before anything starts.

`make flash-roastersim` builds first (same as `idf.py flash`), then runs
`esptool --before=default-reset --after=hard-reset write-flash @flash_args` in
`build/`. `make monitor-roastersim` runs `esp_idf_monitor` on the same ELF; logs and panic
messages are decoded by the firmware, but stack-address symbolication needs the
`xtensa-esp32s3-elf` toolchain, which the small flasher image does not ship.


## Production build (real UART, no simulator)

The default `make build-roastersim` build (shared `sdkconfig.defaults` plus the
`sdkconfig.roastsim.defaults` overlay) is the **simulated-roaster** configuration:
`CONFIG_CUBEAN_ROASTSIM_ENABLE=y` serves a synthetic bean-temperature profile
over BLE/USB and never touches the roaster UART. For a real deployment use the
production target, which builds a separate tree (`build-production/`,
`sdkconfig.production`) from `sdkconfig.defaults` + `sdkconfig.production.defaults`
and:

- leaves the roast simulator off (`CONFIG_CUBEAN_ROASTSIM_ENABLE` unset, its
  Kconfig default) so the TC4 bridge reads the **real roaster UART0** (GPIO43/44);
- keeps **monitor-only** mode (`CONFIG_CUBEAN_UART_MODE_MONITOR=y`) — the factory
  panel still owns the roaster; the ESP32 taps UART0 (roaster status) and UART1
  (panel commands) and forwards decoded status to the hosts;
- keeps both host transports on: BLE NUS (HiBean) and direct USB-Serial/JTAG
  (Artisan);
- disables the serial console (`CONFIG_ESP_CONSOLE_NONE`), because UART0 and the
  USB-Serial/JTAG port are both carrying data links.

```sh
make build-production            # configure + build build-production/
make flash-production            # build + flash the production image (PORT=... to override)
make menuconfig-production       # adjust the production config interactively
```

The QEMU "simulator" flow (`make sim-qemu`, `utilities/cubean_simulator.py`) is a
development-only path and is never part of a hardware flash, so nothing needs to
be disabled for it.

To produce the same tree by hand:

```sh
cmake -B build-production -G Ninja -DIDF_TARGET=esp32s3 \
  -DSDKCONFIG=sdkconfig.production \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.production.defaults"
idf.py -B build-production build
```

## BLE bring-up without the roaster (roast simulator)

If a BLE scanner does not see the device, isolate Bluetooth from the roaster
link. With `CONFIG_CUBEAN_ROASTSIM_ENABLE=y` the firmware starts the
NUS/TC4-HiBean bridge on a synthetic bean-temperature profile
(`Transport::Mock`) instead of the Cubean UART, so the roaster UART0
(GPIO43/44) is never touched. The device advertises and serves synthetic status
lines regardless of the UART bring-up.

This is the **default build**: `sdkconfig.defaults` enables
`CONFIG_BT_ENABLED`, `CONFIG_BT_NIMBLE_ENABLED` and `CONFIG_CUBEAN_BLE_ENABLE`
(with the serial console enabled), and the `sdkconfig.roastsim.defaults` overlay
sets `CONFIG_CUBEAN_ROASTSIM_ENABLE=y`. Toggle it in
`make menuconfig-roastersim`:

- *Cubean roast simulator (synthetic roaster)* → **Use the on-device roast
  simulator (no roaster UART)**.
- Component config → *ESP System Settings* → console channels. The defaults use
  UART0 as the console. The USB-Serial/JTAG port is used by the direct TC4 link,
  so it is not a console mirror; `make monitor-roastersim` on `/dev/ttyACM0` shows TC4 data,
  not logs (logs are on the UART0 pins).

`make build-roastersim` passes both files explicitly
(`SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.roastsim.defaults"`) so a
fresh configuration gets the same result. Build, flash and monitor as usual:

```sh
make build-roastersim
make flash-monitor-roastersim
```

Expected output on the serial console, then the device should appear in a BLE
scanner as `CUBEAN_ESP32` (or the configured `CONFIG_CUBEAN_BLE_DEVICE_NAME`):

```
I (xxx) cubean_mock: mock roaster started (no UART, 200 ms between frames)
I (xxx) cubean_ble: NUS advertising as "CUBEAN_ESP32"
I (xxx) cubean_hibean_app: HiBean/TC4 bridge started (BLE name "CUBEAN_ESP32", MTU 158, mode monitor-only, roast simulator data)
I (xxx) cubean_ble: central connected
I (xxx) cubean_hibean: HiBean subscribed
```

Connect HiBean/Artisan in TC4 mode: the status lines
(`0,<ET>,<BT>,<heat>,<fan>`, i.e. TC4 channel 1 = ET, channel 2 = BT) carry the
synthetic profile and, like the production build, are returned for each `READ`
(HiBean polls). The simulator uses the same stream decision as a real build, so
setting `CONFIG_CUBEAN_BLE_STREAM_INTERVAL_MS` (e.g. 200) additionally pushes a
status line at that period while a client is subscribed. Commands from the
client are accepted and logged (`cubean_mock: TX (mock) ...`) but never
transmitted. The readings are a fixed profile, not measurements.


## Firmware Build System

The firmware is built with the ESP-IDF CMake build system (see the ESP-IDF "Get Started (CMake)" guide). Project layout:

- `CMakeLists.txt` — project definition; the order `cmake_minimum_required()` → `include($ENV{IDF_PATH}/tools/cmake/project.cmake)` → `project(cubean_esp32)` is required by ESP-IDF.
- `main/CMakeLists.txt` — `idf_component_register(...)` for the `main` component.
- `main/main.cpp` — application entry point (`app_main`).
- `sdkconfig.defaults` — shared project configuration; pins `CONFIG_IDF_TARGET="esp32s3"` so no explicit target selection is needed. `sdkconfig.board-<board>.defaults` selects the physical board (per-board pin defaults); `sdkconfig.roastsim.defaults` adds the simulated-roaster overlay used by `make build-roastersim`. The Makefile composes them in that order for every build flavor.
- `components/<name>/` — additional ESP-IDF components (UART link to HW Control, BLE stream, TC4/HiBean bridge, PID control, MQTT bridge, ...). They are discovered automatically and pulled into `main` via `PRIV_REQUIRES`.
- `sdkconfig` and `build/` — generated, not committed.
- `.clang-format` — code style used by `make fmt` (ESP-IDF C style: 4-space indent, braces on their own line, 120 columns).

> **Renamed Kconfig symbols (migration).** The roast-simulator options were
> renamed from `CONFIG_CUBEAN_BLE_DUMMY_*` to `CONFIG_CUBEAN_ROASTSIM_*`, and the
> `sdkconfig.ble-demo.defaults` snippet was removed. If you have an existing
> generated `sdkconfig` (or `sdkconfig.qemu` / `sdkconfig.production`), delete it
> (or run `make fullclean`) so the defaults are re-applied; otherwise the new
> options keep their Kconfig default (`CUBEAN_ROASTSIM_ENABLE=n`).

Build steps from the ESP-IDF guide and their containerised equivalents:

| ESP-IDF guide step | Container Command (with `make`) |
| --- | --- |
| `idf.py set-target esp32s3` | `make set-target` |
| `idf.py menuconfig` | `make menuconfig-roastersim` |
| `idf.py build` | `make build-roastersim` |
| `idf.py -p PORT flash monitor` | `make flash-monitor-roastersim` |
| `idf.py size` | `make size` |

`make build-roastersim` calls `idf.py build`, which drives CMake + Ninja in `build/` (`build-s3-devkitc1/` for `BOARD=s3-devkitc1`). To drive CMake directly, `make configure-roastersim` (`cmake -B build -G Ninja -DIDF_TARGET=esp32s3 -DSDKCONFIG=sdkconfig -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.board-s3-zero.defaults;sdkconfig.roastsim.defaults"`) and `make compile-roastersim` (`cmake --build build`) are also provided; `idf.py` remains the preferred entry point because it also manages `sdkconfig` and target selection.


## Running in QEMU

Espressif's QEMU fork and `idf.py qemu` are already part of the build image, so no host tooling or device is needed (`make flash-roastersim` remains hardware-only). `idf.py qemu` builds the firmware, merges the flash image into `build-qemu/qemu_flash.bin`, generates `build-qemu/qemu_efuse.bin`, and boots the emulated ESP32-S3:

```sh
make run-qemu            # build + run, with the IDF monitor attached (exit: Ctrl-])
make console-qemu    # build + run with QEMU's own stdio console (exit: Ctrl-A, q, Enter)
make menuconfig-qemu # menuconfig for the QEMU build
```

Expected output (the app then returns to the idle task; the `cubean_uart`
lines appear because `sdkconfig.qemu.defaults` enables the bring-up demo, and
monitor-only is the default operating mode):

```
I (139) main_task: Calling app_main()
I (139) cubean: Cubean ESP32 roaster controller starting (target esp32s3)
I (139) cubean_uart: cubean_uart_rx RX listening on UART1 at 9600 baud
I (149) cubean_uart: cubean_uart_pnl RX listening on UART2 at 9600 baud
I (149) cubean_uart: monitor-only mode: roaster RX on UART1, panel RX on UART2 (TX disabled)
I (149) cubean_uart: Cubean UART interface started in monitor-only mode (roaster RX on UART1, panel RX on UART2)
I (149) main_task: Returned from app_main()
```

In full-control mode (select *Cubean UART interface* -> *Operating mode*, or set
`CONFIG_CUBEAN_UART_MODE_FULL_CONTROL`) the same block shows one full-duplex
channel and no panel RX:

```
I (156) cubean_uart: full-control mode: roaster RX/TX on UART1
I (164) cubean_uart: Cubean UART interface started in full-control mode (roaster RX/TX on UART1)
```

QEMU uses a **separate build tree and configuration** (`build-qemu/`, `sdkconfig.qemu`), generated from `sdkconfig.defaults` + `sdkconfig.qemu.defaults`. The latter sets `CONFIG_ESP_CONSOLE_SECONDARY_NONE=y`: QEMU does not emulate the USB-Serial-JTAG peripheral, and with the secondary USB console enabled (the hardware default) startup blocks in `usb_serial_jtag_conn_status_init()` waiting for a BBPLL calibration that never completes. The hardware build keeps the USB console because it is what mirrors UART0 logs to `/dev/ttyACM0` for `make monitor-roastersim`.

To debug with GDB, use a named container so both terminals share the QEMU network namespace:

```sh
# terminal 1: start QEMU and wait for GDB
docker compose run --rm --name cubean-qemu idf \
  idf.py -B build-qemu qemu --gdb monitor
# terminal 2: attach
docker compose exec cubean-qemu idf.py -B build-qemu gdb
```

QEMU limitations relevant to this project: the CPU, UART peripherals (UART0/1/2), flash, eFuse, timers and GDMA are emulated, but **Wi-Fi, Bluetooth, USB, I²C and the GPIO matrix are not**, and only the UARTs bound to a serial chardev carry data. In monitor mode both RX channels (roaster on UART1, panel on UART2) come up under QEMU, but the panel line is only exercised with real hardware connected. QEMU is therefore useful for smoke tests and protocol/state-machine logic; the BLE stream and the UART link to the roaster's HW Control must still be validated on real hardware. Nothing in the emulated flow uses KVM or host devices.


### Roaster simulator

`utilities/cubean_simulator.py` stands in for the roaster's HW Control on the firmware's `ROASTER_UART` (`UART_NUM_1`) as a full-duplex virtual UART. It emits **roaster -> controller** status frames every 200 ms and parses the **controller -> roaster** control frames the ESP32 writes back. The roaster reports **temperature only**: the reading starts at 8 and climbs by `+2` per tick over a simulated minute (300 ticks), encoded to the firmware's big-endian temperature field at `[2]/[3]`; heat and fan fields are emitted as `0`. Heat power and fan speed are *commands* on the `controller -> roaster` direction and are decoded/logged by the simulator.

```sh
make sim-qemu                              # QEMU + simulator in one container, UART1 on a unix socket
make run-sim-qemu-reuse                          # same, reusing the existing build-qemu/ (no configure step)
python3 utilities/cubean_simulator.py --help
python3 utilities/cubean_simulator.py --stdout --ticks 3      # inspect raw 11-byte frames
python3 utilities/cubean_simulator.py --stdout --temp-unit raw   # increment the raw ADC code instead of C
python3 utilities/cubean_simulator.py --stdout --csv run.csv     # also record status frames to CSV
```

`make sim-qemu` runs both processes inside the `idf` container. QEMU adds an extra serial chardev (`-serial unix:.../roaster.sock`) which maps to `serial1` -> UART1, while its `mon:stdio` console stays on UART0. The simulator connects to that socket as a client and logs to `build-qemu/cubean_sim.log`. Transports: `--unix PATH`, `--tcp HOST:PORT`, `--device /dev/ttyUSB0`, `--pty`, or `--stdout` (default, write-only).

`make run-sim-qemu-reuse` is the same run without the `configure-qemu` prerequisite: it reuses the existing `build-qemu/` tree (so run `make sim-qemu` or `make run-qemu` once first) and only re-runs `idf.py`'s build step, which does no work unless sources changed.

Both targets stop with **Ctrl-C**: QEMU runs in the background with its stdin redirected from `/dev/null`, so it does not take the terminal into raw mode and swallow Ctrl-C, and a shell trap tears down QEMU and the simulator on `SIGINT`/`SIGTERM`. The simulator's `--ticks 300` only ends the *frame stream* after ~60 s (200 ms/frame); the firmware and QEMU keep running, and the log simply goes quiet until you press Ctrl-C.

With `CONFIG_CUBEAN_UART_ENABLE_DEMO=y` the firmware decodes every received status frame with `cubean_metric_handler` and logs the bean temperature next to the raw frame, e.g.:

```
I (174) cubean_uart: RX bean_temp=7.9 C temperature_raw=3796 frame=FE EF 0E D4 00 00 02 25 AA 55 F5
```

`temperature_raw` is the 12-bit ADC code from bytes `[2]/[3]`; `bean_temp` is that code run through the LOW/HIGH family curve with the metric handler's automatic family selection, and `frame` is the complete 11-byte frame including the checksum.

`--csv PATH` records the values the controller receives (one row per **roaster -> controller** status frame) to a CSV with columns `elapsed_s, wall_time, tick, temp_c, temp_raw, heat, fan, mode, state`. It is independent of `--log`/`--quiet` and flushes every row, so the file is readable while the simulator runs. `make sim-qemu` writes it to `build-qemu/cubean_sim.csv`.

Frame layout (authoritative: `SkywalkerRoasterLab/Cubean/src/main.cpp`): `FE EF`, temperature MSB/LSB at `[2]/[3]` (status) or filter/`0x00` (control), heat at `[4]`, fan at `[5]`, mode at `[6]`, family/state at `[7]`, `AA 55` at `[8..9]`, `sum([0..9]) & 0xFF` at `[10]`. The default sweep is in degrees C (8, 10, 12, ...) encoded to the raw code the firmware decodes; `--temp-unit raw` increments the raw 12-bit code itself.

### On-device mock roaster and panel source

`Transport::Mock` (`MockUartInterface`) can synthesise **both** directions of the
Cubean link on the ESP32, with no UART and no hardware:

- **roaster -> controller** status frames with a smooth temperature profile, and
- **controller -> roaster** panel frames carrying the matching LOW/HIGH family
  nibble plus heat/fan/mode/state.

The raw code is encoded with the inverse of the firmware's LOW/HIGH curves and
decoded by the normal `MetricHandler` panel path, so the reading tracks the
simulated temperature continuously across the ~80 °C ADC hand-off. The mock is
selected with `CONFIG_CUBEAN_ROASTSIM_ENABLE=y` (the default simulated-roaster
build) and is configurable in `make menuconfig-roastersim` → *Cubean roast
simulator (synthetic roaster)*:

| Profile | Temperature schedule |
|---|---|
| **Full roast (default)** | 16 → 180 → 70 → 110 → 160 → 194 → 130 °C over 140 s |
| Normal preheat | 16 → 180 °C |
| Hot start | 90 → 180 °C |
| Drop | 190 → 60 °C |
| Hot charge | 180 → 70 → 150 °C |
| Legacy ramp | 80 ↔ 260 °C ping-pong |

The default full roast also interpolates the panel setpoints:

| t (s) | Temp °C | Heat | Fan |
|---:|---:|---:|---:|
| 0 | 16 | 100 | 20 |
| 30 | 180 | 100 | 20 |
| 40 | 70 | 60 | 50 |
| 60 | 110 | 60 | 50 |
| 90 | 160 | 40 | 80 |
| 120 | 194 | 40 | 100 |
| 140 | 130 | 0 | 100 |

It follows this timeline directly (no rate limiting) and holds the final
keyframe afterwards. `CUBEAN_ROASTSIM_RATE_DECI_C_PER_S` only applies to the
non-keyframed scenarios. `CUBEAN_ROASTSIM_EMIT_PANEL` (default on) publishes
the synthetic panel frames; leave it on so the family nibble selects the
correct curve. The profiles and the real decode path are covered by a host
test:

```sh
make test-mock-roaster
```

To run it and connect HiBean:

```sh
make build-roastersim
make flash-monitor-roastersim
```

Then pair HiBean with the device (`CUBEAN_ESP32` by default) in TC4 mode. The
TC4 status line is `0,-1.0,<BT>,<heat>,<fan>`; in the default monitor-only mock
configuration the heat/fan fields come from the synthetic factory panel and
follow the full-roast schedule above (for example heat 100 / fan 20 through the
first ramp, heat 60 / fan 50 during the mid-roast dip, and heat 0 / fan 100 at
the final cool-down), so HiBean displays them together with the temperature.
HiBean commands such as `OT1;` and
`OT2;` are accepted and logged. To make those host-driven setpoints the ones
echoed on the status line instead, select *Cubean UART interface* → **Full
control** (the mock still supplies the temperature and family nibble).

### Direct USB-serial (Artisan over the native USB port)

Instead of Bluetooth, the ESP32-S3 can present the TC4 stream directly on its
native **USB-Serial/JTAG** port (GPIO19/20, the connector pins that enumerate as
`/dev/ttyACM0` / a COM port). Artisan Scope opens that port in **TC4 mode** and
talks to the roaster through the ESP32 with no Python bridge and no BLE. The
`cubean_usb_serial_stream` component owns the USB pipe and reuses the same
`cubean_tc4_bridge` / `cubean_tc4_protocol` code as the BLE path.

```
Artisan (TC4, serial) ──USB──► ESP32-S3 USB-Serial/JTAG ──► Tc4Bridge
                                                              │
                                    cubean_uart_interface (UART0) ──► roaster HW Control
```

It is **enabled by default** (`CONFIG_CUBEAN_USB_SERIAL_ENABLE=y`) and runs **at
the same time as BLE**: `main/cubean_bridge_demo.cpp` builds one roaster link and
one bridge, and attaches both the BLE and the USB-Serial transports to it, so a
USB host (Artisan) and a BLE host (HiBean) share the same data and command state.
The USB-Serial link is strictly polled — sample data is sent only in reply to
Artisan's `READ`; only the BLE transport also streams unsolicited status lines.

> **Temperature units with multiple hosts.** TC4 `UNITS;<C|F>` commands to set
> the temperature scale take effect, but the unit is a single bridge-wide
> setting rather than a per-connection one. If multiple devices are receiving
> the data (for example HiBean over BLE and Artisan over USB-Serial) and they
> request different units, the last `UNITS` command wins and the other host may
> receive erroneous (wrong-scale) temperature data. Configure the same unit on
> every connected host, or connect only one host at a time.

The default build keeps the roast simulator on, so both hosts see the synthetic
profile until the roaster is attached (disable `CONFIG_CUBEAN_ROASTSIM_ENABLE`).
Because the USB-Serial/JTAG port carries TC4, it cannot also be the log console;
logs stay on UART0 for the simulated-roaster build. See `docs/usb_serial_artisan.md`.

### Artisan BLE bridge

`utilities/artisan_ble_bridge/artisan_ble_bridge.py` exposes the device's
TC4/HiBean stream (the same NUS/ASCII dialect Artisan uses) as a serial port, so
**Artisan Scope in TC4 mode** can connect to the ESP32 over Bluetooth LE. On
Linux/macOS it creates a PTY and prints the path (plus a stable
`/tmp/artisan_tc4` symlink); on Windows it uses one end of a virtual COM port
pair (created with e.g. SerialTool or Virtual Serial Port Driver) and tells you
which port to select in Artisan. With no
arguments it auto-discovers `CUBEAN_ESP32`, bridges, and reconnects on its own.

```sh
python3 -m pip install -r utilities/artisan_ble_bridge/requirements.txt
python3 utilities/artisan_ble_bridge/artisan_ble_bridge.py            # common case
python3 utilities/artisan_ble_bridge/artisan_ble_bridge.py --dummy    # no hardware
```

See `docs/artisan_ble_bridge.md` and
`utilities/artisan_ble_bridge/README.md` for setup and options.

