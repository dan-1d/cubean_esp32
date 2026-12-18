# Cubean ESP32 roaster controller - build environment entry points.
#
# The firmware itself is built by ESP-IDF's CMake build system (CMakeLists.txt,
# main/CMakeLists.txt, sdkconfig.*.defaults). This Makefile is only a thin Docker
# wrapper around it: every target runs `idf.py` (or plain `cmake`) inside the
# container described by compose.yaml, so the host needs nothing but docker.
#
# Override variables on the command line, e.g.
#   make build-roastersim IDF_VERSION=v6.1.1 TARGET=esp32s3 PORT=/dev/ttyACM0
#   make build-roastersim BOARD=s3-devkitc1
#
# Toolchain/flasher versions live in .env so `make` and `docker compose` agree
# (compose reads it directly; the Makefile includes it here). Command-line
# overrides still win over both.
-include .env

IDF_VERSION ?= v6.1.1
PORT        ?= /dev/ttyACM0
TARGET      ?= esp32s3
# Board preset (sdkconfig.board-<board>.defaults). s3-zero is the Waveshare
# ESP32-S3-Zero (also the module on the CuLink carrier), s3-devkitc1 the Espressif
# ESP32-S3-DevKitC-1 v1.1 (RGB LED on GPIO38) and s3-devkitc1-v10 the initial
# v1.0 revision (RGB LED on GPIO48). The preset only selects per-board pin
# defaults for the status LED, curve button and roaster UART; every pin stays
# overridable in menuconfig. Each board gets its own build tree and sdkconfig
# (below) so switching BOARD cannot reuse stale pins.
BOARD       ?= s3-zero
COMPOSE     ?= docker compose
ARGS        ?=

# Device targets (flash/monitor/erase) need an engine that can see the host's
# USB-serial/JTAG node. Docker Desktop runs its engine inside a VM, where
# /dev/ttyACM0 does not exist ("error gathering device information while adding
# custom device ... no such file or directory"), so they default to the native
# engine. Point DEVICE_CONTEXT at another context if your daemon lives elsewhere.
DEVICE_CONTEXT ?= default
# gid that owns $(PORT) on the host (e.g. plugdev 46 on Debian/Ubuntu, dialout
# 20 elsewhere). The device node keeps that gid inside the container, so it must
# be added explicitly.
DEVICE_GID ?= $(shell stat -c '%g' $(PORT) 2>/dev/null || echo 20)

# Firmware flashing uses the small "flash" image stage (esptool + serial
# monitor, ~200 MB) rather than the ~9 GB build image, so the device engine
# never needs a copy of the toolchain image.
PROJECT      ?= cubean_esp32
FLASH_BAUD   ?= 460800
MONITOR_BAUD ?= 115200
HOST_UID     ?= $(shell id -u)
HOST_GID     ?= $(shell id -g)

# Compose resolves its variables from the environment (plus .env). The image's
# non-root user must match the host, and compose's own ${UID:-1000} fallback is
# wrong on hosts with another id because UID/GID are shell builtins that are
# never exported. Export the computed values so `make image` (compose build) and
# the flash service always agree.
export IDF_VERSION ESPTOOL_VERSION ESP_IDF_MONITOR_VERSION
export HOST_UID HOST_GID

# Build tree / sdkconfig the flash and monitor services operate on. The
# production targets override this; build/ stays the default simulated-roaster
# tree for BOARD=s3-zero. Other boards get their own tree/sdkconfig.
BUILD_DIR    ?= $(if $(filter s3-zero,$(BOARD)),build,build-$(BOARD))

# Simulated-roaster build (the default build/ tree): the shared project defaults,
# the board preset and the roast-simulator overlay (synthetic roaster, no UART).
# ESP-IDF only auto-loads sdkconfig.defaults, so the overlays must be named
# explicitly.
ROASTSIM_SDKCONFIG         ?= $(if $(filter s3-zero,$(BOARD)),sdkconfig,sdkconfig.$(BOARD))
ROASTSIM_SDKCONFIG_DEFAULTS ?= sdkconfig.defaults;sdkconfig.board-$(BOARD).defaults;sdkconfig.roastsim.defaults

