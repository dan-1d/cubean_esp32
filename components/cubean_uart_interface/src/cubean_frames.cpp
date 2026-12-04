/*
 * Frame serialisation / parsing for the Cubean roaster wire protocol.
 *
 * Pure C++ (no ESP-IDF dependency). See docs/cubean_wire_protocol.md.
 */
#include "cubean_frames.hpp"

namespace cubean
{
namespace
{

template <typename T> T clamp(T value, T low, T high)
{
    return value < low ? low : (value > high ? high : value);
}

} // namespace

std::uint8_t checksum(const std::uint8_t *frame, std::size_t len)
{
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < len; ++i)
    {
        sum += frame[i];
    }
    return static_cast<std::uint8_t>(sum & 0xFF);
}

std::array<std::uint8_t, FRAME_LEN> ControllerToRoasterFrame::serialize() const
{
    std::array<std::uint8_t, FRAME_LEN> frame{};
    frame[0] = H1;
    frame[1] = H2;
    frame[2] = clamp<std::uint8_t>(filter, FILTER_MIN, FILTER_MAX);
    frame[3] = 0x00; // reserved
    frame[4] = clamp<std::uint8_t>(heat, 0, HEAT_FAN_MAX);
    frame[5] = clamp<std::uint8_t>(fan, 0, HEAT_FAN_MAX);
    frame[6] = mode;
    frame[7] = static_cast<std::uint8_t>(static_cast<std::uint8_t>(family) | (static_cast<std::uint8_t>(state) & 0x0F));
    frame[8] = MARKER_A;
    frame[9] = MARKER_B;
    frame[CHECKSUM_INDEX] = checksum(frame.data(), CHECKSUM_SPAN);
    return frame;
}

std::optional<ControllerToRoasterFrame>
ControllerToRoasterFrame::deserialize(const std::array<std::uint8_t, FRAME_LEN> &frame)
{
    if (frame[0] != H1 || frame[1] != H2)
    {
        return std::nullopt;
    }
    if (checksum(frame.data(), CHECKSUM_SPAN) != frame[CHECKSUM_INDEX])
    {
        return std::nullopt;
    }

    ControllerToRoasterFrame out;
    out.filter = frame[2];
    out.heat = frame[4];
    out.fan = frame[5];
    out.mode = frame[6];
    out.family = static_cast<RoasterFamily>(frame[7] & 0xF0);
    out.state = static_cast<RoasterState>(frame[7] & 0x0F);
    return out;
}

bool RoasterToControllerFrame::valid(const std::array<std::uint8_t, FRAME_LEN> &frame)
{
    if (frame[0] != H1 || frame[1] != H2)
    {
        return false;
    }
    return checksum(frame.data(), CHECKSUM_SPAN) == frame[CHECKSUM_INDEX];
}

std::optional<RoasterToControllerFrame>
RoasterToControllerFrame::parse(const std::array<std::uint8_t, FRAME_LEN> &frame)
{
    if (!valid(frame))
    {
        return std::nullopt;
    }

    RoasterToControllerFrame out;
    std::uint16_t raw = static_cast<std::uint16_t>((frame[2] << 8) | frame[3]);
    out.temperature_raw = clamp<std::uint16_t>(raw, TEMP_RAW_MIN, TEMP_RAW_MAX);
    out.reserved_bytes = {frame[4], frame[5], frame[6], frame[7]};
    out.raw = frame;
    return out;
}

} // namespace cubean
