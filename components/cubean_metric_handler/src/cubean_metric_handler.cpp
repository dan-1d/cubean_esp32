/*
 * Struct <-> struct marshalling and temperature-curve decoding for the Cubean
 * roaster metric handler.
 *
 * The temperature curves mirror decodeCubeanTemp() in the reference firmware
 * (SkywalkerRoasterLab/Cubean/src/main.cpp); only the deterministic part of the
 * family auto-selection is ported (78/80 C hysteresis plus the "smaller jump
 * wins" rule) - no clock-based debounce, rate limit or smoothing.
 */
#include "cubean_metric_handler.hpp"

#include <cmath>

namespace cubean
{
namespace
{

// 12-bit ADC full scale (ADC_MAX in the reference firmware).
constexpr std::uint16_t ADC_MAX = 4095;

// Family hand-off band: below T_LOW the LOW curve is used, above T_HIGH the
// HIGH curve is; the margin widens the band to avoid flapping at the boundary.
constexpr float T_LOW_C = 78.0f;
constexpr float T_HIGH_C = 80.0f;
constexpr float HYSTERESIS_MARGIN_C = 2.0f;

// Plausible bean-temperature range (reference firmware clamps to -10..300 C).
constexpr float TEMP_MIN_C = -10.0f;
constexpr float TEMP_MAX_C = 300.0f;

// Reported before a usable reading arrives (reference firmware uses 25 C).
constexpr float DEFAULT_TEMP_C = 25.0f;

// LOW-family curve (roaster below ~80 C): y = a + b*x + c*x^3 with
// x = ln(raw / (ADC_MAX - raw)).
constexpr float LOW_A = 74.49f;
constexpr float LOW_B = -24.65f;
constexpr float LOW_C = -0.24f;

// HIGH-family curve (roaster above ~80 C): y = -gain*asin(slope*raw - offset)
// + intercept, with the asin argument clamped to [-1, 1].
constexpr float HIGH_SLOPE = 0.00063224f;
constexpr float HIGH_OFFSET = 1.4507f;
constexpr float HIGH_GAIN = 66.198f;
constexpr float HIGH_INTERCEPT = 162.93f;

template <typename T> T clamp(T value, T low, T high)
{
    return value < low ? low : (value > high ? high : value);
}

float low_curve_c(std::uint16_t raw)
{
    const float x = std::log(static_cast<float>(raw) / static_cast<float>(ADC_MAX - raw));
    return LOW_A + LOW_B * x + LOW_C * (x * x * x);
}

float high_curve_c(std::uint16_t raw)
{
    const float arg = clamp(HIGH_SLOPE * static_cast<float>(raw) - HIGH_OFFSET, -1.0f, 1.0f);
    return -HIGH_GAIN * std::asin(arg) + HIGH_INTERCEPT;
}

} // namespace

MetricHandler::MetricHandler(TemperatureCurve curve) : curve_(curve)
{
}

void MetricHandler::reset_temperature_curve()
{
    have_previous_temp_ = false;
    previous_temp_c_ = 0.0f;
    selected_family_ = RoasterFamily::Low;
}

RoasterFamily MetricHandler::select_family(float low_c, float high_c)
{
    if (!have_previous_temp_)
    {
        // First sample: start on the LOW curve, as the reference firmware does.
        selected_family_ = RoasterFamily::Low;
        return selected_family_;
    }

    const float previous = previous_temp_c_;
    if (previous <= T_LOW_C - HYSTERESIS_MARGIN_C)
    {
        selected_family_ = RoasterFamily::Low;
    }
    else if (previous >= T_HIGH_C + HYSTERESIS_MARGIN_C)
    {
        selected_family_ = RoasterFamily::High;
    }
    else
    {
        // Inside the hand-off band: keep whichever curve moves the reading least.
        const float jump_low = std::fabs(low_c - previous);
        const float jump_high = std::fabs(high_c - previous);
        selected_family_ = jump_high < jump_low ? RoasterFamily::High : RoasterFamily::Low;
    }
    return selected_family_;
}

float MetricHandler::decode_temperature(std::uint16_t raw)
{
    // Reject readings outside the usable ADC span. The frame parser clamps to
    // 1..4094 already; this also guards directly constructed frames.
    if (raw == 0 || raw >= ADC_MAX)
    {
        return have_previous_temp_ ? previous_temp_c_ : DEFAULT_TEMP_C;
    }

    const float low_c = low_curve_c(raw);
    const float high_c = high_curve_c(raw);

    RoasterFamily family = selected_family_;
    switch (curve_)
    {
    case TemperatureCurve::Low:
        family = RoasterFamily::Low;
        break;
    case TemperatureCurve::High:
        family = RoasterFamily::High;
        break;
    case TemperatureCurve::Auto:
    default:
        family = select_family(low_c, high_c);
        break;
    }

    float temp_c = family == RoasterFamily::High ? high_c : low_c;
    temp_c = clamp(temp_c, TEMP_MIN_C, TEMP_MAX_C);

    have_previous_temp_ = true;
    previous_temp_c_ = temp_c;
    return temp_c;
}

RoasterMetrics MetricHandler::to_metrics(const RoasterToControllerFrame &frame)
{
    RoasterMetrics metrics;
    metrics.bean_temp_c = decode_temperature(frame.temperature_raw);
    return metrics;
}

ControllerToRoasterFrame MetricHandler::to_frame(const RoasterCommand &command)
{
    ControllerToRoasterFrame frame;
    frame.filter = clamp<std::uint8_t>(command.filter, FILTER_MIN, FILTER_MAX);
    frame.heat = clamp<std::uint8_t>(command.heat_percentage, 0, HEAT_FAN_MAX);
    frame.fan = clamp<std::uint8_t>(command.fan_speed_percentage, 0, HEAT_FAN_MAX);
    frame.mode = command.mode;
    frame.family = command.family_state.family;
    frame.state = command.family_state.state;
    return frame;
}

RoasterCommand MetricHandler::to_command(const ControllerToRoasterFrame &frame)
{
    RoasterCommand command;
    command.filter = frame.filter;
    command.heat_percentage = frame.heat;
    command.fan_speed_percentage = frame.fan;
    command.mode = frame.mode;
    command.family_state.family = frame.family;
    command.family_state.state = frame.state;
    return command;
}

} // namespace cubean
