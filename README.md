# Cubean Coffee Roaster with ESP32

Goal: Use an ESP32-series microcontroller (ESP32S3) to control the Cubean (ITOP CBR-3) coffee roaster, and connect via Bluetooth LE to other applications and devices.


## Build Environment

ESP-IDF **v6.1.1** (latest stable) is used within a Docker container to build the project.

The container is based on Espressif's official `espressif/idf:v6.1.1` image (Ubuntu 24.04, toolchains and Python environment preinstalled). A multi-stage build keeps the core toolchain in a separate stage, so re-building the leaf build container (extra tooling, user mapping) never re-downloads or re-builds the ESP-IDF toolchain.

Layout:
- `Dockerfile`: stage `idf` (Espressif image, core dependencies) → stage `dev` (non-root user matching the host UID/GID, `clang-format`/`clang-tidy`, ccache).
- `compose.yaml`: `idf` service for build/configure, `flash` service (profile `flash`) that also maps the USB-serial/JTAG device.
- `Makefile`: thin wrappers around `idf.py` inside the container.

Quick start:

```sh
make image                 # build the container (first run pulls ~4 GB)
make set-target            # idf.py set-target esp32s3
make build                 # idf.py build
make flash-monitor         # flash + serial monitor on /dev/ttyACM0 (PORT=... to override)
make menuconfig            # interactive configuration
make shell                 # arbitrary work inside the environment
```

`make help` lists all targets. The ccache directory lives in a named Docker volume, so rebuilds are fast even across containers; the image sets `CCACHE_COMPILERCHECK=content` because Docker reports unstable toolchain mtimes, which would otherwise force a 100% cache miss on every build.


## Firmware Build System (CMake)

The firmware is built with the ESP-IDF CMake build system (see the ESP-IDF "Get Started (CMake)" guide). Project layout:

- `CMakeLists.txt` — project definition; the order `cmake_minimum_required()` → `include($ENV{IDF_PATH}/tools/cmake/project.cmake)` → `project(cubean_esp32)` is required by ESP-IDF.
- `main/CMakeLists.txt` — `idf_component_register(...)` for the `main` component.
- `main/main.c` — application entry point (`app_main`).
- `sdkconfig.defaults` — default configuration; pins `CONFIG_IDF_TARGET="esp32s3"` so no explicit target selection is needed.
- `components/<name>/` — additional ESP-IDF components (UART link to HW Control, BLE stream, MQTT bridge, ...). They are discovered automatically and pulled into `main` via `PRIV_REQUIRES`.
- `sdkconfig` and `build/` — generated, not committed.
- `.clang-format` — code style used by `make fmt` (ESP-IDF C style: 4-space indent, braces on their own line, 120 columns).

Build steps from the ESP-IDF guide and their containerised equivalents:

| ESP-IDF guide step | Command here |
| --- | --- |
| `idf.py set-target esp32s3` | `make set-target` |
| `idf.py menuconfig` | `make menuconfig` |
| `idf.py build` | `make build` |
| `idf.py -p PORT flash monitor` | `make flash-monitor` |
| `idf.py size` | `make size` |

`make build` calls `idf.py build`, which drives CMake + Ninja in `build/`. To drive CMake directly, `make configure` (`cmake -B build -G Ninja -DIDF_TARGET=esp32s3`) and `make compile` (`cmake --build build`) are also provided; `idf.py` remains the preferred entry point because it also manages `sdkconfig` and target selection.


## Concepts

The Cubean sensors and actuators are controlled by a PCB (HW Control). 
HW Control is connected to a System Controller with a UART connection.

This ESP32 system operates as the System Controller.

A Roast Controller is a user-facing device that displays sensor data during the roast (temperature), and produces control commands to the System Controller.
A required Roast Controller is the Artisan Scope: `https://github.com/artisan-roaster-scope/artisan`

The System Controller connects to the Roast Controller through several means:
- Bluetooth data stream: to connect to external systems
- Internal software interface: when the ESP32 acts as the roast controller directly, a separate software module is executing as Roast Controller

The Bluetooth LE data stream must encapsulate the underlying wire protocol between the Roast Controller and System Controller.

## Protocols between Roast Controller and System Controller
The Cubean ESP32 System Controller supports the following protocols
- Kaleido / HiBean via Bluetooth LE
- MQTT via Bluetooth LE software bridge

## Electrical Connections
ESP32 connects to the Cubean UART interface using the ESP32 USB-C interface; however, it does not use the USB protocol and instead simply adapts the wires within the USB port: VBUS, GND, D+, and D- where D+ and D- are used for the Tx and Rx to/from the roaster's UART.

D+ and D- MUST use a voltage divider to bring the roaster's +5 digital signal to 3.3V max.
A 10K and 20K resistor divider on the "RX pin from roaster" is used.

## Supported Microcontrollers
- ESP32S3