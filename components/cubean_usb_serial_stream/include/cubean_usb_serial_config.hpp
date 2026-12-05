/*
 * Configuration for the direct USB-Serial/JTAG TC4 link.
 *
 * This is the ESP32-S3's native USB-Serial/JTAG peripheral (the USB D+/D- pins,
 * GPIO19/20), which enumerates on the host computer as a CDC-ACM serial port
 * (e.g. /dev/ttyACM0 or a COM port). It is NOT a UART controller: the host
 * plugs a USB cable straight into the ESP32 and Artisan Scope opens the port in
 * TC4 mode.
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace cubean
{

struct UsbSerialConfig
{
    // USB-Serial/JTAG driver ring buffers, bytes.
    std::size_t rx_buffer_size = 1024;
    std::size_t tx_buffer_size = 1024;

    // RX task that turns the byte pipe into on_command() callbacks.
    std::uint32_t task_stack_size = 4096;
    std::uint32_t task_priority = 5;
    int core_id = -1; // -1 = unbound (informational)
};

} // namespace cubean
