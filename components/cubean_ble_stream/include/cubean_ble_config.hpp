/*
 * BLE configuration for the HiBean/TC4 stream: Nordic UART Service (NUS)
 * UUIDs and connection parameters.
 *
 * The UUIDs are identical to the reference firmware
 * (SkywalkerRoasterLab/Cubean/src/main.cpp):
 *   SERVICE_UUID / CHARACTERISTIC_UUID_RX / CHARACTERISTIC_UUID_TX.
 */
#pragma once

#include <cstdint>

namespace cubean
{

// Nordic UART Service (NUS).
inline constexpr char NUS_SERVICE_UUID[] = "6e400001-b5a3-f393-e0a9-e50e24dcca9e";
inline constexpr char NUS_RX_CHARACTERISTIC_UUID[] = "6e400002-b5a3-f393-e0a9-e50e24dcca9e";
inline constexpr char NUS_TX_CHARACTERISTIC_UUID[] = "6e400003-b5a3-f393-e0a9-e50e24dcca9e";

struct BleStreamConfig
{
    // Advertised GAP device name.
    char device_name[32] = "CUBEAN_ESP32";

    // Preferred ATT MTU; notifications are chunked to mtu - 3 bytes.
    std::uint16_t preferred_mtu = 158;

    // Advertising interval in 0.625 ms units (0x20 = 20 ms, 0x40 = 40 ms).
    std::uint16_t adv_min_interval = 0x20;
    std::uint16_t adv_max_interval = 0x40;

    // Inbound (NUS RX write) queue: depth and per-message cap.
    std::uint16_t write_queue_depth = 10;
    std::uint16_t write_max_len = 64;
};

} // namespace cubean
