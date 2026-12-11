/*
 * TC4 command-line reassembly for byte-oriented transports.
 *
 * A transport read (USB-Serial/JTAG, BLE write) has no relation to the TC4 line
 * framing: the host may deliver "READ\n" in one read, split it across reads, or
 * pack several lines into one. This assembler buffers the bytes, dispatches
 * every complete CR/LF-terminated line, and keeps the trailing partial line
 * until the rest of it arrives.
 *
 * There is deliberately NO idle timeout. A host that coalesces its writes
 * (Windows USBSER.SYS buffers small writes) can end a USB transfer in the
 * middle of a command and deliver the remainder much later; flushing a partial
 * line after a few milliseconds of silence destroyed exactly the case this
 * exists to fix (the dropped READ every ~1024 bytes / ~205 polls recorded in
 * the debug/ .alog captures).
 *
 * An unterminated command is therefore never executed. A line that exceeds
 * max_pending without a CR/LF is discarded and the assembler resynchronises at
 * the next terminator, so a peer that never terminates cannot grow the buffer
 * without bound.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace cubean
{

class Tc4LineAssembler
{
  public:
    // Called once per complete line (without the CR/LF). The view points into
    // the assembler's buffer and is only valid for the duration of the call.
    using LineHandler = std::function<void(std::string_view line)>;

    // Longest single command accepted without a terminator. TC4 commands are
    // short ("PID;50;50;200,200,200" is the longest); 256 bytes is generous.
    static constexpr std::size_t kDefaultMaxPending = 256;

    explicit Tc4LineAssembler(std::size_t max_pending = kDefaultMaxPending);

    // Feed one transport read. Returns the number of complete lines dispatched.
    // Lines are separated by CR, LF or CRLF; empty runs are skipped. The
    // handler must not call feed() again.
    std::size_t feed(const std::uint8_t *data, std::size_t len, const LineHandler &on_line);

    // Bytes held back waiting for their terminator.
    std::size_t pending() const
    {
        return buffer_.size();
    }

    std::size_t max_pending() const
    {
        return max_pending_;
    }

    // Bytes discarded because a line exceeded max_pending (including the tail
    // skipped while resynchronising to the next terminator).
    std::size_t dropped_bytes() const
    {
        return dropped_bytes_;
    }

    // Forget any pending partial line, e.g. when the host disconnects.
    void reset();

  private:
    std::string buffer_;
    std::size_t max_pending_;
    std::size_t dropped_bytes_ = 0;
    // True after an oversized line: ignore bytes until the next terminator so
    // the tail of the discarded line is not parsed as a command.
    bool resyncing_ = false;
};

} // namespace cubean
