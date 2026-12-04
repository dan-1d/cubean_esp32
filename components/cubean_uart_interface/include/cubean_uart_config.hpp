/*
 * Configuration for the Cubean UART interface.
 *
 * Public header
 */
#pragma once

namespace cubean
{

// How the interface is wired to the roaster / factory control panel.
//   FullControl: D- = roaster HW Control Tx -> ESP RX (GPIO19),
//                D+ = ESP TX -> roaster HW Control Rx (GPIO20).
//                One full-duplex UART; send() transmits control frames.
//   MonitorOnly: D- = roaster HW Control Tx -> ESP RX (GPIO19)
//                D+ = factory panel Tx -> ESP RX (GPIO20)
//                Two RX-only UARTs (the panel keeps talking to the HW Control
//                over its own cable); send() always fails.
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
//               frames so the BLE/HiBean path can be exercised without the
//               roaster UART (see CONFIG_CUBEAN_BLE_DUMMY_SOURCE).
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

    // Transport::Pins (hardware). Example defaults follow the USB-C D+/D- lines
    // described in the README; confirm on the actual board.
    int tx_gpio = 20; // D+ ; unused in Mode::MonitorOnly (D+ is the panel RX input)
    int rx_gpio = 19; // D-

    // Transport::SerialPort (QEMU). 0..UART_NUM_MAX-1.
    int serial_port = 1;

    // Mode::MonitorOnly: second, RX-only UART that taps the factory panel's Tx
    // line (D+). Must differ from serial_port. Ignored in Mode::FullControl.
    // The panel speaks the same protocol as the HW Control link, so baud_rate,
    // data_bits, parity and stop_bits are shared by both RX channels.
    int panel_rx_gpio = 20;         // D+ as an input
    int panel_serial_port = 2;      // 0..UART_NUM_MAX-1, != serial_port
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
};

} // namespace cubean
