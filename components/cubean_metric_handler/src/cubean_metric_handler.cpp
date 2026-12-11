/*
 * Struct <-> struct marshalling and temperature-curve decoding for the Cubean
 * roaster metric handler.
 *
 * The decoder mirrors the reference firmware
 * (SkywalkerRoasterLab/Cubean/src/main.cpp) and its "three-formula system":
 *
 *   LOW  family (below ~80 C):  y = 74.49 - 24.65*x - 0.24*x^3
 *   HIGH family (above ~80 C):  y = -66.198*asin(0.00063224*raw - 1.4507) + 162.93
 *   HIGH poly3 (panel byte with an unrecognised family nibble):
 *                              y = 171.917 - 38.975*x + 0.536*x^3
 *   with x = ln(raw / (ADC_MAX - raw)).
 *
 * The probe exposes two ADC ranges that meet around ~80 C but at very different
 * raw codes: a raw code can mean ~8 C on LOW and ~80 C on HIGH, so a lone
 * sample cannot always tell which range produced it. The reference resolves
 * this with the factory panel's family nibble (authoritative while fresh) and,
 * without a panel, an auto selector with 78/80 C thresholds, continuity in the
 * boundary band, a two-sample debounce, a 1.5 s cooldown, a 4 C/s rate limit
 * and light EMA smoothing. A 50 C plausibility guard rejects decode glitches.
 *
 * Two additions beyond the reference, both purely from the documented curves:
 *   - raw codes that only one range can produce (>= 3820 -> LOW, <= 1800 ->
 *     HIGH) lock the family on the first sample;
 *   - the panel family stays authoritative only while the bridge keeps it fresh
 *     (the reference's 2 s TTL), then decoding returns to auto.
 */
#include "cubean_metric_handler.hpp"

#include <cmath>

