# Cubean ESP32 roaster controller - build environment entry points.
#
# The firmware itself is built by ESP-IDF's CMake build system (CMakeLists.txt,
# main/CMakeLists.txt, sdkconfig.defaults). This Makefile is only a thin Docker
# wrapper around it: every target runs `idf.py` (or plain `cmake`) inside the
# container described by compose.yaml, so the host needs nothing but docker.
#
# Override variables on the command line, e.g.
#   make build IDF_VERSION=v6.1.1 TARGET=esp32s3 PORT=/dev/ttyACM0

IDF_VERSION ?= v6.1.1
PORT        ?= /dev/ttyACM0
TARGET      ?= esp32s3
IMAGE       ?= cubean-esp32-idf:$(IDF_VERSION)
COMPOSE     ?= docker compose
ARGS        ?=

# QEMU emulation (see README "Running in QEMU"). QEMU needs its own sdkconfig
# because the USB-Serial-JTAG secondary console used on hardware is not
# emulated; keep the QEMU build tree separate from the hardware one.
QEMU_BUILD      ?= build-qemu
QEMU_SDKCONFIG  ?= sdkconfig.qemu
QEMU_SDKCONFIG_DEFAULTS ?= sdkconfig.defaults;sdkconfig.qemu.defaults

.PHONY: help image shell idf set-target configure compile build menuconfig \
        flash monitor flash-monitor erase size clean fullclean fmt lint check-port \
        qemu-configure qemu qemu-console qemu-menuconfig sim-qemu sim-qemu-run

help: ## show this help
	@grep -hE '^[a-zA-Z_-]+:.*?## ' $(MAKEFILE_LIST) \
	  | awk 'BEGIN {FS = ":.*?## "}; {printf "  %-14s %s\n", $$1, $$2}'

image: ## build the docker image (stage "dev" on top of espressif/idf)
	docker build \
	  --target dev \
	  --build-arg IDF_VERSION=$(IDF_VERSION) \
	  --build-arg USER_UID=$(shell id -u) \
	  --build-arg USER_GID=$(shell id -g) \
	  -t $(IMAGE) .

shell: ## open a bash shell inside the build environment
	$(COMPOSE) run --rm idf

idf: ## run an arbitrary idf.py command: make idf ARGS="--version"
	$(COMPOSE) run --rm idf idf.py $(ARGS)

set-target: ## select the chip target and regenerate sdkconfig (default esp32s3)
	$(COMPOSE) run --rm idf idf.py set-target $(TARGET)

configure: ## configure the CMake build tree only (cmake -B build -G Ninja)
	$(COMPOSE) run --rm idf cmake -B build -G Ninja -DIDF_TARGET=$(TARGET)

compile: ## compile the already-configured CMake build tree (cmake --build build)
	$(COMPOSE) run --rm idf cmake --build build

build: ## configure and build the firmware (idf.py build, i.e. CMake + Ninja)
	$(COMPOSE) run --rm idf idf.py build

qemu-configure: ## configure the separate QEMU build tree and sdkconfig
	$(COMPOSE) run --rm idf cmake -B $(QEMU_BUILD) -G Ninja \
	  -DIDF_TARGET=$(TARGET) \
	  -DSDKCONFIG=$(QEMU_SDKCONFIG) \
	  -DSDKCONFIG_DEFAULTS="$(QEMU_SDKCONFIG_DEFAULTS)"

qemu: qemu-configure ## build and run the firmware in QEMU with the IDF monitor
	$(COMPOSE) run --rm idf idf.py -B $(QEMU_BUILD) qemu monitor

# The simulator and QEMU run together in one container. QEMU is started in the
# background with its stdin redirected from /dev/null so it cannot put the
# container's TTY into raw mode -- that raw mode is what otherwise swallows
# Ctrl-C into the emulated guest and leaves the terminal stuck (you would have
# to quit with QEMU's Ctrl-A x). With the TTY left cooked, Ctrl-C raises
# SIGINT, the trap tears down QEMU + simulator, and the shell returns to the
# host. `--ticks 300` still stops the frame stream after ~60 s; the firmware
# and QEMU keep running until you press Ctrl-C.
sim-qemu: qemu-configure ## run QEMU + the roaster simulator together (UART1; Ctrl-C to quit)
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

# Same as sim-qemu but without the qemu-configure prerequisite: it reuses an
# existing $(QEMU_BUILD) tree and lets idf.py's own (no-op) build step decide
# whether anything has to be rebuilt. Run `make sim-qemu` (or `make qemu`) once
# first to generate $(QEMU_BUILD)/qemu_flash.bin.
sim-qemu-run: ## run QEMU + simulator on the existing build (skips configure; Ctrl-C to quit)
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

qemu-console: qemu-configure ## build and run QEMU's own stdio console (exit: Ctrl-A q)
	$(COMPOSE) run --rm idf idf.py -B $(QEMU_BUILD) qemu

qemu-menuconfig: qemu-configure ## configure the QEMU build (sdkconfig.qemu)
	$(COMPOSE) run --rm idf idf.py -B $(QEMU_BUILD) menuconfig

menuconfig: ## open the interactive project configuration
	$(COMPOSE) run --rm idf idf.py menuconfig

check-port: ## internal: verify the serial/JTAG device exists
	@test -e "$(PORT)" || { \
	  echo "error: $(PORT) not found."; \
	  echo "       plug in the ESP32-S3 (USB-serial/JTAG) and check 'ls /dev/ttyACM*', or pass PORT=/dev/ttyUSB0"; \
	  exit 1; }

flash: check-port ## flash over the USB-serial/JTAG port
	$(COMPOSE) --profile flash run --rm flash idf.py -p $(PORT) flash

monitor: check-port ## attach the serial monitor (exit with Ctrl+])
	$(COMPOSE) --profile flash run --rm flash idf.py -p $(PORT) monitor

flash-monitor: check-port ## flash, then attach the serial monitor
	$(COMPOSE) --profile flash run --rm flash idf.py -p $(PORT) flash monitor

erase: check-port ## erase the whole flash
	$(COMPOSE) --profile flash run --rm flash idf.py -p $(PORT) erase-flash

size: ## print the firmware size report for the last build
	$(COMPOSE) run --rm idf idf.py size

clean: ## remove build output
	$(COMPOSE) run --rm idf idf.py clean

fullclean: ## remove build output and sdkconfig
	$(COMPOSE) run --rm idf idf.py fullclean

fmt: ## clang-format all C/C++ sources under main/ and components/
	$(COMPOSE) run --rm idf bash -lc '\
	  files=$$(find main components -type f \
	    \( -name "*.c" -o -name "*.h" -o -name "*.cpp" -o -name "*.hpp" \) 2>/dev/null); \
	  if [ -n "$$files" ]; then echo "$$files" | xargs -r clang-format -i && echo "formatted"; \
	  else echo "no sources found"; fi'

lint: ## run clang-tidy over the project (requires a build)
	$(COMPOSE) run --rm idf bash -lc '\
	  [ -f build/compile_commands.json ] || idf.py build >/dev/null && \
	  idf.py clang-check'
