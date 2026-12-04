/*
 * Cubean roaster UART wire protocol constants and enumerations.
 *
 * Pure C++ (no ESP-IDF dependency) so the framing logic can be unit-tested on
 * the host. Byte layout is documented in docs/cubean_wire_protocol.md.
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace cubean
{

// Framing constants (see docs/cubean_wire_protocol.md).
constexpr std::uint8_t H1 = 0xFE;
constexpr std::uint8_t H2 = 0xEF;
constexpr std::uint8_t MARKER_A = 0xAA;
constexpr std::uint8_t MARKER_B = 0x55;

constexpr std::size_t FRAME_LEN = 11;
constexpr std::size_t CHECKSUM_INDEX = 10;
constexpr std::size_t CHECKSUM_SPAN = 10; // checksum covers bytes [0..9]

// Field limits.
constexpr std::uint16_t TEMP_RAW_MIN = 1;
constexpr std::uint16_t TEMP_RAW_MAX = 4094;
constexpr std::uint8_t HEAT_FAN_MAX = 100;
constexpr std::uint8_t FILTER_MIN = 1;
constexpr std::uint8_t FILTER_MAX = 5;

// High nibble of the control frame's [7] byte.
enum class RoasterFamily : std::uint8_t
{
    Low = 0x20,
    High = 0x30,
};

// Low nibble of the control frame's [7] byte.
enum class RoasterState : std::uint8_t
{
    Idle = 0x0,
    Active = 0x5,
    ActiveCoolingAuto = 0x6,
    BeanCoolingLowTemp = 0x8,
    BeanCoolingHighTemp = 0xE,
};

/*
 * 8-bit wrapping sum of the first `len` bytes of `frame` (default [0..9]).
 * Matches calc_checksum_0_to_9() in the reference firmware.
 */
std::uint8_t checksum(const std::uint8_t *frame, std::size_t len = CHECKSUM_SPAN);

} // namespace cubean
