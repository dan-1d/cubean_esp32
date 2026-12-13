# Specification: `cubean_uart_interface` (C++ component)

Status: **draft for refinement.** This document specifies the ESP-IDF C++
component `components/cubean_uart_interface/` that owns the UART link between the
ESP32-S3 System Controller and the Cubean roaster HW Control. It complements, and
does not replace, the authoritative byte layout in `docs/cubean_wire_protocol.md`.

## 1. Purpose

`cubean_uart_interface` is the single owner of the UART peripherals that talk to
the roaster HW Control and, in monitor-only mode, to the factory control panel.
It:

- operates in one of two modes (`Mode::FullControl` or `Mode::MonitorOnly`),
- configures **either** hardware GPIO pins **or** an abstract serial port (QEMU),
- exposes the wire format as strongly-typed **data classes** (RX status frame,
  TX control frame),
- runs **one FreeRTOS task per receive line** that reads incoming bytes,
  deframes them and delivers validated frame objects to application code,
- accepts TX frame objects and serialises them onto the wire (full control only).

The component is a **pure frame transport**: it does not own timing. The caller
decides when to send control frames and what to do with received status frames.

Out of scope: temperature curve decoding (`LOW`/`HIGH` family), BLE bridging,
MQTT, roast scheduling. Those consume the frame objects this component produces.

## 2. References

- Wire protocol (authoritative): `docs/cubean_wire_protocol.md`.
- Reference firmware: `SkywalkerRoasterLab/Cubean/src/main.cpp`.
- Simulator (test oracle): `utilities/cubean_simulator.py`.
- UART driver API: ESP-IDF UART docs —
  <https://docs.espressif.com/projects/esp-idf/en/v4.4/esp32s3/api-reference/peripherals/uart.html>.

### IDF version note

The project builds with **ESP-IDF v6.1.1** (`README.md`), where the UART driver
lives in the `esp_driver_uart` component and is included via
`#include "driver/uart.h"`. The v4.4 API referenced above is source-compatible
for every field this component uses (`baud_rate`, `data_bits`, `parity`,
`stop_bits`, `flow_ctrl`, `rx_flow_ctrl_thresh`, `source_clk`); v6.x adds fields
(`flags`, `allow_pd`, `rx_glitch_filt_thresh`) that are left at their defaults.

## 3. Wire protocol summary (used by this component)

- Frame length 11, header `FE EF`, markers `AA 55` at `[8]/[9]`,
  checksum `sum(frame[0..9]) & 0xFF` at `[10]`.
- **Controller -> Roaster (TX)** `[2]=filter`, `[3]=0x00`, `[4]=heat`,
  `[5]=fan`, `[6]=mode/drum`, `[7]=family|state`.
- **Roaster -> Controller (RX)**: only `[2]/[3]` (big-endian raw 12-bit ADC code,
  temperature) are decoded; `[4]`-`[7]` are reserved/unconfirmed and preserved
  raw. `AA/55` markers are covered by the checksum but not individually validated.

### 3.1 Operating modes

`CubeanUartConfig::mode` selects the wiring described in `README.md`:

The roaster link uses the ESP32-S3 default UART0 pins (GPIO43/44); the native
USB-Serial/JTAG pins (GPIO19/20) are reserved for the direct host link. GPIO44
is always the roaster's incoming data line (UART0 RX). GPIO43 is either the
factory panel's `Tx` tap (UART1 RX in monitor-only mode) or the CuLink `TX` line
to the roaster's `Rx` (UART0 TX in full-control mode).

| Mode | Roaster line | Panel line | UARTs |
|---|---|---|---|
| `FullControl` | roaster `Tx` -> ESP **RX** (UART0 GPIO44), ESP **TX** (UART0 GPIO43) -> roaster `Rx` | — | one, full duplex |
| `MonitorOnly` | roaster `Tx` -> ESP **RX** (UART0 GPIO44) | factory panel `Tx` / roaster `Rx` node -> ESP **RX** (UART1 GPIO43) | two, RX only |

