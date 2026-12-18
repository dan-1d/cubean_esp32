/*
 * Host unit tests for the TC4 command-line reassembler used by the direct
 * USB-Serial/JTAG transport (cubean_usb_serial_stream).
 *
 * Built and run by `make test-usb-lines` (host g++, no ESP-IDF, no FreeRTOS).
 *
 * These lock in the framing rules that keep Artisan's READ polls working:
 *  - a command split across transport reads is reassembled, with NO idle
 *    timeout (a Windows CDC host can end a USB transfer mid-command and deliver
 *    the rest much later; flushing after 100 ms of silence dropped the READ
 *    every ~1024 bytes / ~205 polls seen in the debug/ .alog captures),
 *  - several commands in one read are all dispatched,
 *  - an unterminated command is never executed,
 *  - an oversized unterminated line is dropped and the stream resynchronises at
 *    the next terminator instead of parsing the tail as a command.
 *
 * No test framework is used (the repository has none); failures print and the
 * process exits 1.
 */
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "tc4_line_assembler.hpp"

namespace
{

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const char *expression, int line)
{
    ++g_checks;
    if (!condition)
    {
        ++g_failures;
        std::printf("FAIL line %d: %s\n", line, expression);
    }
}

void check_equal(const std::string &actual, const std::string &expected, const char *expression, int line)
{
    ++g_checks;
    if (actual != expected)
    {
        ++g_failures;
        std::printf("FAIL line %d: %s\n  expected: %s\n  actual:   %s\n", line, expression, expected.c_str(),
                    actual.c_str());
    }
}

#define CHECK(condition) check((condition), #condition, __LINE__)
#define CHECK_EQ(actual, expected) check_equal((actual), (expected), #actual, __LINE__)

std::vector<std::string> feed(cubean::Tc4LineAssembler &assembler, const std::string &chunk)
{
    std::vector<std::string> lines;
    const std::size_t dispatched = assembler.feed(reinterpret_cast<const std::uint8_t *>(chunk.data()), chunk.size(),
                                                  [&lines](std::string_view line) { lines.emplace_back(line); });
    CHECK(dispatched == lines.size());
    return lines;
}

void test_single_line()
{
    cubean::Tc4LineAssembler assembler;
    const std::vector<std::string> lines = feed(assembler, "READ\n");
    CHECK(lines.size() == 1);
    CHECK_EQ(lines.at(0), std::string("READ"));
    CHECK(assembler.pending() == 0);
    CHECK(assembler.dropped_bytes() == 0);
}

void test_crlf_is_one_line()
{
    // Artisan's TC4 meter terminates with CR/LF: the pair must not produce an
    // empty second command.
    cubean::Tc4LineAssembler assembler;
    const std::vector<std::string> lines = feed(assembler, "CHAN;1200\r\n");
    CHECK(lines.size() == 1);
    CHECK_EQ(lines.at(0), std::string("CHAN;1200"));
}

void test_split_across_reads()
{
    // The regression this component exists for: "REA" and "D\r\n" arrive in two
    // USB reads.
    cubean::Tc4LineAssembler assembler;

    std::vector<std::string> first = feed(assembler, "REA");
    CHECK(first.empty());
    CHECK(assembler.pending() == 3);

    const std::vector<std::string> second = feed(assembler, "D\r\n");
    CHECK(second.size() == 1);
    CHECK_EQ(second.at(0), std::string("READ"));
    CHECK(assembler.pending() == 0);
    CHECK(assembler.dropped_bytes() == 0);
}

void test_split_with_long_gap()
{
    // No idle timeout: nothing happens between the two reads (there is no timer
    // in the assembler at all), so a host that ends a transfer mid-command and
    // delivers the rest seconds later still gets one complete line. The old
    // implementation flushed the partial after 100 ms of silence and answered a
    // truncated (or unparsable) command.
    cubean::Tc4LineAssembler assembler;

    CHECK(feed(assembler, "OT1;").empty());
    CHECK(assembler.pending() == 4);

    // Arbitrary delay here: sleeping would not change the result, which is the
    // point of the test.
    const std::vector<std::string> lines = feed(assembler, "50\n");
    CHECK(lines.size() == 1);
    CHECK_EQ(lines.at(0), std::string("OT1;50"));
    CHECK(assembler.pending() == 0);
}

