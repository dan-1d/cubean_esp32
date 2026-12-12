/*
 * Host unit tests for the Cubean metric handler's temperature decoding.
 *
 * Built and run by `make test-temperature-decode` (host g++, no ESP-IDF, no
 * FreeRTOS).
 *
 * The LOW and HIGH curves are two ADC ranges of the same probe. Around the ~80 C
 * hand-off the roaster's raw code jumps, and the same code reads ~80 C on HIGH
 * but ~8 C on LOW. The tests lock in:
 *   - the reference three-formula decode (LOW poly3, HIGH asin, HIGH poly3);
 *   - panel-family decoding (0x2x/0x3x/0x6x/0x7x), the production fix;
 *   - the reference auto selector (78/80 thresholds, debounce, rate limit);
 *   - the range-exclusive raw-domain guard and the 50 C plausibility guard.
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
std::uint32_t g_now_ms = 0;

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

// One sample at the reference's 200 ms cadence.
cubean::RoasterMetrics sample(cubean::MetricHandler &handler, std::uint16_t raw)
{
    g_now_ms += 200;
    cubean::RoasterToControllerFrame frame;
    frame.temperature_raw = raw;
    return handler.to_metrics(frame, g_now_ms);
}

float decode(cubean::MetricHandler &handler, std::uint16_t raw)
{
    return sample(handler, raw).bean_temp_c;
}

// Feed the same raw code until the rate limit/EMA/debounce have settled.
float decode_settled(cubean::MetricHandler &handler, std::uint16_t raw, int samples = 200)
{
    float value = 0.0f;
    for (int i = 0; i < samples; ++i)
    {
        value = decode(handler, raw);
    }
    return value;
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
 * Heating through the hand-off: LOW-regime codes for 8..80 C, then HIGH-regime
 * codes for 80..120 C. The reading must track the real temperature across the
 * raw-code jump and never fall back to ~8 C. The 78/80 C boundary samples are
 * included because the reference thresholds need them before the jump.
 */
void test_heating_crosses_hand_off()
{
    const Sample sequence[] = {
        {3796, 8.0f},  {3656, 20.0f}, {3451, 32.0f}, {3162, 44.0f},  {2778, 56.0f},
        {2316, 68.0f}, {1985, 76.0f}, {1902, 78.0f}, {1820, 80.0f}, // LOW regime ends here
        {3797, 80.0f}, {3765, 84.0f}, {3684, 92.0f}, {3582, 100.0f}, {3250, 120.0f},
    };

    cubean::MetricHandler handler;
    float previous = -1000.0f;
    for (const Sample &entry : sequence)
    {
        const float reading = decode_settled(handler, entry.raw);
        CHECK_NEAR(reading, entry.expected_c, 2.0);
        CHECK(reading + 0.5f >= previous); // monotonic: no dip to the other family
        previous = reading;
    }
}

/*
 * Cooling from the HIGH regime back through the hand-off into LOW: the family
 * must switch back so the reading keeps tracking the real temperature.
 */