The CuLink carrier's single 4-pin harness is `1=GND, 2=Roaster Rx/Panel Tx,
3=Roaster Tx, 4=+5V`. GPIO44 is permanently the roaster Tx input (J1.3);
GPIO43 is the shared Roaster Rx/Panel Tx node (J1.2). Set JP1 closed for
monitor mode and open for full control, and disconnect the panel in full
control. This is the same mapping on every board; the carrier needs no
separate preset.

Monitor-only mode is a **tap**: the factory panel keeps driving the HW Control
over the original cable and the ESP32 merely listens.

- Two UART peripherals are required because a GPIO can be the RX pin of only one
  controller. `panel_serial_port` must differ from `serial_port`; `start()`
  rejects a configuration where they match.
- The roaster channel is bound with
  `uart_set_pin(port, UART_PIN_NO_CHANGE, rx_gpio, ...)` in monitor-only mode
  (RX = GPIO44), so the ESP32 never drives either line (both TX pins are
  unassigned).
- `send()` always returns `false` (and logs one warning) in monitor-only mode;
  `can_transmit()` reports `false`.
- Panel frames use the **control-frame layout**, so the existing deframer and
  `ControllerToRoasterFrame::deserialize()` decode them; they are delivered
  through `IFrameListener::on_control_frame()`.
- Both RX channels share `baud_rate`, `data_bits`, `parity` and `stop_bits`: the
  panel speaks the same 9600 8N1 protocol as the HW Control link.
- `UartTransportBase::start()` is all-or-nothing: if the panel channel cannot be
  installed the roaster channel is torn down again and `start()` returns `false`.

## 4. Component layout

```text
components/cubean_uart_interface/
├── CMakeLists.txt
├── Kconfig                     # menuconfig defaults (simulator + hardware params)
├── include/                    # public API (no ESP-IDF types leak here)
│   ├── cubean_protocol.hpp     # constants, enums, checksum
│   ├── cubean_frames.hpp       # RX/TX data classes
│   ├── cubean_frame_parser.hpp # incremental deframer
│   ├── cubean_uart_config.hpp  # transport + communication parameters
│   └── cubean_uart_interface.hpp # base interface, listener, factory
└── src/
    ├── cubean_frames.cpp
    ├── cubean_frame_parser.cpp
    ├── uart_transport.hpp      # private: UartRxChannel + shared transport base
    ├── uart_transport.cpp
    └── cubean_uart_interface.cpp # factory
```

All frame/parser logic is pure C++ (no IDF dependency) so it is unit-testable on
the host. Only `uart_transport.*` includes ESP-IDF headers.

The `CONFIG_CUBEAN_UART_ENABLE_DEMO` bring-up wiring lives in
`main/cubean_uart_demo.cpp` (see §9): it composes this component with
`cubean_metric_handler`, which depends on this component and therefore cannot be
used from inside it.

## 5. Data classes

### 5.1 Enumerations and constants (`cubean_protocol.hpp`)

```cpp
namespace cubean {

constexpr std::uint8_t H1 = 0xFE;
constexpr std::uint8_t H2 = 0xEF;
constexpr std::uint8_t MARKER_A = 0xAA;
constexpr std::uint8_t MARKER_B = 0x55;
constexpr std::size_t  FRAME_LEN = 11;
constexpr std::size_t  CHECKSUM_INDEX = 10;
constexpr std::size_t  CHECKSUM_SPAN = 10;   // bytes [0..9]
constexpr std::uint16_t TEMP_RAW_MIN = 1;
constexpr std::uint16_t TEMP_RAW_MAX = 4094;
constexpr std::uint8_t  HEAT_FAN_MAX = 100;
constexpr std::uint8_t  FILTER_MIN = 1;
constexpr std::uint8_t  FILTER_MAX = 5;

enum class RoasterFamily : std::uint8_t { Low = 0x20, High = 0x30 };

enum class RoasterState : std::uint8_t {
    Idle = 0x0,
    Active = 0x5,
    ActiveCoolingAuto = 0x6,
    BeanCoolingLowTemp = 0x8,
    BeanCoolingHighTemp = 0xE,
};

// 8-bit wrapping sum of the first `len` bytes (default: [0..9]).
std::uint8_t checksum(const std::uint8_t* frame, std::size_t len = CHECKSUM_SPAN);

} // namespace cubean
```

### 5.2 TX frame — `ControllerToRoasterFrame`

```cpp
struct ControllerToRoasterFrame {
    std::uint8_t  filter = 5;                 // 1..5 (clamped)
    std::uint8_t  heat = 0;                   // 0..100 (clamped)
    std::uint8_t  fan = 0;                    // 0..100 (clamped)
    std::uint8_t  mode = 0x02;                // 0x02 while fan > 0, else drum
    RoasterFamily family = RoasterFamily::Low;
    RoasterState  state = RoasterState::Active;