# Forward the port (compose maps ${PORT}), the device gid, the host user and the
# engine choice to the flash service.
DEVICE_ENV = PORT=$(PORT) DEVICE_GID=$(DEVICE_GID) DOCKER_CONTEXT=$(DEVICE_CONTEXT) \
             HOST_UID=$(HOST_UID) HOST_GID=$(HOST_GID) BUILD_DIR=$(BUILD_DIR)

# Run a command in the flash container. The esptool/monitor invocations mirror
# what `idf.py flash` / `idf.py monitor` execute (see build/build.ninja).
# --build re-evaluates the flasher image (Dockerfile + ESPTOOL_VERSION /
# ESP_IDF_MONITOR_VERSION build args) on every use, so bumping a version in
# .env cannot silently keep a stale image behind the unchanged IDF_VERSION tag;
# the layers are cached, so the check costs almost nothing.
RUN_FLASH = $(DEVICE_ENV) $(COMPOSE) --profile flash run --rm --build flash
ESPTOOL   = python -m esptool --chip $(TARGET) --port $(PORT)

# QEMU emulation (see README "Running in QEMU"). QEMU needs its own sdkconfig
# because the USB-Serial-JTAG secondary console used on hardware is not
# emulated; keep the QEMU build tree separate from the hardware one.
QEMU_BUILD      ?= build-qemu
QEMU_SDKCONFIG  ?= sdkconfig.qemu
QEMU_SDKCONFIG_DEFAULTS ?= sdkconfig.defaults;sdkconfig.qemu.defaults

# Production build (see sdkconfig.production.defaults): the real roaster UART in
# monitor-only mode forwarded to BLE (HiBean) + USB-Serial (Artisan), console
# off, no roast simulator. Its own build tree keeps build/ (roastsim) and
# build-qemu/ untouched.
PROD_BUILD      ?= $(if $(filter s3-zero,$(BOARD)),build-production,build-production-$(BOARD))
PROD_SDKCONFIG  ?= $(if $(filter s3-zero,$(BOARD)),sdkconfig.production,sdkconfig.production.$(BOARD))
PROD_SDKCONFIG_DEFAULTS ?= sdkconfig.defaults;sdkconfig.board-$(BOARD).defaults;sdkconfig.production.defaults

.PHONY: help image shell idf set-target configure-roastersim compile-roastersim build-roastersim menuconfig-roastersim \
        flash-roastersim monitor-roastersim flash-monitor-roastersim erase size clean fullclean fmt lint check-port test-pid test-tc4 test-temperature-decode test-mock-roaster test-led \
        test-curve-toggle test-usb-lines \
        configure-qemu run-qemu console-qemu menuconfig-qemu sim-qemu run-sim-qemu-reuse \
        configure-production build-production menuconfig-production flash-production \
        bridge-image bridge-shell bridge-test bridge-build bridge-build-linux \
        bridge-build-windows bridge-check-windows bridge-package-windows

help: ## show this help
	@grep -hE '^[a-zA-Z_-]+:.*?## ' $(MAKEFILE_LIST) \
	  | awk 'BEGIN {FS = ":.*?## "}; {printf "  %-28s %s\n", $$1, $$2}'

image: ## build the docker image (stage "dev" on top of espressif/idf)
	$(COMPOSE) build idf

shell: ## open a bash shell inside the build environment
	$(COMPOSE) run --rm idf

idf: ## run an arbitrary idf.py command: make idf ARGS="--version"
	$(COMPOSE) run --rm idf idf.py $(ARGS)

# ---------------------------------------------------------------------------
# Rust utility: utilities/artisan_ble_to_websocket_bridge (Linux + Windows x64 cross-build)
# ---------------------------------------------------------------------------
bridge-image: ## build the Rust artisan_ble_to_websocket_bridge image (Linux + Windows x64 toolchains)
	$(COMPOSE) build bridge

