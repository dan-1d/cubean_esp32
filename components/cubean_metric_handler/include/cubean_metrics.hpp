/*
 * User-facing data types for the Cubean roaster metric handler.
 *
 * These structs carry engineering values ("friendly" units) so application and
 * UI code never deals with the wire protocol (checksum, markers, raw ADC
 * codes). Conversion to/from the UART frame structs lives in
 * cubean_metric_handler.hpp.
 */
#pragma once

#include <cstdint>

#include "cubean_protocol.hpp"

namespace cubean
{

/*
 * Temperature-curve family actually used to decode one reading.
 *
 * The reference firmware recognises four family nibbles: 0x00/0x20/0x60 are
 * LOW (below ~80 C) and 0x30/0x70 are HIGH (above ~80 C). Unknown means a
 * panel byte whose high nibble is none of those; the handler then falls back to
 * the closest-to-80 C curve, exactly like the reference.
 */
enum class TemperatureFamily : std::uint8_t
{
    Unknown = 0,
    Low = 1,
    High = 2,
};

// Where the family used for this reading came from.
enum class TemperatureSource : std::uint8_t
{
    Auto,   // automatic (reference: 78/80 C hysteresis + debounce/continuity)
    Panel,  // factory panel's family|state byte (monitor-only tap)
    Forced, // runtime override (BOOT/"B" button or configured curve)
};

/*
 * Temperature-curve family paired with the roaster state.
 *
 * Corresponds to the wire's packed family|state byte; the nibble packing is
 * hidden inside cubean_metric_handler.cpp.
 */
struct FamilyState
{
    RoasterFamily family = RoasterFamily::Low;
    RoasterState state = RoasterState::Active;
};

/*
 * Roaster -> Controller data, converted to engineering units.
 *
 * bean_temp_c is the bean temperature in degrees Celsius, decoded from the
 * frame's raw 12-bit ADC code with the LOW/HIGH family curve. Further roaster
 * measurements (e.g. exhaust temperature, fan speed) are added here as they
 * become available.
 */
struct RoasterMetrics
{
    float bean_temp_c = 0.0f;                              // bean temperature, degrees Celsius
    TemperatureFamily family = TemperatureFamily::Unknown; // family that produced it
    TemperatureSource source = TemperatureSource::Auto;    // where the family came from
};

/*
 * Controller -> Roaster command, expressed in engineering units.
 *
 * heat_percentage and fan_speed_percentage are 0..100 %; filter is the air
 * filter level 1..5; mode is the drum/mode code (0x00 stopped, 0x02 running);
 * family_state carries the temperature family and roaster state as one field.
 */
struct RoasterCommand
{
    std::uint8_t filter = 5;               // air-filter level, 1..5
    std::uint8_t heat_percentage = 0;      // heater power, 0..100 %
    std::uint8_t fan_speed_percentage = 0; // fan speed, 0..100 %
    std::uint8_t mode = 0x02;              // drum/mode code: 0x00 stopped, 0x02 running
    FamilyState family_state{};            // temperature family + roaster state
};

/*
 * Temperature-curve selection used when decoding the raw roaster reading.
 */
enum class TemperatureCurve
{
    Auto, // pick LOW/HIGH from the reading with 78/80 C hysteresis
    Low,  // force the LOW-family curve (roaster below ~80 C)
    High, // force the HIGH-family curve (roaster above ~80 C)
};

// Classify a family|state byte (panel frame [7] or control frame [7]).
TemperatureFamily classify_temperature_family(std::uint8_t family_state);

/*
 * Consumer of a runtime temperature-curve override.
 *
 * Implemented by the TC4 bridge (it owns the MetricHandler) and driven by the
 * curve button. Kept here, next to TemperatureCurve, so the button component
 * and the bridge share the type without depending on each other.
 */
class ITemperatureCurveSink
{
  public:
    virtual ~ITemperatureCurveSink() = default;

    // Force the LOW/HIGH curve, or return to automatic selection (Auto).
    virtual void set_temperature_curve(TemperatureCurve curve) = 0;
};

} // namespace cubean