    // Serialise to the 11-byte wire frame (clamps fields, fills [3]=0x00,
    // [8]=0xAA, [9]=0x55 and the checksum at [10]).
    std::array<std::uint8_t, FRAME_LEN> serialize() const;

    // Inverse, for tests/simulators. Rejects bad header/checksum.
    static std::optional<ControllerToRoasterFrame>
    deserialize(const std::array<std::uint8_t, FRAME_LEN>& frame);
};
```

### 5.3 RX frame — `RoasterToControllerFrame`

```cpp
struct RoasterToControllerFrame {
    std::uint16_t temperature_raw = 0;             // big-endian [2]/[3], 1..4094
    std::array<std::uint8_t, 4> reserved_bytes{};  // raw [4]..[7], unconfirmed
    std::array<std::uint8_t, FRAME_LEN> raw{};     // full frame incl. checksum

    // Header (FE EF) + checksum validation.
    static bool valid(const std::array<std::uint8_t, FRAME_LEN>& frame);

    // Parse + validate; std::nullopt on bad header/checksum.
    static std::optional<RoasterToControllerFrame>
    parse(const std::array<std::uint8_t, FRAME_LEN>& frame);
};
```

> Curve decoding (raw -> degrees C) is intentionally **not** in this class; it
> depends on family/panel state owned by the roast-control layer. The raw code is
> exposed so that layer can apply its curve.

### 5.4 Incremental deframer — `FrameParser` (`cubean_frame_parser.hpp`)

Ports `feef_poll_frame()` / the simulator's `FrameParser`:

```cpp
class FrameParser {
public:
    void reset();
    // Feed arbitrary chunks; appends every complete, checksum-valid frame.
    void feed(const std::uint8_t* data, std::size_t len,
              std::vector<std::array<std::uint8_t, FRAME_LEN>>& out);
    void feed(const std::vector<std::uint8_t>& data,
              std::vector<std::array<std::uint8_t, FRAME_LEN>>& out);
};
```

Resynchronises on the next `FE EF`; drops bad checksums with a 1-byte overlap so
noise cannot misalign the stream.


## 6. Configuration (`cubean_uart_config.hpp`)

No ESP-IDF types leak into public headers; the UART port is a plain `int`.

```cpp
namespace cubean {

enum class Mode        { FullControl, MonitorOnly }; // see §3.1
enum class Transport   { Pins, SerialPort };         // pins (HW) or serial (QEMU)
enum class Parity      { Disabled, Even, Odd };      // -> uart_parity_t
enum class StopBits    { One, OnePointFive, Two };   // -> uart_stop_bits_t
enum class DataBits    { Five, Six, Seven, Eight };  // -> uart_word_length_t

struct CubeanUartConfig {
    Mode      mode      = Mode::MonitorOnly;
    Transport transport = Transport::Pins;

    // Transport::Pins  (hardware; GPIO matrix via uart_set_pin)
    int tx_gpio = 43;   // ESP32-S3 UART0 TX (GPIO43) -> roaster Rx; full control only
    int rx_gpio = 44;   // ESP32-S3 UART0 RX (GPIO44) <- roaster Tx, both modes

    // Transport::SerialPort  (QEMU: `-serial unix:...` maps to the port)
    int serial_port = 0;   // 0..UART_NUM_MAX-1; hardware UART0

    // Mode::MonitorOnly: second, RX-only UART tapping the factory panel's Tx
    // line. Must differ from serial_port; ignored in Mode::FullControl.
    int panel_rx_gpio       = 43;   // UART1 RX (GPIO43, panel Tx tap in monitor-only)
    int panel_serial_port   = 1;    // 0..UART_NUM_MAX-1, != serial_port
    int panel_rx_buffer_size = 512; // 0 = reuse rx_buffer_size

    // Communication parameters (defaults match the 8N1 roaster protocol).
    // Shared by the roaster and panel RX channels.
    int      baud_rate = 9600;
    DataBits data_bits = DataBits::Eight;
    Parity   parity    = Parity::Disabled;
    StopBits stop_bits = StopBits::One;

