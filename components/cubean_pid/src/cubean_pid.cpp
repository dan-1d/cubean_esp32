/*
 * PID controller implementation (PID_v1-compatible behaviour).
 */
#include "cubean_pid.hpp"

#include <algorithm>

namespace cubean
{
namespace
{

double clamp_value(double value, double low, double high)
{
    if (value > high)
    {
        return high;
    }
    if (value < low)
    {
        return low;
    }
    return value;
}

} // namespace

PidController::PidController(const PidConfig &config) : config_(config)
{
    if (config_.sample_time_ms == 0)
    {
        config_.sample_time_ms = 1;
    }
    if (config_.integral_limit < 0.0)
    {
        config_.integral_limit = -config_.integral_limit;
    }
    apply_tunings_locked();
}

void PidController::set_tunings(double kp, double ki, double kd)
{
    if (kp < 0.0 || ki < 0.0 || kd < 0.0)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    config_.kp = kp;
    config_.ki = ki;
    config_.kd = kd;
    apply_tunings_locked();
}

void PidController::set_proportional(PidProportional proportional)
{
    std::lock_guard<std::mutex> lock(mutex_);
    config_.proportional = proportional;
    apply_tunings_locked();
}

void PidController::set_direction(PidDirection direction)
{
    std::lock_guard<std::mutex> lock(mutex_);
    config_.direction = direction;
    apply_tunings_locked();
}

bool PidController::set_sample_time(std::uint32_t sample_time_ms)
{
    if (sample_time_ms == 0)
    {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    config_.sample_time_ms = sample_time_ms;
    apply_tunings_locked();
    return true;
}

void PidController::set_output_limits(double output_min, double output_max)
{
    if (output_min >= output_max)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    config_.output_min = output_min;
    config_.output_max = output_max;
    output_ = clamp_value(output_, config_.output_min, config_.output_max);
    clamp_output_sum_locked();
}

bool PidController::set_setpoint(double setpoint)
{
    if (setpoint < config_.setpoint_min || setpoint > config_.setpoint_max)
    {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    setpoint_ = setpoint;
    return true;
}

double PidController::setpoint() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return setpoint_;
}

void PidController::set_mode(PidMode mode)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (mode == mode_)
    {
        return;
    }

    mode_ = mode;
    if (mode_ == PidMode::Automatic)
    {
        // PID_v1 Initialize(): continue from the output that is applied now.
        output_sum_ = clamp_value(output_, -config_.integral_limit, config_.integral_limit);
    }
}

PidMode PidController::mode() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return mode_;
}

bool PidController::enabled() const
{
    return mode() == PidMode::Automatic;
}

void PidController::seed(double input, double output)
{
    std::lock_guard<std::mutex> lock(mutex_);
    output_ = clamp_value(output, config_.output_min, config_.output_max);
    output_sum_ = clamp_value(output_, -config_.integral_limit, config_.integral_limit);
    last_input_ = input;
    terms_ = PidTerms{};
    terms_.output = output_;
}

void PidController::reset()
{
    std::lock_guard<std::mutex> lock(mutex_);
    output_sum_ = 0.0;
    output_ = clamp_value(0.0, config_.output_min, config_.output_max);
    last_input_ = 0.0;
    last_time_ms_ = 0;
    have_last_time_ = false;
    terms_ = PidTerms{};
}

bool PidController::compute(double input, std::uint32_t now_ms, double &output)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (mode_ != PidMode::Automatic)
    {
        return false;
    }

    const std::uint32_t elapsed = have_last_time_ ? (now_ms - last_time_ms_) : config_.sample_time_ms;
    if (elapsed < config_.sample_time_ms)
    {
        return false;
    }

    const double error = setpoint_ - input;
    const double delta_input = input - last_input_;

    output_sum_ += ki_ * error;
    if (config_.proportional == PidProportional::OnMeasurement)
    {
        output_sum_ -= kp_ * delta_input;
    }
    clamp_output_sum_locked();

    double value = 0.0;
    if (config_.proportional == PidProportional::OnError)
    {
        value = kp_ * error;
    }
    value += output_sum_ - kd_ * delta_input;
    value = clamp_value(value, config_.output_min, config_.output_max);

    terms_.error = error;
    terms_.p = (config_.proportional == PidProportional::OnError) ? (kp_ * error) : 0.0;
    terms_.i = ki_ * error;
    terms_.d = -kd_ * delta_input;
    terms_.output = value;

    output_ = value;
    output = value;
    last_input_ = input;
    last_time_ms_ = now_ms;
    have_last_time_ = true;
    return true;
}

double PidController::output() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return output_;
}

PidTerms PidController::terms() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return terms_;
}

PidConfig PidController::config() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return config_;
}

void PidController::apply_tunings_locked()
{
    const double sign = (config_.direction == PidDirection::Reverse) ? -1.0 : 1.0;
    const double sample_time_s = static_cast<double>(config_.sample_time_ms) / 1000.0;

    kp_ = sign * config_.kp;
    if (config_.proportional == PidProportional::OnError)
    {
        ki_ = sign * config_.ki * sample_time_s;
        kd_ = sign * config_.kd / sample_time_s;
    }
    else
    {
        // PID_v1 uses the per-sample interpretation with P_ON_M.
        ki_ = sign * config_.ki;
        kd_ = sign * config_.kd;
    }
}

void PidController::clamp_output_sum_locked()
{
    output_sum_ = clamp_value(output_sum_, -config_.integral_limit, config_.integral_limit);
}

} // namespace cubean
