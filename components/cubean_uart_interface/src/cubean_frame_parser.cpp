/*
 * Incremental FE EF frame finder. Pure C++ (no ESP-IDF dependency).
 */
#include "cubean_frame_parser.hpp"

#include <algorithm>

#include "cubean_frames.hpp"

namespace cubean
{
namespace
{
constexpr std::uint8_t HEADER[2] = {H1, H2};
} // namespace

void FrameParser::reset()
{
    buffer_.clear();
}

void FrameParser::feed(const std::vector<std::uint8_t> &data, std::vector<std::array<std::uint8_t, FRAME_LEN>> &out)
{
    feed(data.data(), data.size(), out);
}

void FrameParser::feed(const std::uint8_t *data, std::size_t len, std::vector<std::array<std::uint8_t, FRAME_LEN>> &out)
{
    buffer_.insert(buffer_.end(), data, data + len);

    while (true)
    {
        // Locate the next FE EF header.
        auto header = std::search(buffer_.begin(), buffer_.end(), std::begin(HEADER), std::end(HEADER));
        if (header == buffer_.end())
        {
            // Keep a trailing H1 in case the next chunk begins with H2.
            if (!buffer_.empty() && buffer_.back() == H1)
            {
                buffer_.erase(buffer_.begin(), buffer_.end() - 1);
            }
            else
            {
                buffer_.clear();
            }
            break;
        }

        // Drop anything before the header.
        const auto offset = static_cast<std::size_t>(std::distance(buffer_.begin(), header));
        if (offset != 0)
        {
            buffer_.erase(buffer_.begin(), buffer_.begin() + offset);
        }

        if (buffer_.size() < FRAME_LEN)
        {
            break; // wait for more bytes
        }

        std::array<std::uint8_t, FRAME_LEN> candidate{};
        std::copy_n(buffer_.begin(), FRAME_LEN, candidate.begin());

        if (RoasterToControllerFrame::valid(candidate))
        {
            out.push_back(candidate);
            buffer_.erase(buffer_.begin(), buffer_.begin() + FRAME_LEN);
        }
        else
        {
            buffer_.erase(buffer_.begin()); // 1-byte overlap resync
        }
    }
}

} // namespace cubean
