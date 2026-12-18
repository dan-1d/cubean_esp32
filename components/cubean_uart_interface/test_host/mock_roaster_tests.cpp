/*
 * Host validation for the mock roaster/panel scenarios.
 *
 * Built and run by `make test-mock-roaster` (host g++, no ESP-IDF, no
 * FreeRTOS).
 *
 * For each scenario the test reproduces the real read path:
 *
 *   MockRoasterProfile -> panel control frame -> ControllerToRoasterFrame
 *     -> classify_temperature_family() -> MetricHandler::set_panel_family()
 *   MockRoasterProfile -> roaster status frame -> RoasterToControllerFrame
 *     -> MetricHandler::to_metrics() -> decoded bean temperature
 *
 * It then checks that the firmware decodes the simulated temperature and that
 * every sample-to-sample step is small (no discontinuous jumps), including the
 * ~80 C LOW/HIGH ADC hand-off.
 */
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "cubean_frames.hpp"
#include "cubean_metric_handler.hpp"
#include "cubean_mock_roaster.hpp"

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

constexpr std::uint32_t FRAME_MS = 200;

std::array<std::uint8_t, cubean::FRAME_LEN> make_status_frame(std::uint16_t temperature_raw)
{
    std::array<std::uint8_t, cubean::FRAME_LEN> raw{};
    raw[0] = cubean::H1;
    raw[1] = cubean::H2;
    raw[2] = static_cast<std::uint8_t>((temperature_raw >> 8) & 0xFF);
    raw[3] = static_cast<std::uint8_t>(temperature_raw & 0xFF);
    raw[4] = 0x00;
    raw[5] = 0x00;
    raw[6] = 0x00;
    raw[7] = 0x00;
    raw[8] = cubean::MARKER_A;
    raw[9] = cubean::MARKER_B;
    raw[10] = cubean::checksum(raw.data(), cubean::CHECKSUM_SPAN);
    return raw;
}

struct ScenarioExpectation
{
    const char *name;
    cubean::MockScenario scenario;
    float start_c;
    float target_c;
    float min_c;
    float max_c;
    int samples;
};

void run_scenario(const ScenarioExpectation &expectation, float max_temp_step_c)
{
    std::printf("scenario: %s\n", expectation.name);

    cubean::MockProfileConfig config;
    config.scenario = expectation.scenario;
    config.rate_c_per_s = 5.0f;
    config.loop = false;
    // Explicit overrides exercise the same scenario at different start points.
    config.start_c = expectation.start_c;
    config.target_c = expectation.target_c;

    cubean::MockRoasterProfile profile(config);
    cubean::MetricHandler handler(cubean::TemperatureCurve::Auto);

    std::uint32_t now_ms = 0;
    float previous = 0.0f;
    bool have_previous = false;
    float first_decoded = 0.0f;
    float last_decoded = 0.0f;
    float min_decoded = 999.0f;
    float max_decoded = -999.0f;
    float max_error = 0.0f;
    int parsed_status = 0;
    int parsed_panel = 0;

    for (int i = 0; i < expectation.samples; ++i)
    {
        const cubean::MockSample sample = profile.next(now_ms);

        // 1. The panel source emits a valid control frame carrying the family.
        cubean::ControllerToRoasterFrame panel;
        panel.filter = 5;
        panel.heat = sample.heat;
        panel.fan = sample.fan;
        panel.mode = sample.mode;
        panel.family = sample.family;
        panel.state = sample.state;
        const auto panel_frame = panel.serialize();
        const auto parsed_panel_frame = cubean::ControllerToRoasterFrame::deserialize(panel_frame);
        CHECK(parsed_panel_frame.has_value());
        if (parsed_panel_frame)
        {
            ++parsed_panel;
            handler.set_panel_family(
                cubean::classify_temperature_family(static_cast<std::uint8_t>(parsed_panel_frame->family)));
        }

        // 2. The roaster status frame must pass the normal frame parser.
        const auto status_frame = make_status_frame(sample.temperature_raw);
        const auto parsed_status_frame = cubean::RoasterToControllerFrame::parse(status_frame);
        CHECK(parsed_status_frame.has_value());
        if (!parsed_status_frame)
        {
            now_ms += FRAME_MS;
            continue;
        }
        ++parsed_status;

        // 3. Decode with the real metric handler, exactly like Tc4Bridge.
        const cubean::RoasterMetrics metrics = handler.to_metrics(*parsed_status_frame, now_ms);
        last_decoded = metrics.bean_temp_c;
        if (!have_previous)
        {
            first_decoded = metrics.bean_temp_c;
            have_previous = true;
        }
        else
        {
            CHECK(std::fabs(metrics.bean_temp_c - previous) <= max_temp_step_c);
        }

        const float error = std::fabs(metrics.bean_temp_c - sample.temperature_c);
        if (error > max_error)
        {
            max_error = error;
        }
        if (metrics.bean_temp_c < min_decoded)
        {
            min_decoded = metrics.bean_temp_c;
        }
        if (metrics.bean_temp_c > max_decoded)
        {
            max_decoded = metrics.bean_temp_c;
        }

        // Accuracy: the real MetricHandler must reproduce the generated
        // temperature, and the generator's own inverse-curve check must agree.
        CHECK_NEAR(metrics.bean_temp_c, sample.temperature_c, 1.0);
        CHECK(profile.self_check(sample));

        previous = metrics.bean_temp_c;
        now_ms += FRAME_MS;
    }

    CHECK(parsed_status == expectation.samples);
    CHECK(parsed_panel == expectation.samples);
    CHECK_NEAR(first_decoded, expectation.start_c, 1.5);
    CHECK_NEAR(last_decoded, expectation.target_c, 1.5);
    CHECK_NEAR(min_decoded, expectation.min_c, 1.5);
    CHECK_NEAR(max_decoded, expectation.max_c, 1.5);
    CHECK(max_error <= 1.0f);

    std::printf("  start %.1f C, end %.1f C, range %.1f..%.1f C, max error %.2f C, %d frames\n",
                static_cast<double>(first_decoded), static_cast<double>(last_decoded), static_cast<double>(min_decoded),
                static_cast<double>(max_decoded), static_cast<double>(max_error), parsed_status);
}