bridge-shell: ## open a bash shell in the artisan_ble_to_websocket_bridge build environment
	$(COMPOSE) run --rm bridge

bridge-test: ## run the artisan_ble_to_websocket_bridge test suite (Linux, no device needed)
	$(COMPOSE) run --rm bridge cargo test --locked

bridge-build-linux: ## build the Linux artisan-ble-to-websocket-bridge binary (target/release/artisan-ble-to-websocket-bridge)
	$(COMPOSE) run --rm bridge cargo build --release --locked

bridge-build-windows: ## cross-build artisan-ble-to-websocket-bridge.exe for Windows x64 (cargo-xwin, +crt-static)
	$(COMPOSE) run --rm -e RUSTFLAGS="-C target-feature=+crt-static" bridge \
	  cargo xwin build --release --locked --target x86_64-pc-windows-msvc

bridge-check-windows: ## type-check the Windows BLE/WinRT build (all targets)
	$(COMPOSE) run --rm bridge \
	  cargo xwin check --locked --target x86_64-pc-windows-msvc --all-targets

bridge-package-windows: ## build and zip the Windows release package (dist/artisan-ble-to-websocket-bridge-win64-v*.zip)
	$(COMPOSE) run --rm bridge ./package_windows.sh

bridge-build: bridge-build-linux bridge-build-windows ## build both the Linux and Windows binaries

set-target: ## select the chip target and regenerate sdkconfig (default esp32s3)
	$(COMPOSE) run --rm idf idf.py -B $(BUILD_DIR) \
	  -D SDKCONFIG=$(ROASTSIM_SDKCONFIG) \
	  -D SDKCONFIG_DEFAULTS="$(ROASTSIM_SDKCONFIG_DEFAULTS)" set-target $(TARGET)

configure-roastersim: ## configure the simulated-roaster CMake build tree (cmake -B $(BUILD_DIR) -G Ninja)
	$(COMPOSE) run --rm idf cmake -B $(BUILD_DIR) -G Ninja -DIDF_TARGET=$(TARGET) \
	  -DSDKCONFIG=$(ROASTSIM_SDKCONFIG) \
	  -DSDKCONFIG_DEFAULTS="$(ROASTSIM_SDKCONFIG_DEFAULTS)"

compile-roastersim: ## compile the simulated-roaster CMake build tree (cmake --build $(BUILD_DIR))
	$(COMPOSE) run --rm idf cmake --build $(BUILD_DIR)

build-roastersim: ## configure and build the simulated-roaster firmware (idf.py build)
	$(COMPOSE) run --rm idf idf.py -B $(BUILD_DIR) \
	  -D SDKCONFIG=$(ROASTSIM_SDKCONFIG) \
	  -D SDKCONFIG_DEFAULTS="$(ROASTSIM_SDKCONFIG_DEFAULTS)" build

configure-qemu: ## configure the separate QEMU build tree and sdkconfig
	$(COMPOSE) run --rm idf cmake -B $(QEMU_BUILD) -G Ninja \
	  -DIDF_TARGET=$(TARGET) \
	  -DSDKCONFIG=$(QEMU_SDKCONFIG) \
	  -DSDKCONFIG_DEFAULTS="$(QEMU_SDKCONFIG_DEFAULTS)"

run-qemu: configure-qemu ## build and run the firmware in QEMU with the IDF monitor
	$(COMPOSE) run --rm idf idf.py -B $(QEMU_BUILD) qemu monitor

