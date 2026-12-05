/*
 * PID temperature controller for the Cubean roaster.
 *
 * Self-contained, header/implementation-only C++17 (no ESP-IDF headers), so the
 * algorithm can be unit-tested on the host. The behaviour mirrors the Arduino
 * PID_v1 controller used by the reference firmware
 * (SkywalkerRoasterLab/Cubean/src/main.cpp):
 *
 *   - manual/automatic mode, automatic only computes on the sample interval;
 *   - proportional action on the measurement (P_ON_M, the reference default) or
 *     on the error (P_ON_E);
 *   - direct (heating) and reverse action;
 *   - output limits and a clamped integral term (anti-windup);
 *   - manual -> automatic transitions are made bumpless by seeding the integral
 *     term with the heat value that is currently applied (seed()).
 *
 * PID_v1 quirk preserved: with P_ON_M the Ki/Kd gains are used per sample
 * without the sample-time scaling that P_ON_E applies. The defaults use a 1 s
 * sample time, where both interpretations coincide.
 *
 * The class is internally synchronised: commands arrive from the BLE command
 * task while compute() runs on the PID task.
 */
#pragma once

#include <cstdint>
#include <mutex>

#include "cubean_pid_config.hpp"

namespace cubean
{

/* Automatic: the loop drives the heater. Manual: the loop is inert. */
enum class PidMode
{
    Manual,
    Automatic,
};

/* Proportional-on-error (P_ON_E) or proportional-on-measurement (P_ON_M). */
enum class PidProportional
{
    OnError,
    OnMeasurement,
};

/* Direct action for a heater plant (more output -> higher temperature). */
enum class PidDirection
{
    Direct,
    Reverse,
};

struct PidConfig
{
    double kp = CUBEAN_PID_KP;
    double ki = CUBEAN_PID_KI;
    double kd = CUBEAN_PID_KD;
    PidProportional proportional = PidProportional::OnMeasurement;
    PidDirection direction = PidDirection::Direct;
    std::uint32_t sample_time_ms = CUBEAN_PID_SAMPLE_MS;
    double output_min = CUBEAN_PID_OUTPUT_MIN;
    double output_max = CUBEAN_PID_OUTPUT_MAX;
    double integral_limit = CUBEAN_PID_INTEGRAL_LIMIT;
    double setpoint_min = CUBEAN_PID_SETPOINT_MIN;
    double setpoint_max = CUBEAN_PID_SETPOINT_MAX;
};

/* Per-sample breakdown of the last computation, for logging and tests. */
struct PidTerms
{
    double error = 0.0;  // setpoint - input
    double p = 0.0;      // proportional contribution (P_ON_E only)
    double i = 0.0;      // integral contribution this sample
    double d = 0.0;      // derivative contribution this sample
    double output = 0.0; // clamped output actually applied
};

class PidController
{
  public:
    explicit PidController(const PidConfig &config = PidConfig{});

    // Gains. Negative values are ignored, as in PID_v1.
    void set_tunings(double kp, double ki, double kd);

    // Re-derives the internal (scaled) gains after a configuration change.
    void set_proportional(PidProportional proportional);
    void set_direction(PidDirection direction);

    // Sample interval in milliseconds. 0 is ignored; returns false then.
    bool set_sample_time(std::uint32_t sample_time_ms);

    // Output limits in percent. The integral term is re-clamped.
    void set_output_limits(double output_min, double output_max);

    // Setpoint in degrees Celsius. Rejected (false) outside
    // [setpoint_min, setpoint_max]; the previous setpoint is kept.
    bool set_setpoint(double setpoint);
    double setpoint() const;

    void set_mode(PidMode mode);
    PidMode mode() const;
    bool enabled() const; // true in PidMode::Automatic

    /*
     * Bumpless hand-over. Records the applied output and current measurement so
     * the first automatic output equals `output` (PID_v1 Initialize()).
     */
    void seed(double input, double output);

    // Forget the integral history and the sample clock (e.g. roast restart).
    void reset();

    /*
     * One control update. Returns false when the controller is in manual mode
     * or the sample interval has not elapsed; `output` is only written when the
     * return value is true (clamped to [output_min, output_max]).
     */
    bool compute(double input, std::uint32_t now_ms, double &output);

    double output() const;
    PidTerms terms() const;
    PidConfig config() const;

  private:
    void apply_tunings_locked();
    void clamp_output_sum_locked();

    mutable std::mutex mutex_;
    PidConfig config_;
    double kp_ = 0.0; // sign-adjusted, sample-scaled (PID_v1 kp/ki/kd)
    double ki_ = 0.0;
    double kd_ = 0.0;
    double setpoint_ = 0.0;
    double output_sum_ = 0.0;
    double output_ = 0.0;
    double last_input_ = 0.0;
    std::uint32_t last_time_ms_ = 0;
    bool have_last_time_ = false;
    PidMode mode_ = PidMode::Manual;
    PidTerms terms_{};
};

/*
 * Plant interfaces used by PidLoop. Declared here (not in the FreeRTOS task
 * header) so the bridge can implement them without depending on the loop.
 */
class ITemperatureSource
{
  public:
    virtual ~ITemperatureSource() = default;

    // Latest bean temperature in degrees Celsius. Returns false when no fresh
    // reading is available.
    virtual bool read_celsius(float &out) = 0;
};

class IHeatSink
{
  public:
    virtual ~IHeatSink() = default;

    // Apply heater power, 0..100 %.
    virtual void set_heat_percent(std::uint8_t percent) = 0;

    // Heater power currently applied, for bumpless manual -> automatic.
    virtual std::uint8_t heat_percent() const = 0;
};

} // namespace cubean
