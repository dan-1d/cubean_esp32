# Specification: `cubean_uart_interface` (C++ component)

Status: **draft for refinement.** This document specifies the ESP-IDF C++
component `components/cubean_uart_interface/` that owns the UART link between the
ESP32-S3 System Controller and the Cubean roaster HW Control. It complements, and
does not replace, the authoritative byte layout in `docs/cubean_wire_protocol.md`.

## 1. Purpose

`cubean_uart_interface` is the single owner of the UART peripheral that talks to
the roaster HW Control. It:

- configures **either** hardware GPIO pins **or** an abstract serial port (QEMU),
- exposes the wire format as strongly-typed **data classes** (RX status frame,
  TX control frame),
- runs a **FreeRTOS task** that reads incoming bytes, deframes them and delivers
  validated frame objects to application code,
- accepts TX frame objects and serialises them onto the wire.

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

## 4. Component layout

```text
components/cubean_uart_interface/
├── CMakeLists.txt
├── Kconfig                     # menuconfig defaults (demo + hardware params)
├── include/                    # public API (no ESP-IDF types leak here)
│   ├── cubean_protocol.hpp     # constants, enums, checksum
│   ├── cubean_frames.hpp       # RX/TX data classes
│   ├── cubean_frame_parser.hpp # incremental deframer
│   ├── cubean_uart_config.hpp  # transport + communication parameters
│   └── cubean_uart_interface.hpp # base interface, listener, factory
└── src/
    ├── cubean_frames.cpp
    ├── cubean_frame_parser.cpp
    ├── uart_transport.hpp      # private: shared RX-task base + concretes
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

enum class Transport { Pins, SerialPort };          // pins (HW) or serial (QEMU)
enum class Parity    { Disabled, Even, Odd };       // -> uart_parity_t
enum class StopBits  { One, OnePointFive, Two };    // -> uart_stop_bits_t
enum class DataBits  { Five, Six, Seven, Eight };   // -> uart_word_length_t

struct CubeanUartConfig {
    Transport transport = Transport::Pins;

    // Transport::Pins  (hardware; GPIO matrix via uart_set_pin)
    int tx_gpio = 20;   // example: USB-C D+ (confirm on hardware)
    int rx_gpio = 19;   // example: USB-C D- behind the 10K/20K divider

    // Transport::SerialPort  (QEMU: `-serial unix:...` maps to the port)
    int serial_port = 1;   // 0..UART_NUM_MAX-1

    // Communication parameters (defaults match the 8N1 roaster protocol)
    int      baud_rate = 9600;
    DataBits data_bits = DataBits::Eight;
    Parity   parity    = Parity::Disabled;
    StopBits stop_bits = StopBits::One;

    // Driver / task tuning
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
ESP-IDF-friendly while making "pins **or** serial port" explicit.

## 7. Interface classes (`cubean_uart_interface.hpp`)

### 7.1 Frame listener

```cpp
class IFrameListener {
public:
    virtual ~IFrameListener() = default;
    // Called from the UART RX task context for every validated RX frame.
    virtual void on_roaster_frame(const RoasterToControllerFrame& frame) = 0;
};
```

### 7.2 Base interface

```cpp
class CubeanUartInterface {
public:
    virtual ~CubeanUartInterface() = default;

    virtual bool start(const CubeanUartConfig& config) = 0;   // configure + task
    virtual void stop() = 0;                                  // join task + delete driver
    virtual bool send(const ControllerToRoasterFrame& frame) = 0;

    void set_listener(IFrameListener* listener);              // may be nullptr

    // Factory: Transport::Pins -> HardwareUartInterface,
    //          Transport::SerialPort -> QemuUartInterface.
    static std::unique_ptr<CubeanUartInterface> create(const CubeanUartConfig& config);

protected:
    IFrameListener* listener_ = nullptr;
};
```

### 7.3 Concrete implementations (private to the component)

- **`HardwareUartInterface`** — `Transport::Pins`: `uart_param_config` +
  `uart_set_pin(port, tx_gpio, rx_gpio, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE)`
  + `uart_driver_install` + RX task.
- **`QemuUartInterface`** — `Transport::SerialPort`: `uart_param_config` +
  `uart_driver_install` **without** `uart_set_pin` (QEMU wires a serial chardev
  to the emulated UART; the GPIO matrix is not emulated). The RX task is shared
  with the hardware variant.

Both derive from a shared `UartTransportBase` that implements the RX task, the
deframer, `send()` and lifecycle; the only difference is the pin-wiring hook.

### 7.4 Threading contract

- `send()` is safe from any task; it serialises then writes via the driver.
- `on_roaster_frame()` runs in the **RX task**; the listener must not block.
- `start()`/`stop()` are called from one owner (e.g. `app_main`).

## 8. RX FreeRTOS task

Follows the ESP-IDF event-queue pattern from the referenced docs:

1. `uart_driver_install(port, rx_buf, tx_buf, queue_size, &event_queue, 0)`.
2. `xTaskCreate(rx_task, "cubean_uart", stack, this, prio, &task)`.
3. Loop: `xQueueReceive(event_queue, &ev, pdMS_TO_TICKS(...))`; on `UART_DATA`
   `uart_read_bytes(...)`, feed `FrameParser`, and for each valid frame call
   `listener->on_roaster_frame(...)`.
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
  `CONFIG_CUBEAN_UART_ENABLE_DEMO` option (default `n`) plus transport/parameter
  defaults. When enabled, `app_main()` calls the C-callable
  `cubean_uart_demo_start()` so the components link and can be run under
  `make sim-qemu`.
- The demo lives in `main/cubean_uart_demo.cpp` because it composes the
  interface with `cubean_metric_handler` (which itself `REQUIRES`
  `cubean_uart_interface`, so hosting the demo inside the interface component
  would create a dependency cycle). The listener logs the decoded bean
  temperature (`bean_temp=%.1f C`) next to the raw 11-byte frame
  (`frame=FE EF .. ..`).
- `sdkconfig.qemu.defaults` enables the demo on the serial-port transport so the
  QEMU + simulator flow exercises the component. Hardware builds keep the demo
  off by default.

## 10. Validation

- `make fmt` — clang-format (ESP-IDF style).
- `make build` — hardware tree compiles/links.
- `make qemu-configure && make compile` — QEMU tree compiles.
- `make sim-qemu` — RX path against `utilities/cubean_simulator.py`
  (temperature sweep `8,10,...`) and TX path logged by the simulator.
- Host-side assertions (frames/parser) can validate `checksum`,
  `serialize`/`deserialize` round-trips and `FrameParser` resync against the
  example frames in `docs/cubean_wire_protocol.md`.

## 11. Open questions

- Confirm the actual GPIOs used on the USB-C D+/D- lines (Kconfig defaults are
  placeholders: TX 20 / RX 19).
- Do we need an optional raw-byte / diagnostic hook in addition to decoded
  frames? Not required for the current scope.