# The simulator and QEMU run together in one container. QEMU is started in the
# background with its stdin redirected from /dev/null so it cannot put the
# container's TTY into raw mode -- that raw mode is what otherwise swallows
# Ctrl-C into the emulated guest and leaves the terminal stuck (you would have
# to quit with QEMU's Ctrl-A x). With the TTY left cooked, Ctrl-C raises
# SIGINT, the trap tears down QEMU + simulator, and the shell returns to the
# host. `--ticks 300` still stops the frame stream after ~60 s; the firmware
# and QEMU keep running until you press Ctrl-C.
sim-qemu: configure-qemu ## run QEMU + the roaster simulator together (UART1; Ctrl-C to quit)
	$(COMPOSE) run -it --rm idf bash -lc '\
	  rm -f /project/$(QEMU_BUILD)/roaster.sock; \
	  python3 utilities/cubean_simulator.py \
	    --unix /project/$(QEMU_BUILD)/roaster.sock --retry 600 --ticks 300 \
	    --log /project/$(QEMU_BUILD)/cubean_sim.log \
	    --csv /project/$(QEMU_BUILD)/cubean_sim.csv & \
	  sim=$$!; \
	  idf.py -B $(QEMU_BUILD) qemu \
	    --qemu-extra-args="-serial unix:/project/$(QEMU_BUILD)/roaster.sock,server=on,wait=off" \
	    </dev/null & \
	  qemu=$$!; \
	  trap "kill $$sim $$qemu 2>/dev/null" INT TERM; \
	  wait $$qemu; rc=$$?; \
	  kill $$sim 2>/dev/null; wait $$sim 2>/dev/null; exit $$rc'

# Same as sim-qemu but without the configure-qemu prerequisite: it reuses an
# existing $(QEMU_BUILD) tree and lets idf.py's own (no-op) build step decide
# whether anything has to be rebuilt. Run `make sim-qemu` (or `make run-qemu`)
# once first to generate $(QEMU_BUILD)/qemu_flash.bin.
run-sim-qemu-reuse: ## run QEMU + simulator on the existing build (skips configure; Ctrl-C to quit)
	$(COMPOSE) run -it --rm idf bash -lc '\
	  rm -f /project/$(QEMU_BUILD)/roaster.sock; \
	  python3 utilities/cubean_simulator.py \
	    --unix /project/$(QEMU_BUILD)/roaster.sock --retry 600 --ticks 300 \
	    --log /project/$(QEMU_BUILD)/cubean_sim.log \
	    --csv /project/$(QEMU_BUILD)/cubean_sim.csv & \
	  sim=$$!; \
	  idf.py -B $(QEMU_BUILD) qemu \
	    --qemu-extra-args="-serial unix:/project/$(QEMU_BUILD)/roaster.sock,server=on,wait=off" \
	    </dev/null & \
	  qemu=$$!; \
	  trap "kill $$sim $$qemu 2>/dev/null" INT TERM; \
	  wait $$qemu; rc=$$?; \
	  kill $$sim 2>/dev/null; wait $$sim 2>/dev/null; exit $$rc'

console-qemu: configure-qemu ## build and run QEMU's own stdio console (exit: Ctrl-A q)
	$(COMPOSE) run --rm idf idf.py -B $(QEMU_BUILD) qemu

menuconfig-qemu: configure-qemu ## configure the QEMU build (sdkconfig.qemu)
	$(COMPOSE) run --rm idf idf.py -B $(QEMU_BUILD) menuconfig

configure-production: ## configure the production build tree (real UART, console off)
	$(COMPOSE) run --rm idf cmake -B $(PROD_BUILD) -G Ninja \
	  -DIDF_TARGET=$(TARGET) \
	  -DSDKCONFIG=$(PROD_SDKCONFIG) \
	  -DSDKCONFIG_DEFAULTS="$(PROD_SDKCONFIG_DEFAULTS)"

build-production: configure-production ## build the production firmware (monitor-only UART -> BLE/USB)
	$(COMPOSE) run --rm idf idf.py -B $(PROD_BUILD) build

menuconfig-production: configure-production ## menuconfig for the production build (sdkconfig.production)
	$(COMPOSE) run --rm idf idf.py -B $(PROD_BUILD) menuconfig

# The flash service's working dir is $(BUILD_DIR); pin it to the production tree
# so @flash_args and the ELF resolve under build-production/.
flash-production: BUILD_DIR = $(PROD_BUILD)
flash-production: check-port build-production ## build + flash the production firmware
	$(RUN_FLASH) $(ESPTOOL) --baud $(FLASH_BAUD) \
	  --before=default-reset --after=hard-reset write-flash @flash_args