void test_multiple_lines_in_one_read()
{
    // A coalescing host can pack several polls into one USB transfer.
    cubean::Tc4LineAssembler assembler;
    const std::vector<std::string> lines = feed(assembler, "CHAN;1200\r\nREAD\nREAD\r\n");
    CHECK(lines.size() == 3);
    CHECK_EQ(lines.at(0), std::string("CHAN;1200"));
    CHECK_EQ(lines.at(1), std::string("READ"));
    CHECK_EQ(lines.at(2), std::string("READ"));
    CHECK(assembler.pending() == 0);
}

void test_empty_lines_are_skipped()
{
    cubean::Tc4LineAssembler assembler;
    const std::vector<std::string> lines = feed(assembler, "\r\n\r\nREAD\r\n\n");
    CHECK(lines.size() == 1);
    CHECK_EQ(lines.at(0), std::string("READ"));
}

void test_unterminated_command_never_runs()
{
    // A command without CR/LF is a protocol error: it must not be executed, and
    // it must survive until its terminator arrives.
    cubean::Tc4LineAssembler assembler;
    CHECK(feed(assembler, "OT1;100").empty());
    CHECK(assembler.pending() == 7);
    CHECK(assembler.dropped_bytes() == 0);

    const std::vector<std::string> lines = feed(assembler, "\n");
    CHECK(lines.size() == 1);
    CHECK_EQ(lines.at(0), std::string("OT1;100"));

    // reset() (host disconnect) discards a stale partial.
    CHECK(feed(assembler, "READ").empty());
    assembler.reset();
    CHECK(assembler.pending() == 0);
}

void test_oversize_resynchronises()
{
    // max_pending 8: "ABCDEFGHI" overflows on the 9th byte (9 bytes dropped),
    // "JK" is skipped while resynchronising and the terminating "\n" ends the
    // bad line (3 more). The following READ must still work, and the tail must
    // not be parsed as a command.
    cubean::Tc4LineAssembler assembler(8);
    const std::vector<std::string> lines = feed(assembler, "ABCDEFGHIJK\nREAD\n");
    CHECK(lines.size() == 1);
    CHECK_EQ(lines.at(0), std::string("READ"));
    CHECK(assembler.dropped_bytes() == 12);
    CHECK(assembler.pending() == 0);
}

void test_empty_feed_is_noop()
{
    cubean::Tc4LineAssembler assembler;
    CHECK(assembler.feed(nullptr, 0, nullptr) == 0);
    CHECK(assembler.feed(reinterpret_cast<const std::uint8_t *>("READ\n"), 0, nullptr) == 0);
    CHECK(assembler.pending() == 0);
}

void test_default_max_pending()
{
    // The USB transport configures this from UsbSerialConfig::max_pending_command.
    cubean::Tc4LineAssembler assembler;
    CHECK(assembler.max_pending() == cubean::Tc4LineAssembler::kDefaultMaxPending);
    CHECK(cubean::Tc4LineAssembler::kDefaultMaxPending == 256);
}

} // namespace

int main()
{
    test_single_line();
    test_crlf_is_one_line();
    test_split_across_reads();
    test_split_with_long_gap();
    test_multiple_lines_in_one_read();
    test_empty_lines_are_skipped();
    test_unterminated_command_never_runs();
    test_oversize_resynchronises();
    test_empty_feed_is_noop();
    test_default_max_pending();

    if (g_failures == 0)
    {
        std::printf("OK: %d checks passed\n", g_checks);
        return 0;
    }
    std::printf("FAILED: %d of %d checks failed\n", g_failures, g_checks);
    return 1;
}
