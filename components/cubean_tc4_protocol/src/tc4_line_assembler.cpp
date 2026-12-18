/*
 * TC4 command-line reassembly implementation. See tc4_line_assembler.hpp.
 */
#include "tc4_line_assembler.hpp"

namespace cubean
{

Tc4LineAssembler::Tc4LineAssembler(std::size_t max_pending) : max_pending_(max_pending)
{
    buffer_.reserve(max_pending_ + 1);
}

void Tc4LineAssembler::reset()
{
    buffer_.clear();
    resyncing_ = false;
}

std::size_t Tc4LineAssembler::feed(const std::uint8_t *data, std::size_t len, const LineHandler &on_line)
{
    if (data == nullptr || len == 0)
    {
        return 0;
    }

    std::size_t dispatched = 0;
    for (std::size_t i = 0; i < len; ++i)
    {
        const char c = static_cast<char>(data[i]);

        if (c != '\r' && c != '\n')
        {
            if (resyncing_)
            {
                ++dropped_bytes_;
                continue;
            }
            buffer_.push_back(c);
            if (buffer_.size() > max_pending_)
            {
                // No terminator in range: drop the whole fragment and wait for
                // the next CR/LF before trusting the stream again.
                dropped_bytes_ += buffer_.size();
                buffer_.clear();
                resyncing_ = true;
            }
            continue;
        }

        if (resyncing_)
        {
            ++dropped_bytes_; // terminator that ends the discarded line
            resyncing_ = false;
            continue;
        }

        if (!buffer_.empty())
        {
            if (on_line)
            {
                on_line(std::string_view(buffer_));
            }
            ++dispatched;
            buffer_.clear();
        }
        // An empty run (leading CRLF, "\r\n" pairs, stray terminators) is not a
        // command and produces no callback.
    }

    return dispatched;
}

} // namespace cubean