menuconfig-roastersim: ## open the interactive project configuration for the simulated roaster
	$(COMPOSE) run --rm idf idf.py -B $(BUILD_DIR) \
	  -D SDKCONFIG=$(ROASTSIM_SDKCONFIG) \
	  -D SDKCONFIG_DEFAULTS="$(ROASTSIM_SDKCONFIG_DEFAULTS)" menuconfig

check-port: ## internal: verify the serial/JTAG device and the device engine
	@test -e "$(PORT)" || { \
	  echo "error: $(PORT) not found."; \
	  echo "       plug in the ESP32-S3 and check 'ls /dev/ttyACM*' (native USB-Serial/JTAG)"; \
	  echo "       or 'ls /dev/ttyUSB*' (DevKitC-1 USB-to-UART bridge), or pass PORT=..."; \
	  exit 1; }
	@docker context inspect $(DEVICE_CONTEXT) >/dev/null 2>&1 || { \
	  echo "error: docker context '$(DEVICE_CONTEXT)' does not exist."; \
	  echo "       'docker context ls' lists the engines; the device needs one that can see $(PORT)."; \
	  exit 1; }
	@case "$$(docker context inspect $(DEVICE_CONTEXT) --format '{{.Endpoints.docker.Host}}')" in \
	  *desktop*) \
	    echo "error: docker context '$(DEVICE_CONTEXT)' is Docker Desktop."; \
	    echo "       Its engine runs in a VM, so host USB devices like $(PORT) cannot be mapped."; \
	    echo "       Use the native engine instead, e.g. 'make flash-roastersim DEVICE_CONTEXT=default'."; \
	    exit 1;; \
	esac
	@docker --context $(DEVICE_CONTEXT) info >/dev/null 2>&1 || { \
	  echo "error: docker context '$(DEVICE_CONTEXT)' is not reachable."; \
	  echo "       Is the native docker daemon running?"; \
	  exit 1; }

flash-roastersim: check-port build-roastersim ## build simulated-roaster firmware, then flash over USB-serial/JTAG
	$(RUN_FLASH) $(ESPTOOL) --baud $(FLASH_BAUD) \
	  --before=default-reset --after=hard-reset write-flash @flash_args

monitor-roastersim: check-port ## attach the serial monitor for the simulated-roaster firmware (exit: Ctrl+])
	$(RUN_FLASH) python -m esp_idf_monitor --target $(TARGET) \
	  --port $(PORT) --baud $(MONITOR_BAUD) $(PROJECT).elf

flash-monitor-roastersim: flash-roastersim monitor-roastersim ## build + flash the simulated-roaster firmware, then monitor

erase: check-port ## erase the whole flash
	$(RUN_FLASH) $(ESPTOOL) erase-flash

size: ## print the firmware size report for the last build
	$(COMPOSE) run --rm idf idf.py -B $(BUILD_DIR) size

clean: ## remove build output
	$(COMPOSE) run --rm idf idf.py -B $(BUILD_DIR) clean

fullclean: ## remove build output and sdkconfig
	$(COMPOSE) run --rm idf idf.py -B $(BUILD_DIR) -D SDKCONFIG=$(ROASTSIM_SDKCONFIG) fullclean

fmt: ## clang-format all C/C++ sources under main/ and components/
	$(COMPOSE) run --rm idf bash -lc '\
	  files=$$(find main components -type f \
	    \( -name "*.c" -o -name "*.h" -o -name "*.cpp" -o -name "*.hpp" \) 2>/dev/null); \
	  if [ -n "$$files" ]; then echo "$$files" | xargs -r clang-format -i && echo "formatted"; \
	  else echo "no sources found"; fi'

lint: ## run clang-tidy over the project (requires a build)
	$(COMPOSE) run --rm idf bash -lc '\
	  [ -f $(BUILD_DIR)/compile_commands.json ] || \
	    idf.py -B $(BUILD_DIR) -D SDKCONFIG=$(ROASTSIM_SDKCONFIG) build >/dev/null && \
	  idf.py -B $(BUILD_DIR) clang-check'

