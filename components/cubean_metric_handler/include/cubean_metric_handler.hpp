/*
 * Converts Cubean roaster wire frame objects to/from user-facing metric structs.
 *
 * Framing (header, markers, checksum) stays inside the cubean_uart_interface
 * frame classes and is not exposed here.
 */
#pragma once

#include <cstdint>

#include "cubean_frames.hpp"
#include "cubean_metrics.hpp"

namespace cubean
{

class MetricHandler
{
  public:
    explicit MetricHandler(TemperatureCurve curve = TemperatureCurve::Auto);

    /*
     * Wire -> user: decode temperature_raw into bean_temp_c (degrees Celsius).
     *
     * now_ms is the caller's monotonic millisecond clock. It drives the auto
     * family debounce/cooldown (reference: 2 samples and 1.5 s), the 4 C/s rate
     * limit and the EMA smoothing. 200 ms roaster frames match the reference
     * cadence; a slower poll simply widens the allowed per-sample step.
     */
    RoasterMetrics to_metrics(const RoasterToControllerFrame &frame, std::uint32_t now_ms);

    // User -> wire: clamp the engineering values and pack family|state.
    static ControllerToRoasterFrame to_frame(const RoasterCommand &command);

    // Inverse of to_frame(), for tests and for echoing the commanded state.
    static RoasterCommand to_command(const ControllerToRoasterFrame &frame);

    // Forget the auto family-selection history (e.g. when a roast restarts).
    void reset_temperature_curve();

    /*
     * Select the curve used to decode the raw reading. Auto keeps the
     * automatic selection; Low/High force one family (e.g. the curve button
     * forces HIGH when the roaster is already in the upper range). Changing the
     * curve resets the history so the new selection applies to the next frame.
     */
    void set_temperature_curve(TemperatureCurve curve);
    TemperatureCurve temperature_curve() const;

    /*
     * Factory-panel override (monitor-only tap). The panel's family|state byte
     * is authoritative while it is fresh; the bridge applies the 2 s TTL and
     * calls clear_panel_family() when it expires. Passing Unknown keeps the
     * "panel present" state and uses the reference's closest-to-80 C fallback.
     */
    void set_panel_family(TemperatureFamily family);
    void clear_panel_family();
    bool have_panel_family() const;

  private:
    struct Decoded
    {
        float temp_c = 0.0f;
        TemperatureFamily family = TemperatureFamily::Unknown;
        TemperatureSource source = TemperatureSource::Auto;
    };

    Decoded decode(std::uint16_t raw, std::uint32_t now_ms);

    // Reference auto selection: 78/80 C thresholds, continuity in the boundary
    // band, 2-sample debounce and a 1.5 s cooldown between switches.
    TemperatureFamily select_auto_family(float low_c, float high_c, std::uint32_t now_ms);

    // Reference auto output shaping: 4 C/s rate limit, EMA 0.3, -10..300 C.
    float apply_auto_smoothing(float target_c, std::uint32_t now_ms);

    TemperatureCurve curve_;

    // Panel override (authoritative while the bridge keeps it fresh).
    bool have_panel_family_ = false;
    TemperatureFamily panel_family_ = TemperatureFamily::Unknown;

    // Last accepted reading, used for continuity and plausibility.
    bool have_previous_temp_ = false;
    float previous_temp_c_ = 0.0f;
    TemperatureFamily selected_family_ = TemperatureFamily::Low;
    TemperatureSource selected_source_ = TemperatureSource::Auto;

    // Deferred family switching in auto mode.
    TemperatureFamily pending_family_ = TemperatureFamily::Low;
    std::uint8_t pending_count_ = 0;
    bool have_last_switch_ = false;
    std::uint32_t last_switch_ms_ = 0;

    // Rate-limit clock (auto mode).
    bool have_last_sample_ = false;
    std::uint32_t last_sample_ms_ = 0;
};

} // namespace cubean
