/*
 * Deterministic mock roaster/panel temperature profile.
 *
 * See include/cubean_mock_roaster.hpp. The inverse curves mirror the decoder in
 * components/cubean_metric_handler/src/cubean_metric_handler.cpp:
 *
 *   LOW : y = 74.49 - 24.65*x - 0.24*x^3
 *   HIGH: y = -66.198*asin(clamp(0.00063224*raw - 1.4507, -1, 1)) + 162.93
 *   with x = ln(raw / (4095 - raw)).
 */
#include "cubean_mock_roaster.hpp"

#include <cmath>
#include <cstddef>

namespace cubean
{
namespace
{

constexpr std::uint16_t ADC_MAX = 4095;

constexpr float LOW_A = 74.49f;
constexpr float LOW_B = -24.65f;
constexpr float LOW_C = -0.24f;

constexpr float HIGH_SLOPE = 0.00063224f;
constexpr float HIGH_OFFSET = 1.4507f;
constexpr float HIGH_GAIN = 66.198f;
constexpr float HIGH_INTERCEPT = 162.93f;

// Both curves hand over around 80 C but at very different raw codes
// (LOW ~1820, HIGH ~3797).
constexpr float FAMILY_HANDOVER_C = 80.0f;

// Scenario endpoints.
constexpr float NORMAL_START_C = 16.0f;
constexpr float NORMAL_TARGET_C = 180.0f;
constexpr float HOT_START_C = 90.0f;
constexpr float HOT_TARGET_C = 180.0f;
constexpr float DROP_START_C = 190.0f;
constexpr float DROP_TARGET_C = 60.0f;
constexpr float HOT_CHARGE_START_C = 180.0f;
constexpr float HOT_CHARGE_DROP_C = 70.0f;
constexpr float HOT_CHARGE_TARGET_C = 150.0f;
constexpr float LEGACY_START_C = 80.0f;
constexpr float LEGACY_TARGET_C = 260.0f;

// Default full-roast schedule. Temperature, heat and fan are linearly
// interpolated between these points and the last point is held.
struct MockKeyframe
{
    float time_s;
    float temperature_c;
    float heat;
    float fan;
};

constexpr MockKeyframe FULL_ROAST_KEYFRAMES[] = {
    {0.0f, 16.0f, 100.0f, 20.0f},   {30.0f, 180.0f, 100.0f, 20.0f}, {40.0f, 70.0f, 60.0f, 50.0f},
    {60.0f, 110.0f, 60.0f, 50.0f},  {90.0f, 160.0f, 40.0f, 80.0f},  {120.0f, 194.0f, 40.0f, 100.0f},
    {140.0f, 130.0f, 0.0f, 100.0f},
};
constexpr std::size_t FULL_ROAST_KEYFRAME_COUNT = sizeof(FULL_ROAST_KEYFRAMES) / sizeof(FULL_ROAST_KEYFRAMES[0]);

// Time spent at the target before a looping rise/fall restarts.
constexpr std::uint32_t HOLD_MS = 3000;

template <typename T> T clamp(T value, T low, T high)
{
    return value < low ? low : (value > high ? high : value);
}

float log_ratio(std::uint16_t raw)
{
    const float value = static_cast<float>(clamp<std::uint16_t>(raw, 1, ADC_MAX - 1));
    return std::log(value / (static_cast<float>(ADC_MAX) - value));
}

} // namespace

MockRoasterProfile::MockRoasterProfile(const MockProfileConfig &config)
{
    reset(config);
}

void MockRoasterProfile::reset(const MockProfileConfig &config)
{
    config_ = config;
    apply_scenario_defaults();
    initialised_ = true;
    have_last_ms_ = false;
    last_ms_ = 0;
    current_c_ = resolved_start_c();
    direction_ = (resolved_target_c() >= resolved_start_c()) ? 1 : -1;
    holding_ = false;
    hold_start_ms_ = 0;
    hot_charge_reheating_ = false;
}

void MockRoasterProfile::apply_scenario_defaults()
{
    if (config_.rate_c_per_s <= 0.01f)
    {
        config_.rate_c_per_s = 5.0f;
    }
    if (config_.start_c == 0.0f)
    {
        switch (config_.scenario)
        {
        case MockScenario::NormalPreheat:
            config_.start_c = NORMAL_START_C;
            break;
        case MockScenario::HotStart:
            config_.start_c = HOT_START_C;
            break;
        case MockScenario::Drop:
            config_.start_c = DROP_START_C;
            break;
        case MockScenario::HotCharge:
            config_.start_c = HOT_CHARGE_START_C;
            break;
        case MockScenario::FullRoast:
            config_.start_c = FULL_ROAST_KEYFRAMES[0].temperature_c;
            break;
        case MockScenario::LegacyRamp:
        default:
            config_.start_c = LEGACY_START_C;
            break;
        }
    }
    if (config_.target_c == 0.0f)
    {
        switch (config_.scenario)
        {
        case MockScenario::NormalPreheat:
            config_.target_c = NORMAL_TARGET_C;
            break;
        case MockScenario::HotStart:
            config_.target_c = HOT_TARGET_C;
            break;
        case MockScenario::Drop:
            config_.target_c = DROP_TARGET_C;
            break;
        case MockScenario::HotCharge:
            config_.target_c = HOT_CHARGE_TARGET_C;
            break;
        case MockScenario::FullRoast:
            config_.target_c = FULL_ROAST_KEYFRAMES[FULL_ROAST_KEYFRAME_COUNT - 1].temperature_c;
            break;
        case MockScenario::LegacyRamp:
        default:
            config_.target_c = LEGACY_TARGET_C;
            break;
        }
    }
}

float MockRoasterProfile::resolved_start_c() const
{
    return config_.start_c;
}

float MockRoasterProfile::resolved_target_c() const
{
    return config_.target_c;
}

MockSample MockRoasterProfile::next(std::uint32_t elapsed_ms)
{
    if (!initialised_)
    {
        reset(config_);
    }

    if (config_.scenario == MockScenario::FullRoast)
    {
        // The keyframed roast is evaluated directly from elapsed time; the
        // generic rate limiter would distort the requested schedule.
        return full_roast_sample(elapsed_ms);
    }

    MockSample sample;
    if (!have_last_ms_)
    {
        have_last_ms_ = true;
        last_ms_ = elapsed_ms;
        fill_sample(current_c_, sample);
        return sample;
    }

    // Tolerate a caller whose clock went backwards (e.g. reset between runs).
    const std::uint32_t dt_ms = (elapsed_ms >= last_ms_) ? (elapsed_ms - last_ms_) : 0;
    last_ms_ = elapsed_ms;

    if (holding_)
    {
        if (config_.loop && (elapsed_ms - hold_start_ms_) >= HOLD_MS)
        {
            current_c_ = resolved_start_c();
            direction_ = (resolved_target_c() >= resolved_start_c()) ? 1 : -1;
            holding_ = false;
            hot_charge_reheating_ = false;
        }
        fill_sample(current_c_, sample);
        return sample;
    }

    float target = resolved_target_c();
    if (config_.scenario == MockScenario::HotCharge)
    {
        target = hot_charge_reheating_ ? resolved_target_c() : HOT_CHARGE_DROP_C;
    }
    else if (config_.scenario == MockScenario::LegacyRamp && direction_ < 0)
    {
        target = resolved_start_c();
    }

    const float step = config_.rate_c_per_s * static_cast<float>(dt_ms) / 1000.0f;
    current_c_ += static_cast<float>(direction_) * step;

    const bool reached = (direction_ > 0) ? (current_c_ >= target) : (current_c_ <= target);
    if (reached)
    {
        current_c_ = target;
        if (config_.scenario == MockScenario::HotCharge && !hot_charge_reheating_)
        {
            // Reached the drop temperature: start climbing to the roast target.
            hot_charge_reheating_ = true;
            direction_ = 1;
        }
        else if (config_.scenario == MockScenario::LegacyRamp && config_.loop)
        {
            // Ping-pong between start and target indefinitely.
            direction_ = -direction_;
        }
        else
        {
            holding_ = true;
            hold_start_ms_ = elapsed_ms;
        }
    }

    fill_sample(current_c_, sample);
    return sample;
}

MockSample MockRoasterProfile::full_roast_sample(std::uint32_t elapsed_ms) const
{
    const float t_s = static_cast<float>(elapsed_ms) / 1000.0f;
    const MockKeyframe &first = FULL_ROAST_KEYFRAMES[0];
    const MockKeyframe &last = FULL_ROAST_KEYFRAMES[FULL_ROAST_KEYFRAME_COUNT - 1];

    float temperature_c = first.temperature_c;
    float heat = first.heat;
    float fan = first.fan;

    if (t_s >= last.time_s)
    {
        temperature_c = last.temperature_c;
        heat = last.heat;
        fan = last.fan;
    }
    else if (t_s > first.time_s)
    {
        std::size_t index = 0;
        while (index + 1 < FULL_ROAST_KEYFRAME_COUNT && t_s > FULL_ROAST_KEYFRAMES[index + 1].time_s)
        {
            ++index;
        }
        const MockKeyframe &a = FULL_ROAST_KEYFRAMES[index];
        const MockKeyframe &b = FULL_ROAST_KEYFRAMES[index + 1];
        const float span = b.time_s - a.time_s;
        const float ratio = (span > 0.0f) ? (t_s - a.time_s) / span : 0.0f;
        temperature_c = a.temperature_c + ratio * (b.temperature_c - a.temperature_c);
        heat = a.heat + ratio * (b.heat - a.heat);
        fan = a.fan + ratio * (b.fan - a.fan);
    }

    MockSample sample;
    sample.temperature_c = temperature_c;
    sample.family = (temperature_c >= FAMILY_HANDOVER_C) ? RoasterFamily::High : RoasterFamily::Low;
    sample.temperature_raw = encode_raw(temperature_c, sample.family);
    sample.heat = static_cast<std::uint8_t>(clamp<long>(std::lround(heat), 0, 100));
    sample.fan = static_cast<std::uint8_t>(clamp<long>(std::lround(fan), 0, 100));

    // The final keyframe is the bean-drop/cooling hold.
    const bool cooling = t_s >= last.time_s;
    sample.state = cooling ? RoasterState::BeanCoolingHighTemp : RoasterState::Active;
    sample.mode = cooling ? 0x01 : 0x02;
    return sample;
}

void MockRoasterProfile::fill_sample(float temperature_c, MockSample &sample) const
{
    sample.temperature_c = temperature_c;
    sample.family = (temperature_c >= FAMILY_HANDOVER_C) ? RoasterFamily::High : RoasterFamily::Low;
    sample.temperature_raw = encode_raw(temperature_c, sample.family);

    const bool cooling = (config_.scenario == MockScenario::Drop) ||
                         (config_.scenario == MockScenario::HotCharge && !hot_charge_reheating_);
    if (cooling)
    {
        // Drop/cooling phase: heaters off, full fan, bean-cooling-high-temp.
        sample.state = RoasterState::BeanCoolingHighTemp;
        sample.mode = 0x01;
        sample.heat = 0;
        sample.fan = 100;
    }
    else
    {
        // Roast/heat phase.
        sample.state = RoasterState::Active;
        sample.mode = 0x02;
        sample.heat = 100;
        sample.fan = 20;
    }
}

std::uint16_t MockRoasterProfile::encode_raw(float temperature_c, RoasterFamily family)
{
    // Both curves are monotonically decreasing in raw over the usable span, so
    // a bisection finds the integer code whose decoded value is closest.
    std::uint16_t lo = 1;
    std::uint16_t hi = ADC_MAX - 1;
    const bool high = (family == RoasterFamily::High);
    while (lo < hi)
    {
        const std::uint16_t mid = static_cast<std::uint16_t>(lo + (hi - lo) / 2);
        const float decoded = high ? decode_high_c(mid) : decode_low_c(mid);
        if (decoded > temperature_c)
        {
            lo = static_cast<std::uint16_t>(mid + 1);
        }
        else
        {
            hi = mid;
        }
    }
    return clamp<std::uint16_t>(lo, 1, ADC_MAX - 1);
}

float MockRoasterProfile::decode_low_c(std::uint16_t raw)
{
    const float x = log_ratio(raw);
    return LOW_A + LOW_B * x + LOW_C * (x * x * x);
}

float MockRoasterProfile::decode_high_c(std::uint16_t raw)
{
    const float arg = clamp(HIGH_SLOPE * static_cast<float>(raw) - HIGH_OFFSET, -1.0f, 1.0f);
    return -HIGH_GAIN * std::asin(arg) + HIGH_INTERCEPT;
}

bool MockRoasterProfile::self_check(const MockSample &sample, float tolerance_c) const
{
    const float decoded = (sample.family == RoasterFamily::High) ? decode_high_c(sample.temperature_raw)
                                                                 : decode_low_c(sample.temperature_raw);
    return std::fabs(decoded - sample.temperature_c) <= tolerance_c;
}

} // namespace cubean
