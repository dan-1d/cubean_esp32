/*
 * Incremental FE EF frame finder mirroring feef_poll_frame() in the reference
 * firmware (and the simulator's FrameParser).
 *
 * Pure C++ (no ESP-IDF dependency).
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "cubean_protocol.hpp"

namespace cubean
{

class FrameParser
{
  public:
    // Drop any buffered, partial data.
    void reset();

    // Feed arbitrary byte chunks. Appends every complete, checksum-valid frame
    // to `out`. Bad checksums are dropped and the parser resynchronises on the
    // next FE EF header (one-byte overlap) so noise cannot misalign the stream.
    void feed(const std::uint8_t *data, std::size_t len, std::vector<std::array<std::uint8_t, FRAME_LEN>> &out);
    void feed(const std::vector<std::uint8_t> &data, std::vector<std::array<std::uint8_t, FRAME_LEN>> &out);

  private:
    std::vector<std::uint8_t> buffer_;
};

} // namespace cubean
