/*
 * Configuration for the Cubean UART interface.
 *
 * Public header
 */
#pragma once

#include "cubean_mock_roaster.hpp"

namespace cubean
{

// How the interface is wired to the roaster / factory control panel.
//
// The roaster link uses the ESP32-S3's default UART0 pins, GPIO43 (TX) and
// GPIO44 (RX), instead of the old native-USB D+/D- pins (GPIO19/20). Those two
// pins are freed for the direct USB-Serial/JTAG link to the host computer
// (cubean_usb_serial_stream). GPIO44 is always the roaster's incoming data line
// (UART0 RX); GPIO43 is the roaster TX line in full-control mode and the panel
// Tx tap in monitor-only mode.
//
//   FullControl: UART0, TX = GPIO43 -> roaster HW Control Rx,
//                       RX = GPIO44 <- roaster HW Control Tx.
//                One full-duplex UART; send() transmits control frames.
//   MonitorOnly: roaster RX on UART0/GPIO44, panel RX on UART1/GPIO43.
//                Two RX-only UARTs (the panel keeps talking to the HW Control
//                over its own cable); both TX pins are left unassigned and
//                send() always fails.
enum class Mode
{
    FullControl,
    MonitorOnly,
};

// How the UART peripheral is wired up.
//   Pins:       hardware build; assign TX/RX GPIOs via the GPIO matrix.
//   SerialPort: QEMU build; the emulated UART is bound to a serial chardev and
//               no pin mapping is performed.
//   Mock:       no hardware at all; a FreeRTOS task synthesises roaster status
//               frames so the BLE/HiBean and USB-Serial/Artisan paths can be
//               exercised without the roaster UART (see CONFIG_CUBEAN_ROASTSIM_ENABLE).
enum class Transport
{
    Pins,
    SerialPort,
    Mock,
};

// Maps to uart_parity_t.
enum class Parity
{
    Disabled,
    Even,
    Odd,
};

// Maps to uart_stop_bits_t.
enum class StopBits
{
    One,
    OnePointFive,
    Two,
};

// Maps to uart_word_length_t.
enum class DataBits
{
    Five,
    Six,
    Seven,
    Eight,
};

struct CubeanUartConfig
{
    // Monitor only (default) or full control; see Mode above.
    Mode mode = Mode::MonitorOnly;

    Transport transport = Transport::Pins;

    // Transport::Pins (hardware): ESP32-S3 default UART0 pins (GPIO43/44).
    //   FullControl: tx_gpio = TX (GPIO43) -> roaster Rx,
    //                rx_gpio = RX (GPIO44) <- roaster Tx.
    //   MonitorOnly: rx_gpio = RX (GPIO44) <- roaster Tx (no TX in this mode);
    //                tx_gpio is unused and left unassigned.
    int tx_gpio = 43;
    int rx_gpio = 44;

    // Transport::SerialPort (QEMU) and Transport::Pins UART controller.
    // Hardware defaults to UART0; QEMU overrides this to UART1 (the chardev
    // that `make sim-qemu` binds), so the two never share a value in practice.
    int serial_port = 0;

    // Mode::MonitorOnly: second, RX-only UART that taps the factory panel's Tx
    // line. Must differ from serial_port. Ignored in Mode::FullControl.
    // The panel speaks the same protocol as the HW Control link, so baud_rate,
    // data_bits, parity and stop_bits are shared by both RX channels.
    int panel_rx_gpio = 43;         // UART1 RX in monitor-only (panel Tx tap)
    int panel_serial_port = 1;      // 0..UART_NUM_MAX-1, != serial_port
    int panel_rx_buffer_size = 512; // 0 = reuse rx_buffer_size

    // Communication parameters. Defaults match the 8N1 roaster protocol
    // (9600 8N1), but all three are configurable per the component contract.
    int baud_rate = 9600;
    DataBits data_bits = DataBits::Eight;
    Parity parity = Parity::Disabled;
    StopBits stop_bits = StopBits::One;

    // Driver / RX-task tuning.
    int rx_buffer_size = 1024;  // UART driver RX ring buffer, bytes
    int tx_buffer_size = 0;     // 0 = blocking uart_write_bytes
    int event_queue_size = 16;  // UART event queue depth
    int task_stack_size = 4096; // RX task stack, bytes
    int task_priority = 5;      // RX task priority
    int core_id = -1;           // -1 = unbound (informational)

    // Transport::Mock only: period between synthetic roaster status frames.
    int mock_interval_ms = 200;

    // Transport::Mock only: which temperature profile to synthesise.
    MockScenario mock_scenario = MockScenario::FullRoast;

    // Maximum simulated temperature change, in degrees Celsius per second.
    // At the default 200 ms cadence 5 C/s gives <= 1 C per frame.
    float mock_rate_c_per_s = 5.0f;

    // Also synthesise the factory-panel control frames. The panel frame carries
    // the LOW/HIGH family nibble that tells the decoder which ADC range the
    // status frame's raw code belongs to. Enable it whenever the mock roaster
    // is used (the bridge's use_panel_curve path is authoritative then).
    bool mock_emit_panel = true;

    // Restart the profile after it reaches its target. Disabled by default so
    // the published temperature never jumps; the profile holds at the target.
    bool mock_loop = false;
};

} // namespace cubean
