/*
 * Configuration for the Cubean UART interface.
 *
 * Public header: no ESP-IDF types leak here (the UART port is a plain int), so
 * the component can be configured and its frame classes exercised without the
 * IDF headers.
 */
#pragma once

namespace cubean
{

// How the UART peripheral is wired up.
//   Pins:       hardware build; assign TX/RX GPIOs via the GPIO matrix.
//   SerialPort: QEMU build; the emulated UART is bound to a serial chardev and
//               no pin mapping is performed.
enum class Transport
{
    Pins,
    SerialPort,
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
    Transport transport = Transport::Pins;

    // Transport::Pins (hardware). Example defaults follow the USB-C D+/D- lines
    // described in the README; confirm on the actual board.
    int tx_gpio = 20;
    int rx_gpio = 19;

    // Transport::SerialPort (QEMU). 0..UART_NUM_MAX-1.
    int serial_port = 1;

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
};

} // namespace cubean
