/*
 * Host unit tests for the TC4/HiBean ASCII codec.
 *
 * Built and run by `make test-tc4` (host g++, no ESP-IDF, no FreeRTOS). These
 * lock in the TC4 behaviour HiBean and Artisan rely on for the serial/BLE
 * handshake, the READ field order (0,ET,BT,heat,fan) and the UNITS scale
 * command, mirroring the ARDUINOTC4 / community HiBean firmware convention.
 *
 * No test framework is used (the repository has none); failures print and the
 * process exits 1.
 */
#include <cstdio>
#include <string>

#include "cubean_metrics.hpp"
#include "tc4_hibean_protocol.hpp"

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

void test_channel_handshake()
{
    // "CHAN" must return the TC4 channel handshake Artisan waits for.
    CHECK_EQ(cubean::format_channels(), std::string("# Active channels set to 2100\r\n"));

    const auto chan = cubean::parse_command("CHAN");
    CHECK(chan.has_value());
    CHECK(chan->type == cubean::Tc4CommandType::Channel);

    // CHAN;<mask> is parsed, but the reply is pinned to the canonical 2100 mask
    // (channel 1 = ET, channel 2 = BT): the READ field layout never changes, so
    // echoing the requested mask cannot make a different layout true.
    const auto chan_mask = cubean::parse_command("CHAN;1200");
    CHECK(chan_mask.has_value());
    CHECK(chan_mask->type == cubean::Tc4CommandType::Channel);
    CHECK_EQ(chan_mask->param_text, std::string("1200"));
    CHECK_EQ(cubean::format_channels(), std::string("# Active channels set to 2100\r\n"));
}

void test_temperature_scale()
{
    // UNITS;<C|F> selects the scale; the READ BT field (third comma field) follows it.
    const auto units_f = cubean::parse_command("UNITS;F");
    CHECK(units_f.has_value());
    CHECK(units_f->type == cubean::Tc4CommandType::Units);
    CHECK(units_f->unit_cf == 'F');

    const auto units_c = cubean::parse_command("units;c"); // lower-case must work
    CHECK(units_c.has_value());
    CHECK(units_c->type == cubean::Tc4CommandType::Units);
    CHECK(units_c->unit_cf == 'C');

    cubean::RoasterMetrics metrics;
    metrics.bean_temp_c = 105.3f;
    cubean::RoasterCommand commanded;
    commanded.heat_percentage = 50;
    commanded.fan_speed_percentage = 30;

    // READ layout: 0,<ET>,<BT>,<heat>,<fan>. TC4 channel 1 (second comma field) is
    // ET and channel 2 (third field) is BT - the positions HiBean's TC4 device
    // entries and Artisan's ARDUINOTC4 meter parse. This roaster has no ET probe,
    // so the ET slot carries the -1.0 sentinel and is never unit-converted.
    const std::string status_c = cubean::format_status(metrics, commanded, cubean::TemperatureUnit::Celsius);
    CHECK_EQ(status_c, std::string("0,-1.0,105.3,50,30\r\n"));
    // The bean temperature must be the third comma field (guards against a
    // reintroduced BT/ET swap, which makes HiBean show BT as ET and BT = 0).
    CHECK(status_c.rfind("0,-1.0,105.3,", 0) == 0);
    // 105.3 C -> 221.54 F, one decimal place, BT only (ET stays -1.0).
    CHECK_EQ(cubean::format_status(metrics, commanded, cubean::TemperatureUnit::Fahrenheit),
             std::string("0,-1.0,221.5,50,30\r\n"));
}

void test_filter_and_units()
{
    // FILT;<w> (temperature-filter weight): only the first value of the comma list
    // is parsed, and it is acknowledged like the reference firmware.
    const auto filt = cubean::parse_command("FILT;70,70,70,70");
    CHECK(filt.has_value());
    CHECK(filt->type == cubean::Tc4CommandType::FilterWeight);
    CHECK(filt->value == 70.0);
    CHECK_EQ(cubean::format_filter_weight(70), std::string("# Physical channel 1 filter set to 70\r\n"));

    // UNITS;<C|F> is acknowledged with a '#' line so hosts do not stall.
    CHECK_EQ(cubean::format_units(cubean::TemperatureUnit::Celsius), std::string("# Units set to C\r\n"));
    CHECK_EQ(cubean::format_units(cubean::TemperatureUnit::Fahrenheit), std::string("# Units set to F\r\n"));
}

void test_commands()
{
    const auto read = cubean::parse_command("READ");
    CHECK(read.has_value());
    CHECK(read->type == cubean::Tc4CommandType::Read);

    const auto heat = cubean::parse_command("OT1;50");
    CHECK(heat.has_value());
    CHECK(heat->type == cubean::Tc4CommandType::HeaterOt1);

    cubean::RoasterCommand current;
    current.family_state.state = cubean::RoasterState::Idle;
    const auto mapped = cubean::to_roaster_command(*heat, current);
    CHECK(mapped.has_value());
    CHECK(mapped->heat_percentage == 50);
    CHECK(mapped->family_state.state == cubean::RoasterState::Active);
}

} // namespace

int main()
{
    test_channel_handshake();
    test_temperature_scale();
    test_filter_and_units();
    test_commands();

    if (g_failures == 0)
    {
        std::printf("OK: %d checks passed\n", g_checks);
        return 0;
    }
    std::printf("FAILED: %d of %d checks failed\n", g_failures, g_checks);
    return 1;
}