    // Driver / task tuning (applied to every channel)
    int rx_buffer_size   = 1024;
    int tx_buffer_size   = 0;      // 0 = blocking uart_write_bytes
    int event_queue_size = 16;
    int task_stack_size  = 4096;
    int task_priority    = 5;      // FreeRTOS priority
    int core_id          = -1;     // -1 = unbound (informational)
};
} // namespace cubean
```

A single tagged struct (rather than `std::variant`) keeps the config copyable and
ESP-IDF-friendly while making "pins **or** serial port" explicit; the monitor-only
panel endpoint is a second tagged set of fields rather than a nested variant.

## 7. Interface classes (`cubean_uart_interface.hpp`)

### 7.1 Frame listener

```cpp
class IFrameListener {
public:
    virtual ~IFrameListener() = default;
    // Called from the roaster channel's RX task for every validated status frame.
    virtual void on_roaster_frame(const RoasterToControllerFrame& frame) = 0;
    // Called from the panel channel's RX task (Mode::MonitorOnly only) for every
    // validated control frame observed on the factory panel line. Default no-op.
    virtual void on_control_frame(const ControllerToRoasterFrame& frame) {}
};
```

### 7.2 Base interface

```cpp
class CubeanUartInterface {
public:
    virtual ~CubeanUartInterface() = default;

    virtual bool start(const CubeanUartConfig& config) = 0;   // configure + tasks
    virtual void stop() = 0;                                  // join tasks + delete drivers
    virtual bool send(const ControllerToRoasterFrame& frame) = 0;  // false in MonitorOnly
    virtual bool can_transmit() const = 0;      // true only in FullControl
    virtual bool monitoring_panel() const = 0;  // panel channel running?

    void set_listener(IFrameListener* listener);              // may be nullptr

    // Factory: Transport::Pins -> HardwareUartInterface,
    //          Transport::SerialPort -> QemuUartInterface.
    static std::unique_ptr<CubeanUartInterface> create(const CubeanUartConfig& config);

protected:
    IFrameListener* listener_ = nullptr;
};
```

### 7.3 Concrete implementations (private to the component)

- **`UartRxChannel`** — one RX-only UART: `uart_param_config` +
  (owner-supplied) pin binding + `uart_driver_install` + `FrameParser` + RX task.
  Its pin hook is a `std::function<bool(int port)>`, its frame sink a
  `std::function<void(const std::array<std::uint8_t, FRAME_LEN>&)>`.
- **`HardwareUartInterface`** — `Transport::Pins`: maps
  `uart_set_pin(port, tx_gpio, rx_gpio, …)` for the roaster channel (TX forced to
  `UART_PIN_NO_CHANGE` in monitor-only mode) and
  `uart_set_pin(port, UART_PIN_NO_CHANGE, panel_rx_gpio, …)` for the panel channel.
- **`QemuUartInterface`** — `Transport::SerialPort`: **no** `uart_set_pin` for
  either channel (QEMU wires serial chardevs to the emulated UARTs; the GPIO
  matrix is not emulated).

Both derive from a shared `UartTransportBase` that owns the roaster channel and,
in monitor-only mode, the panel channel, and implements `send()`, `stop()`,
`can_transmit()` and `monitoring_panel()`.

### 7.4 Threading contract

- `send()` is safe from any task; it serialises then writes via the driver, and
  is a no-op returning `false` in monitor-only mode.
- `on_roaster_frame()` / `on_control_frame()` run in their **own RX task**; in
  monitor-only mode this means two tasks, so the listener must be re-entrant and
  must not block.
- `start()`/`stop()` are called from one owner (e.g. `app_main`); `start()` is
  all-or-nothing and `stop()` is idempotent.

## 8. RX FreeRTOS tasks

Each `UartRxChannel` follows the ESP-IDF event-queue pattern from the referenced
docs; full-control mode runs one channel, monitor-only mode runs two:

1. `uart_driver_install(port, rx_buf, tx_buf, queue_size, &event_queue, 0)`
   (`tx_buf` is `tx_buffer_size` for the roaster channel, `0` for the panel).
2. `xTaskCreate(rx_task, name, stack, this, prio, &task)` with the task names
   `cubean_uart_rx` and `cubean_uart_pnl` (<= 15 characters).
3. Loop: `xQueueReceive(event_queue, &ev, pdMS_TO_TICKS(...))`; on `UART_DATA`
   `uart_read_bytes(...)`, feed `FrameParser`, and for each valid frame call the
   channel's sink — the transport then dispatches
   `listener->on_roaster_frame(...)` or `listener->on_control_frame(...)`.
4. On `UART_FIFO_OVF` / `UART_BUFFER_FULL`: `uart_flush_input`, `parser.reset()`.
5. On `UART_PARITY_ERR` / `UART_FRAME_ERR`: reset parser, continue.
6. `stop()`: signal the task, wait for it to exit, `uart_driver_delete(port)`.
   Guards against double-start/double-stop.

The receive wait uses a finite timeout rather than `portMAX_DELAY` so `stop()`
can terminate the task cleanly without deleting a queue a task is blocked on.


## 9. Build integration

`components/cubean_uart_interface/CMakeLists.txt`:

```cmake
idf_component_register(
    SRCS "src/cubean_frames.cpp" "src/cubean_frame_parser.cpp"
         "src/uart_transport.cpp" "src/cubean_uart_interface.cpp"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_driver_uart freertos log)