struct RoastKey
{
    float time_s;
    float temperature_c;
    int heat;
    int fan;
};

void test_full_roast_keyframes()
{
    std::printf("full roast keyframes and interpolation\n");

    const RoastKey keys[] = {
        {0.0f, 16.0f, 100, 20},  {30.0f, 180.0f, 100, 20},  {40.0f, 70.0f, 60, 50},   {60.0f, 110.0f, 60, 50},
        {90.0f, 160.0f, 40, 80}, {120.0f, 194.0f, 40, 100}, {140.0f, 130.0f, 0, 100},
    };

    cubean::MockProfileConfig config;
    config.scenario = cubean::MockScenario::FullRoast;
    cubean::MockRoasterProfile profile(config);

    for (const RoastKey &key : keys)
    {
        const cubean::MockSample sample = profile.next(static_cast<std::uint32_t>(key.time_s * 1000.0f));
        CHECK_NEAR(sample.temperature_c, key.temperature_c, 0.01);
        CHECK(sample.heat == key.heat);
        CHECK(sample.fan == key.fan);
        CHECK(profile.self_check(sample));
    }

    // Mid-segment interpolation: temperature, heat and fan all interpolate.
    const RoastKey midpoints[] = {
        {35.0f, 125.0f, 80, 35},  // between 30 s and 40 s
        {50.0f, 90.0f, 60, 50},   // between 40 s and 60 s
        {75.0f, 135.0f, 50, 65},  // between 60 s and 90 s
        {130.0f, 162.0f, 20, 100} // between 120 s and 140 s
    };
    for (const RoastKey &key : midpoints)
    {
        const cubean::MockSample sample = profile.next(static_cast<std::uint32_t>(key.time_s * 1000.0f));
        CHECK_NEAR(sample.temperature_c, key.temperature_c, 0.5);
        CHECK(sample.heat == key.heat);
        CHECK(sample.fan == key.fan);
    }

    // After the final keyframe the profile holds the cooling state.
    const cubean::MockSample held = profile.next(150000);
    CHECK_NEAR(held.temperature_c, 130.0f, 0.01);
    CHECK(held.heat == 0);
    CHECK(held.fan == 100);
    CHECK(held.state == cubean::RoasterState::BeanCoolingHighTemp);
    CHECK(held.mode == 0x01);
}

} // namespace

int main()
{
    test_full_roast_keyframes();

    // Default full-roast schedule, sampled every 200 ms through its 140 s
    // timeline and a final hold. Its steepest segment is 11 C/s, so the
    // per-frame continuity limit is 2.5 C.
    run_scenario({"full roast", cubean::MockScenario::FullRoast, 16.0f, 130.0f, 16.0f, 194.0f, 750}, 2.5f);

    // Normal preheat crosses the ~80 C LOW->HIGH hand-off from a cold start.
    run_scenario({"normal preheat", cubean::MockScenario::NormalPreheat, 16.0f, 180.0f, 16.0f, 180.0f, 250}, 1.5f);

    // Hot start begins on the HIGH curve; a decoder that defaulted to LOW would
    // report ~8 C instead of ~90 C.
    run_scenario({"hot start 90 C", cubean::MockScenario::HotStart, 90.0f, 180.0f, 90.0f, 180.0f, 200}, 1.5f);

    // Same scenario with different (hotter) starting points.
    run_scenario({"hot start 120 C", cubean::MockScenario::HotStart, 120.0f, 180.0f, 120.0f, 180.0f, 150}, 1.5f);
    run_scenario({"hot start 160 C", cubean::MockScenario::HotStart, 160.0f, 180.0f, 160.0f, 180.0f, 80}, 1.5f);

    // Drop cools from 190 C through the HIGH->LOW hand-off back to 60 C.
    run_scenario({"drop", cubean::MockScenario::Drop, 190.0f, 60.0f, 60.0f, 190.0f, 250}, 1.5f);

    // Hot charge: 180 C -> drop to 70 C -> reheat to 150 C. Exercises a
    // HIGH->LOW->HIGH hand-off in one continuous run.
    run_scenario({"hot charge", cubean::MockScenario::HotCharge, 180.0f, 150.0f, 70.0f, 180.0f, 250}, 1.5f);

    // Legacy ping-pong profile stays continuous at both turnarounds.
    run_scenario({"legacy ramp", cubean::MockScenario::LegacyRamp, 80.0f, 260.0f, 80.0f, 260.0f, 250}, 1.5f);

    std::printf("%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