test-pid: ## build and run the cubean_pid host unit tests (no device needed)
	$(COMPOSE) run --rm idf bash -lc 'g++ -std=c++17 -Wall -Wextra \
	  -Icomponents/cubean_pid/include \
	  components/cubean_pid/src/cubean_pid.cpp \
	  components/cubean_pid/test_host/pid_tests.cpp \
	  -o /tmp/cubean_pid_tests && /tmp/cubean_pid_tests'

test-tc4: ## build and run the TC4/HiBean codec host unit tests (no device needed)
	$(COMPOSE) run --rm idf bash -lc 'g++ -std=c++17 -Wall -Wextra \
	  -Icomponents/cubean_tc4_protocol/include \
	  -Icomponents/cubean_metric_handler/include \
	  -Icomponents/cubean_uart_interface/include \
	  components/cubean_tc4_protocol/src/tc4_protocol.cpp \
	  components/cubean_tc4_protocol/test_host/tc4_tests.cpp \
	  -o /tmp/cubean_tc4_tests && /tmp/cubean_tc4_tests'

test-temperature-decode: ## build and run the temperature-decode host tests (no device needed)
	$(COMPOSE) run --rm idf bash -lc 'g++ -std=c++17 -Wall -Wextra \
	  -Icomponents/cubean_metric_handler/include \
	  -Icomponents/cubean_uart_interface/include \
	  components/cubean_metric_handler/src/cubean_metric_handler.cpp \
	  components/cubean_metric_handler/test_host/metric_tests.cpp \
	  -o /tmp/cubean_metric_tests && /tmp/cubean_metric_tests'

test-mock-roaster: ## build and run the mock roaster/panel scenario host tests (no device needed)
	$(COMPOSE) run --rm idf bash -lc 'g++ -std=c++17 -Wall -Wextra \
	  -Icomponents/cubean_uart_interface/include \
	  -Icomponents/cubean_metric_handler/include \
	  components/cubean_uart_interface/src/cubean_mock_roaster.cpp \
	  components/cubean_uart_interface/src/cubean_frames.cpp \
	  components/cubean_metric_handler/src/cubean_metric_handler.cpp \
	  components/cubean_uart_interface/test_host/mock_roaster_tests.cpp \
	  -o /tmp/cubean_mock_roaster_tests && /tmp/cubean_mock_roaster_tests'

test-curve-toggle: ## build and run the curve-button toggle host tests (no device needed)
	$(COMPOSE) run --rm idf bash -lc 'g++ -std=c++17 -Wall -Wextra \
	  -Icomponents/cubean_curve_button/include \
	  -Icomponents/cubean_metric_handler/include \
	  -Icomponents/cubean_uart_interface/include \
	  components/cubean_curve_button/test_host/curve_toggle_tests.cpp \
	  -o /tmp/cubean_curve_toggle_tests && /tmp/cubean_curve_toggle_tests'

test-led: ## build and run the status-LED slot-policy host tests (no device needed)
	$(COMPOSE) run --rm idf bash -lc 'g++ -std=c++17 -Wall -Wextra \
	  -Icomponents/cubean_status_led/include \
	  -Icomponents/led_control_ws2812/include \
	  components/cubean_status_led/src/cubean_status_led_policy.cpp \
	  components/cubean_status_led/test_host/cubean_status_led_policy_tests.cpp \
	  -o /tmp/cubean_status_led_tests && /tmp/cubean_status_led_tests'

test-usb-lines: ## build and run the USB TC4 line-assembler host tests (no device needed)
	$(COMPOSE) run --rm idf bash -lc 'g++ -std=c++17 -Wall -Wextra \
	  -Icomponents/cubean_tc4_protocol/include \
	  components/cubean_tc4_protocol/src/tc4_line_assembler.cpp \
	  components/cubean_usb_serial_stream/test_host/usb_line_assembler_tests.cpp \
	  -o /tmp/cubean_usb_line_tests && /tmp/cubean_usb_line_tests'