void test_cooling_crosses_hand_off()
{
    const Sample sequence[] = {
        {1985, 76.0f}, {1902, 78.0f}, {1820, 80.0f}, {3797, 80.0f}, {3765, 84.0f}, // warm into HIGH
        {3797, 80.0f}, {1820, 80.0f}, {1902, 78.0f}, {1985, 76.0f}, {2631, 60.0f}, // cool through the hand-off
        {3268, 40.0f}, {3656, 20.0f}, {3796, 8.0f},                                // into LOW
    };

    cubean::MetricHandler handler;
    for (const Sample &entry : sequence)
    {
        CHECK_NEAR(decode_settled(handler, entry.raw), entry.expected_c, 2.0);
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
    decode_settled(handler, 1985); // 76 C
    decode_settled(handler, 1902); // 78 C
    decode_settled(handler, 1820); // 80 C
    for (std::uint16_t raw : jitter)
    {
        const float reading = decode(handler, raw);
        CHECK(reading > 70.0f); // a family flip would drop this to ~8-10 C
        CHECK_NEAR(reading, 80.0, 3.0);
    }
}

/*
 * Explicit curve modes (button/config) force one family, independent of the
 * auto history. Each point uses a fresh handler because the 50 C plausibility
 * guard intentionally rejects implausible single-frame jumps.
 */
void test_explicit_curve_override()
{
    cubean::MetricHandler low_only(cubean::TemperatureCurve::Low);
    CHECK_NEAR(decode(low_only, 3797), 7.8, 1.5);

    cubean::MetricHandler high_only(cubean::TemperatureCurve::High);
    CHECK_NEAR(decode(high_only, 3797), 80.0, 1.5);

    cubean::MetricHandler high_hot(cubean::TemperatureCurve::High);
    CHECK_NEAR(decode(high_hot, 764), 250.0, 3.0);
}

/*
 * The runtime override (driven by the curve button) can force HIGH on a cold
 * handler: this is the "roaster was already in the upper portion" fix.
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
    CHECK_NEAR(decode(handler, 3797), 7.8, 1.5);
}

/* The panel family nibble is classified exactly like the reference. */
void test_panel_family_classification()
{
    CHECK(cubean::classify_temperature_family(0x05) == cubean::TemperatureFamily::Low);
    CHECK(cubean::classify_temperature_family(0x20) == cubean::TemperatureFamily::Low);
    CHECK(cubean::classify_temperature_family(0x25) == cubean::TemperatureFamily::Low);
    CHECK(cubean::classify_temperature_family(0x60) == cubean::TemperatureFamily::Low);
    CHECK(cubean::classify_temperature_family(0x6E) == cubean::TemperatureFamily::Low);
    CHECK(cubean::classify_temperature_family(0x30) == cubean::TemperatureFamily::High);
    CHECK(cubean::classify_temperature_family(0x35) == cubean::TemperatureFamily::High);
    CHECK(cubean::classify_temperature_family(0x70) == cubean::TemperatureFamily::High);
    CHECK(cubean::classify_temperature_family(0x7D) == cubean::TemperatureFamily::High);
    CHECK(cubean::classify_temperature_family(0x15) == cubean::TemperatureFamily::Unknown);
    CHECK(cubean::classify_temperature_family(0xE5) == cubean::TemperatureFamily::Unknown);
}

/*
 * Production fix: while the panel is fresh its family decides the curve, even
 * for an ambiguous raw code and even if the roaster booted hot.
 */
void test_panel_family_decodes_ambiguous_raw()
{
    cubean::MetricHandler high_panel;
    high_panel.set_panel_family(cubean::TemperatureFamily::High);
    CHECK(high_panel.have_panel_family());
    const cubean::RoasterMetrics high = sample(high_panel, 2750);
    CHECK(high.family == cubean::TemperatureFamily::High);
    CHECK(high.source == cubean::TemperatureSource::Panel);
    CHECK_NEAR(high.bean_temp_c, 142.0, 2.0);

    high_panel.set_panel_family(cubean::TemperatureFamily::Low);
    const cubean::RoasterMetrics low = sample(high_panel, 2750);
    CHECK(low.family == cubean::TemperatureFamily::Low);
    CHECK_NEAR(low.bean_temp_c, 56.5, 2.0);

    high_panel.clear_panel_family();
    CHECK(!high_panel.have_panel_family());
    // Without the panel the ambiguous code falls back to the LOW policy.
    CHECK_NEAR(decode(high_panel, 2750), 56.5, 2.0);
}

/*
 * Unrecognised panel nibble: reference fallback picks LOW poly3 vs HIGH poly3,
 * whichever decoded value is closer to 80 C.
 */
void test_unknown_panel_family_fallback()
{
    cubean::MetricHandler near_80;
    near_80.set_panel_family(cubean::TemperatureFamily::Unknown);
    const cubean::RoasterMetrics high = sample(near_80, 3797);
    CHECK(high.family == cubean::TemperatureFamily::High);
    CHECK_NEAR(high.bean_temp_c, 81.6, 2.0); // HIGH poly3, not asin

    cubean::MetricHandler mid_range;
    mid_range.set_panel_family(cubean::TemperatureFamily::Unknown);
    const cubean::RoasterMetrics low = sample(mid_range, 2750);
    CHECK(low.family == cubean::TemperatureFamily::Low);
    CHECK_NEAR(low.bean_temp_c, 56.5, 2.0);
}

/*
 * First-sample domain guard: raw codes only one ADC range can produce lock the
 * family without help from a panel (fixes very hot boots, e.g. >~184 C).
 */
void test_first_sample_domain_guard()
{
    cubean::MetricHandler low_only;
    CHECK_NEAR(decode(low_only, 3850), 1.6, 1.5); // HIGH does not produce >80 C here

    cubean::MetricHandler high_only;
    CHECK_NEAR(decode(high_only, 1000), 226.4, 3.0); // LOW would mean >80 C here

    cubean::MetricHandler ambiguous;
    CHECK_NEAR(decode(ambiguous, 2750), 56.5, 2.0); // reference LOW default
}

/*
 * 50 C plausibility guard: a decode glitch inside one family is rejected and
 * the previous reading is kept.
 */
void test_plausibility_guard()
{
    cubean::MetricHandler handler;
    handler.set_panel_family(cubean::TemperatureFamily::Low);
    CHECK_NEAR(decode(handler, 2750), 56.5, 2.0);
    // LOW(764) = 111.6 C: a 55 C jump inside the same family -> rejected.
    CHECK_NEAR(decode(handler, 764), 56.5, 2.0);
    // A plausible change is accepted.
    CHECK_NEAR(decode(handler, 2200), 70.8, 2.0);
}

/*
 * Auto mode applies the reference 4 C/s rate limit and EMA: a 12 C step in one
 * frame is not displayed instantly, but converges after enough samples.
 */
void test_auto_rate_limit_and_smoothing()
{
    cubean::MetricHandler handler;
    CHECK_NEAR(decode(handler, 3656), 20.0, 1.5);

    const float first_step = decode(handler, 3451);
    CHECK(first_step > 20.0f);
    CHECK(first_step < 20.6f);

    CHECK_NEAR(decode_settled(handler, 3451), 32.0, 2.0);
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
    test_panel_family_classification();
    test_panel_family_decodes_ambiguous_raw();
    test_unknown_panel_family_fallback();
    test_first_sample_domain_guard();
    test_plausibility_guard();
    test_auto_rate_limit_and_smoothing();

    std::printf("%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
