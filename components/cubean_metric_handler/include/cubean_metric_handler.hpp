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

    // Wire -> user: decode temperature_raw into bean_temp_c (degrees Celsius).
    RoasterMetrics to_metrics(const RoasterToControllerFrame &frame);

    // User -> wire: clamp the engineering values and pack family|state.
    static ControllerToRoasterFrame to_frame(const RoasterCommand &command);

    // Inverse of to_frame(), for tests and for echoing the commanded state.
    static RoasterCommand to_command(const ControllerToRoasterFrame &frame);

    // Forget the auto family-selection history (e.g. when a roast restarts).
    void reset_temperature_curve();

    /*
     * Select the curve used to decode the raw reading. Auto keeps the
     * continuity-based selection; Low/High force one family (e.g. the curve
     * button forces HIGH when the roaster is already in the upper range).
     * Changing the curve resets the continuity history so the new selection
     * applies to the very next frame.
     */
    void set_temperature_curve(TemperatureCurve curve);
    TemperatureCurve temperature_curve() const;

  private:
    // Decode one raw 12-bit ADC code into degrees Celsius.
    float decode_temperature(std::uint16_t raw);

    // Pick the curve inside the 78/80 C hand-off band (Auto mode only).
    RoasterFamily select_family(float low_c, float high_c);

    TemperatureCurve curve_;
    bool have_previous_temp_ = false;
    float previous_temp_c_ = 0.0f;
    RoasterFamily selected_family_ = RoasterFamily::Low;
};

} // namespace cubean
