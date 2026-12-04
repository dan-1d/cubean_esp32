/*
 * Data classes for the two directions of the Cubean roaster wire protocol.
 *
 * Pure C++ (no ESP-IDF dependency). See docs/cubean_wire_protocol.md for the
 * authoritative byte layout.
 */
#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "cubean_protocol.hpp"

namespace cubean
{

/*
 * Controller -> Roaster control frame (the firmware's TX protocol).
 *
 * Serialised byte layout:
 *   [0]=0xFE [1]=0xEF [2]=filter [3]=0x00 [4]=heat [5]=fan
 *   [6]=mode/drum [7]=family|state [8]=0xAA [9]=0x55 [10]=checksum
 */
struct ControllerToRoasterFrame
{
    std::uint8_t filter = 5;  // active filter level, 1..5 (clamped)
    std::uint8_t heat = 0;    // heater setting, 0..100 (clamped)
    std::uint8_t fan = 0;     // fan setting, 0..100 (clamped)
    std::uint8_t mode = 0x02; // 0x02 while fan > 0, else the drum value
    RoasterFamily family = RoasterFamily::Low;
    RoasterState state = RoasterState::Active;

    // Serialise to the 11-byte wire frame (clamps fields, fills the markers and
    // computes the checksum).
    std::array<std::uint8_t, FRAME_LEN> serialize() const;

    // Inverse of serialize(); returns std::nullopt on bad header/checksum.
    static std::optional<ControllerToRoasterFrame> deserialize(const std::array<std::uint8_t, FRAME_LEN> &frame);
};

/*
 * Roaster -> Controller status frame (the firmware's RX protocol).
 *
 * Only the big-endian temperature at [2]/[3] is decoded; [4]..[7] are preserved
 * raw as reserved/unconfirmed bytes. The full frame (including checksum) is kept
 * so callers can log it verbatim.
 */
struct RoasterToControllerFrame
{
    std::uint16_t temperature_raw = 0;            // big-endian [2]/[3], clamped 1..4094
    std::array<std::uint8_t, 4> reserved_bytes{}; // raw [4]..[7], unconfirmed
    std::array<std::uint8_t, FRAME_LEN> raw{};    // full frame incl. checksum

    // Validate the FE EF header and the checksum (AA/55 are not required, per
    // the reference firmware).
    static bool valid(const std::array<std::uint8_t, FRAME_LEN> &frame);

    // Parse + validate; returns std::nullopt on bad header/checksum.
    static std::optional<RoasterToControllerFrame> parse(const std::array<std::uint8_t, FRAME_LEN> &frame);
};

} // namespace cubean
