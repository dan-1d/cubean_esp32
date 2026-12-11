/*
 * Host unit tests for the Cubean metric handler's temperature decoding.
 *
 * Built and run by `make test-metric` (host g++, no ESP-IDF, no FreeRTOS).
 *
 * The LOW and HIGH curves are two ADC ranges of the same probe. Around the ~80 C
 * hand-off the roaster's raw code jumps, and the same code reads ~80 C on HIGH
 * but ~8 C on LOW. These tests lock in the continuity-based family selection
 * that replaced the old 78/80 C hard-threshold logic, which mis-selected LOW at
 * the hand-off and decoded a real ~80 C roast as ~8 C.
 *
 * No test framework is used (the repository has none); failures print and the
 * process exits 1.
 */
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "cubean_metric_handler.hpp"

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

void check_near(double actual, double expected, double tolerance, const char *expression, int line)
{
    ++g_checks;
    if (std::fabs(actual - expected) > tolerance)
    {
        ++g_failures;
        std::printf("FAIL line %d: %s (expected %.2f, got %.2f)\n", line, expression, expected, actual);
    }
}

#define CHECK(condition) check((condition), #condition, __LINE__)
#define CHECK_NEAR(actual, expected, tolerance) check_near((actual), (expected), (tolerance), #actual, __LINE__)

// Decode one raw code through the handler's stateful auto family selection.
float decode(cubean::MetricHandler &handler, std::uint16_t raw)
{
    cubean::RoasterToControllerFrame frame;
    frame.temperature_raw = raw;
    return handler.to_metrics(frame).bean_temp_c;
}

struct Sample
{
    std::uint16_t raw;
    float expected_c;
};

/* A cold first sample is decoded with the LOW curve. */
void test_cold_start_uses_low()
{
    cubean::MetricHandler handler;
    CHECK_NEAR(decode(handler, 3796), 7.9, 1.5);
}

/*
 * Heating through the hand-off: LOW-regime codes for 8..76 C, then HIGH-regime
 * codes for 80..120 C. The reading must track the real temperature across the
 * raw-code jump and never fall back to ~8 C.
 */
void test_heating_crosses_hand_off()
{
    const Sample sequence[] = {
        {3796, 8.0f},  {3656, 20.0f}, {3451, 32.0f}, {3162, 44.0f},  {2778, 56.0f},
        {2316, 68.0f}, {1985, 76.0f}, // LOW regime ends here
        {3797, 80.0f}, {3765, 84.0f}, {3684, 92.0f}, {3582, 100.0f}, {3250, 120.0f},
    };

    cubean::MetricHandler handler;
    float previous = -1000.0f;
    for (const Sample &sample : sequence)
    {
        const float reading = decode(handler, sample.raw);
        CHECK_NEAR(reading, sample.expected_c, 1.5);
        CHECK(reading + 0.5f >= previous); // monotonic: no dip to the other family
        previous = reading;
    }

    // The specific regression: raw 3797 at the hand-off must read ~80 C, not ~8 C.
    cubean::MetricHandler boundary;
    CHECK_NEAR(decode(boundary, 1985), 76.0, 1.5);
    CHECK_NEAR(decode(boundary, 3797), 80.0, 1.5);
}

/*
 * Cooling from the HIGH regime back through the hand-off into LOW: the family
 * must switch back so the reading keeps tracking the real temperature.
 */
void test_cooling_crosses_hand_off()
{
    const Sample sequence[] = {
        {1985, 76.0f}, {3797, 80.0f}, // warm up into the HIGH regime (establishes history)
        {1985, 76.0f}, {2631, 60.0f}, {3268, 40.0f}, {3656, 20.0f}, {3796, 8.0f}, // cool into LOW
    };

    cubean::MetricHandler handler;
    for (const Sample &sample : sequence)
    {
        CHECK_NEAR(decode(handler, sample.raw), sample.expected_c, 1.5);
    }
}

/*
 * ~2 C of jitter right after crossing ~80 C must not flip the family back to
 * LOW: the reported value stays near 80 C and never collapses toward ~8 C.
 */
void test_noise_near_boundary_stays_high()
{
    const std::uint16_t jitter[] = {3797, 3782, 3812, 3790, 3805, 3775, 3797};

    cubean::MetricHandler handler;
    decode(handler, 1985); // arrive at the hand-off from the LOW regime (76 C)
    for (std::uint16_t raw : jitter)
    {
        const float reading = decode(handler, raw);
        CHECK(reading > 70.0f); // a family flip would drop this to ~8-10 C
        CHECK_NEAR(reading, 80.0, 3.0);
    }
}

/*
 * The explicit curve modes (used by the BLE dummy/mock profile) ignore the
 * auto-selection history and always apply the requested curve.
 */
void test_explicit_curve_override()
{
    cubean::MetricHandler low_only(cubean::TemperatureCurve::Low);
    CHECK_NEAR(decode(low_only, 3797), 7.8, 1.5);

    cubean::MetricHandler high_only(cubean::TemperatureCurve::High);
    CHECK_NEAR(decode(high_only, 3797), 80.0, 1.5);
    CHECK_NEAR(decode(high_only, 764), 250.0, 3.0);
}

/*
 * The runtime override (driven by the curve button) can force HIGH on a cold
 * handler: this is the "roaster was already in the upper portion" fix. Switching
 * back to LOW/Auto resets the continuity history, so the forced curve takes
 * effect immediately.
 */
void test_runtime_curve_override()
{
    cubean::MetricHandler handler;
    CHECK(handler.temperature_curve() == cubean::TemperatureCurve::Auto);

    handler.set_temperature_curve(cubean::TemperatureCurve::High);
    CHECK(handler.temperature_curve() == cubean::TemperatureCurve::High);
    CHECK_NEAR(decode(handler, 3797), 80.0, 1.5); // not ~8 C from the LOW curve

    handler.set_temperature_curve(cubean::TemperatureCurve::Low);
    CHECK(handler.temperature_curve() == cubean::TemperatureCurve::Low);
    CHECK_NEAR(decode(handler, 3797), 7.8, 1.5);

    handler.set_temperature_curve(cubean::TemperatureCurve::Auto);
    CHECK(handler.temperature_curve() == cubean::TemperatureCurve::Auto);
    // Auto restarted from a cold-history state -> LOW for the first sample.
    CHECK_NEAR(decode(handler, 3797), 7.8, 1.5);
}

} // namespace

int main()
{
    test_cold_start_uses_low();
    test_heating_crosses_hand_off();
    test_cooling_crosses_hand_off();
    test_noise_near_boundary_stays_high();
    test_explicit_curve_override();
    test_runtime_curve_override();

    std::printf("%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