namespace cubean
{
namespace
{

// 12-bit ADC full scale (ADC_MAX in the reference firmware).
constexpr std::uint16_t ADC_MAX = 4095;

// Reference auto-selection thresholds and hysteresis.
constexpr float T_LOW_C = 78.0f;
constexpr float T_HIGH_C = 80.0f;
constexpr float FAMILY_MARGIN_C = 2.0f;

// Reference debounce/cooldown between family switches.
constexpr std::uint8_t FAMILY_SWITCH_SAMPLES = 2;
constexpr std::uint32_t FAMILY_SWITCH_COOLDOWN_MS = 1500;

// Reference output shaping in auto mode.
constexpr float RATE_LIMIT_C_PER_S = 4.0f;
constexpr float EMA_ALPHA = 0.30f;
constexpr float PLAUSIBLE_JUMP_C = 50.0f;

// Plausible bean-temperature range (reference firmware clamps to -10..300 C).
constexpr float TEMP_MIN_C = -10.0f;
constexpr float TEMP_MAX_C = 300.0f;

// Reported before a usable reading arrives (reference firmware uses 25 C).
constexpr float DEFAULT_TEMP_C = 25.0f;

// Range-exclusive raw codes. The HIGH range spans ~78..300 C (raw ~3811..713),
// so a code above ~3820 can only come from the LOW range; LOW would decode
// >= 80 C below ~1820, but the device switches to HIGH at 80 C, so very low
// codes are HIGH.
constexpr std::uint16_t LOW_ONLY_MIN_RAW = 3820;
constexpr std::uint16_t HIGH_ONLY_MAX_RAW = 1800;

// LOW-family curve (roaster below ~80 C): y = a + b*x + c*x^3.
constexpr float LOW_A = 74.49f;
constexpr float LOW_B = -24.65f;
constexpr float LOW_C = -0.24f;

// HIGH-family curve (roaster above ~80 C): y = -gain*asin(slope*raw - offset)
// + intercept, with the asin argument clamped to [-1, 1].
constexpr float HIGH_SLOPE = 0.00063224f;
constexpr float HIGH_OFFSET = 1.4507f;
constexpr float HIGH_GAIN = 66.198f;
constexpr float HIGH_INTERCEPT = 162.93f;

// HIGH-family poly3, used only for the reference's unrecognised-panel fallback.
constexpr float HIGH_POLY_A = 171.917f;
constexpr float HIGH_POLY_B = -38.975f;
constexpr float HIGH_POLY_C = 0.536f;

template <typename T> T clamp(T value, T low, T high)
{
    return value < low ? low : (value > high ? high : value);
}

float log_ratio(std::uint16_t raw)
{
    const float clamped = static_cast<float>(clamp<std::uint16_t>(raw, 1, ADC_MAX - 1));
    return std::log(clamped / (static_cast<float>(ADC_MAX) - clamped));
}

float low_curve_c(std::uint16_t raw)
{
    const float x = log_ratio(raw);
    return LOW_A + LOW_B * x + LOW_C * (x * x * x);
}

float high_asin_c(std::uint16_t raw)
{
    const float arg = clamp(HIGH_SLOPE * static_cast<float>(raw) - HIGH_OFFSET, -1.0f, 1.0f);
    return -HIGH_GAIN * std::asin(arg) + HIGH_INTERCEPT;
}

float high_poly3_c(std::uint16_t raw)
{
    const float x = log_ratio(raw);
    return HIGH_POLY_A + HIGH_POLY_B * x + HIGH_POLY_C * (x * x * x);
}

} // namespace

TemperatureFamily classify_temperature_family(std::uint8_t family_state)
{
    switch (family_state & 0xF0)
    {
    case 0x00:
    case 0x20:
    case 0x60:
        return TemperatureFamily::Low;
    case 0x30:
    case 0x70:
        return TemperatureFamily::High;
    default:
        return TemperatureFamily::Unknown;
    }
}

MetricHandler::MetricHandler(TemperatureCurve curve) : curve_(curve)
{
}

void MetricHandler::reset_temperature_curve()
{
    have_previous_temp_ = false;
    previous_temp_c_ = 0.0f;
    selected_family_ = TemperatureFamily::Low;
    selected_source_ = TemperatureSource::Auto;
    pending_family_ = TemperatureFamily::Low;
    pending_count_ = 0;
    have_last_switch_ = false;
    last_switch_ms_ = 0;
    have_last_sample_ = false;
    last_sample_ms_ = 0;
}

void MetricHandler::set_temperature_curve(TemperatureCurve curve)
{
    if (curve_ == curve)
    {
        return;
    }
    curve_ = curve;
    // The history belongs to the old curve/source; drop it so a forced
    // LOW/HIGH (or a return to Auto) applies to the very next frame.
    reset_temperature_curve();
}

TemperatureCurve MetricHandler::temperature_curve() const
{
    return curve_;
}

void MetricHandler::set_panel_family(TemperatureFamily family)
{
    if (!have_panel_family_ || panel_family_ != family)
    {
        have_panel_family_ = true;
        panel_family_ = family;
        pending_count_ = 0;
    }
}

void MetricHandler::clear_panel_family()
{
    if (have_panel_family_)
    {
        have_panel_family_ = false;
        panel_family_ = TemperatureFamily::Unknown;
        pending_count_ = 0;
    }
}

bool MetricHandler::have_panel_family() const
{
    return have_panel_family_;
}

TemperatureFamily MetricHandler::select_auto_family(float low_c, float high_c, std::uint32_t now_ms)
{
    TemperatureFamily prefer = selected_family_;
    if (previous_temp_c_ <= (T_LOW_C - FAMILY_MARGIN_C))
    {
        prefer = TemperatureFamily::Low;
    }
    else if (previous_temp_c_ >= (T_HIGH_C + FAMILY_MARGIN_C))
    {
        prefer = TemperatureFamily::High;
    }
    else
    {
        // Boundary band: the curve that causes the smaller jump wins.
        const float jump_low = std::fabs(low_c - previous_temp_c_);
        const float jump_high = std::fabs(high_c - previous_temp_c_);
        prefer = (jump_high < jump_low) ? TemperatureFamily::High : TemperatureFamily::Low;
    }

    if (prefer != selected_family_)
    {
        if (pending_family_ != prefer)
        {
            pending_family_ = prefer;
            pending_count_ = 1;
        }
        else if (pending_count_ < FAMILY_SWITCH_SAMPLES)
        {
            ++pending_count_;
        }

        const bool cooldown_over = !have_last_switch_ || (now_ms - last_switch_ms_) >= FAMILY_SWITCH_COOLDOWN_MS;
        if (pending_count_ >= FAMILY_SWITCH_SAMPLES && cooldown_over)
        {
            selected_family_ = prefer;
            last_switch_ms_ = now_ms;
            have_last_switch_ = true;
            pending_count_ = 0;
        }
    }
    else
    {
        pending_count_ = 0;
    }

    return selected_family_;
}

float MetricHandler::apply_auto_smoothing(float target_c, std::uint32_t now_ms)
{
    // First auto sample has no previous value to limit against (the caller
    // handles that path), so a large step is allowed here.
    float max_step = 999.0f;
    if (have_last_sample_)
    {
        const std::uint32_t dt_ms = now_ms - last_sample_ms_;
        max_step = RATE_LIMIT_C_PER_S * static_cast<float>(dt_ms) / 1000.0f;
    }

    float shaped = target_c;
    const float delta = shaped - previous_temp_c_;
    if (delta > max_step)
    {
        shaped = previous_temp_c_ + max_step;
    }
    else if (delta < -max_step)
    {
        shaped = previous_temp_c_ - max_step;
    }

    // Light EMA smoothing, as in the reference.
    shaped = previous_temp_c_ + EMA_ALPHA * (shaped - previous_temp_c_);
    return clamp(shaped, TEMP_MIN_C, TEMP_MAX_C);
}

MetricHandler::Decoded MetricHandler::decode(std::uint16_t raw, std::uint32_t now_ms)
{
    // Reject readings outside the usable ADC span. The frame parser clamps to
    // 1..4094 already; this also guards directly constructed frames.
    if (raw == 0 || raw >= ADC_MAX)
    {
        return {have_previous_temp_ ? previous_temp_c_ : DEFAULT_TEMP_C, selected_family_, selected_source_};
    }

    const float low_c = low_curve_c(raw);
    const float high_c = high_asin_c(raw);
    const float high_poly_c = high_poly3_c(raw);

    TemperatureFamily family = TemperatureFamily::Low;
    TemperatureSource source = TemperatureSource::Auto;
    float target_c = low_c;

    if (curve_ == TemperatureCurve::Low)
    {
        family = TemperatureFamily::Low;
        source = TemperatureSource::Forced;
        target_c = low_c;
    }
    else if (curve_ == TemperatureCurve::High)
    {
        family = TemperatureFamily::High;
        source = TemperatureSource::Forced;
        target_c = high_c;
    }
    else if (have_panel_family_)
    {
        // The factory panel's family nibble is authoritative (monitor mode).
        source = TemperatureSource::Panel;
        if (panel_family_ == TemperatureFamily::High)
        {
            family = TemperatureFamily::High;
            target_c = high_c;
        }
        else if (panel_family_ == TemperatureFamily::Low)
        {
            family = TemperatureFamily::Low;
            target_c = low_c;
        }
        else
        {
            // Reference fallback for an unrecognised nibble: LOW poly3 vs HIGH
            // poly3, whichever decoded value is closer to 80 C.
            if (std::fabs(low_c - 80.0f) < std::fabs(high_poly_c - 80.0f))
            {
                family = TemperatureFamily::Low;
                target_c = low_c;
            }
            else
            {
                family = TemperatureFamily::High;
                target_c = high_poly_c;
            }
        }
    }
    else
    {
        // Automatic selection (no panel, no override).
        source = TemperatureSource::Auto;
        if (!have_previous_temp_)
        {
            // Range-exclusive domain guard, then the reference's LOW default.
            if (raw >= LOW_ONLY_MIN_RAW)
            {
                family = TemperatureFamily::Low;
            }
            else if (raw <= HIGH_ONLY_MAX_RAW)
            {
                family = TemperatureFamily::High;
            }
            else
            {
                family = TemperatureFamily::Low;
            }

            target_c = clamp(family == TemperatureFamily::High ? high_c : low_c, TEMP_MIN_C, TEMP_MAX_C);
            have_previous_temp_ = true;
            previous_temp_c_ = target_c;
            selected_family_ = family;
            selected_source_ = source;
            last_sample_ms_ = now_ms;
            have_last_sample_ = true;
            return {target_c, family, source};
        }

        const TemperatureFamily previous_family = selected_family_;
        family = select_auto_family(low_c, high_c, now_ms);
        const bool family_changed = family != previous_family;
        target_c = family == TemperatureFamily::High ? high_c : low_c;

        const float shaped = apply_auto_smoothing(target_c, now_ms);
        last_sample_ms_ = now_ms;
        have_last_sample_ = true;

        // The reference rejects a decoded jump >= 50 C. Auto smoothing already
        // keeps steps tiny; the guard is a last line of defence.
        if (!family_changed && std::fabs(shaped - previous_temp_c_) >= PLAUSIBLE_JUMP_C)
        {
            return {previous_temp_c_, selected_family_, selected_source_};
        }

        previous_temp_c_ = shaped;
        selected_family_ = family;
        selected_source_ = source;
        return {shaped, family, source};
    }

    // Forced curve or panel family: direct curve value, as in the reference's
    // panel path (no auto smoothing). A family change may legitimately jump
    // (e.g. the panel appearing while auto was on the wrong curve).
    target_c = clamp(target_c, TEMP_MIN_C, TEMP_MAX_C);
    last_sample_ms_ = now_ms;
    have_last_sample_ = true;

    const bool family_changed = !have_previous_temp_ || family != selected_family_;
    if (have_previous_temp_ && !family_changed && std::fabs(target_c - previous_temp_c_) >= PLAUSIBLE_JUMP_C)
    {
        return {previous_temp_c_, selected_family_, selected_source_};
    }

    previous_temp_c_ = target_c;
    selected_family_ = family;
    selected_source_ = source;
    have_previous_temp_ = true;
    return {target_c, family, source};
}

RoasterMetrics MetricHandler::to_metrics(const RoasterToControllerFrame &frame, std::uint32_t now_ms)
{
    const Decoded decoded = decode(frame.temperature_raw, now_ms);
    RoasterMetrics metrics;
    metrics.bean_temp_c = decoded.temp_c;
    metrics.family = decoded.family;
    metrics.source = decoded.source;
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