```

- `main/CMakeLists.txt` registers `main.cpp` and `cubean_uart_demo.cpp` and adds
  `cubean_uart_interface` plus `cubean_metric_handler` to `PRIV_REQUIRES`.
- `components/cubean_uart_interface/Kconfig` provides a
  `CONFIG_CUBEAN_UART_ENABLE_DEMO` option (default `n`), a
  `CONFIG_CUBEAN_UART_MODE` choice (`MONITOR` default, `FULL_CONTROL`), the
  transport/parameter defaults, and — in monitor-only mode —
  `CONFIG_CUBEAN_UART_PANEL_RX_GPIO` (default 43) and
  `CONFIG_CUBEAN_UART_PANEL_PORT` (default 1). When enabled, `app_main()` calls
  the C-callable `cubean_uart_demo_start()` so the components link and can be run
  under `make sim-qemu`.
- The demo lives in `main/cubean_uart_demo.cpp` because it composes the
  interface with `cubean_metric_handler` (which itself `REQUIRES`
  `cubean_uart_interface`, so hosting the demo inside the interface component
  would create a dependency cycle). The listener logs the decoded bean
  temperature (`bean_temp=%.1f C`) next to the raw 11-byte frame
  (`frame=FE EF .. ..`), plus, in monitor-only mode, the factory panel's control
  frames (`RX panel>hw filter=… heat=… fan=… mode=0x… family=0x… state=0x…`).
- `sdkconfig.qemu.defaults` enables the demo on the serial-port transport so the
  QEMU + simulator flow exercises the component. Hardware builds keep the demo
  off by default.

## 10. Validation

- `make fmt` — clang-format (ESP-IDF style).
- `make build-roastersim` — hardware tree compiles/links.
- `make configure-qemu && cmake --build build-qemu` — QEMU tree compiles.
- `make sim-qemu` — RX path against `utilities/cubean_simulator.py`
  (temperature sweep `8,10,...`) and TX path logged by the simulator.
- Host-side assertions (frames/parser) can validate `checksum`,
  `serialize`/`deserialize` round-trips and `FrameParser` resync against the
  example frames in `docs/cubean_wire_protocol.md`.

## 11. Open questions

- Confirm the final board wiring for UART0 (GPIO44 RX; GPIO43 TX in full control)
  and the panel tap (UART1 RX GPIO43); the native USB-Serial/JTAG pins GPIO19/20
  are reserved for the direct host (Artisan) link.
- Confirm that the factory panel's UART is 9600 8N1 like the HW Control link;
  the panel channel currently reuses the roaster communication parameters.
- QEMU does not emulate the GPIO matrix, so monitor mode's two-line wiring can
  only be smoke-tested on hardware. The QEMU build uses the serial-port transport
  and defaults to monitor-only too (`sdkconfig.qemu.defaults` sets
  `CONFIG_CUBEAN_UART_MODE_MONITOR=y`); both RX channels come up on UART1/UART2,
  though only the roaster UART is wired to a chardev, so panel traffic is only
  observed with the factory panel connected on real hardware.
- Do we need an optional raw-byte / diagnostic hook in addition to decoded
  frames? Not required for the current scope.

