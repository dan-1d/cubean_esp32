/*
 * Host unit tests for the TC4/HiBean ASCII codec.
 *
 * Built and run by `make test-tc4` (host g++, no ESP-IDF, no FreeRTOS). These
 * lock in the behaviour Artisan relies on for the serial/BLE handshake and the
 * temperature-scale command, mirroring handleCHAN()/handleREAD()/UNITS in the
 * reference firmware (SkywalkerRoasterLab/Cubean/src/main.cpp).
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

    // CHAN;<mask> is echoed back so the host sees the mask it requested.
    const auto chan_mask = cubean::parse_command("CHAN;1200");
    CHECK(chan_mask.has_value());
    CHECK(chan_mask->type == cubean::Tc4CommandType::Channel);
    CHECK_EQ(chan_mask->param_text, std::string("1200"));
    CHECK_EQ(cubean::format_channels(chan_mask->param_text), std::string("# Active channels set to 1200\r\n"));
}

void test_temperature_scale()
{
    // UNITS;<C|F> selects the scale; the READ BT field (second) follows it (ET is 0).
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

    CHECK_EQ(cubean::format_status(metrics, commanded, cubean::TemperatureUnit::Celsius),
             std::string("0,105.3,0,50,30\r\n"));
    // 105.3 C -> 221.54 F, one decimal place.
    CHECK_EQ(cubean::format_status(metrics, commanded, cubean::TemperatureUnit::Fahrenheit),
             std::string("0,221.5,0,50,30\r\n"));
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
