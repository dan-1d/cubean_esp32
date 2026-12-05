/*
 * Host unit tests for the Cubean PID controller.
 *
 * Built and run by `make test-pid` (host g++, no ESP-IDF, no FreeRTOS): only the
 * algorithm in src/cubean_pid.cpp is exercised. No test framework is used
 * because the repository has none; failures print and the process exits 1.
 */
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "cubean_pid.hpp"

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
        std::printf("FAIL line %d: %s (expected %.3f, got %.3f)\n", line, expression, expected, actual);
    }
}

#define CHECK(condition) check((condition), #condition, __LINE__)
#define CHECK_NEAR(actual, expected, tolerance) check_near((actual), (expected), (tolerance), #actual, __LINE__)

/* Manual mode never computes and never touches the caller's output. */
void test_manual_mode_is_inert()
{
    cubean::PidController pid;
    CHECK(pid.mode() == cubean::PidMode::Manual);
    CHECK(!pid.enabled());
    pid.set_setpoint(100.0);

    double output = -1.0;
    CHECK(!pid.compute(20.0, 1000, output));
    CHECK_NEAR(output, -1.0, 0.0);
}

/* Automatic mode recomputes no faster than the sample interval. */
void test_sample_time_gating()
{
    cubean::PidController pid;
    pid.set_setpoint(100.0);
    pid.seed(20.0, 0.0);
    pid.set_mode(cubean::PidMode::Automatic);
    CHECK(pid.enabled());

    double output = 0.0;
    CHECK(pid.compute(20.0, 1000, output)); // first call updates immediately
    CHECK(!pid.compute(20.0, 1500, output));
    CHECK(pid.compute(20.0, 2000, output));
}

/* Direct action: too cold saturates the heater, too hot cuts it. */
void test_direct_action_and_output_clamp()
{
    cubean::PidController pid;
    CHECK(pid.set_setpoint(100.0));
    pid.seed(20.0, 0.0);
    pid.set_mode(cubean::PidMode::Automatic);

    double output = 0.0;
    CHECK(pid.compute(20.0, 1000, output));
    CHECK_NEAR(output, 100.0, 0.001);
    CHECK_NEAR(pid.terms().output, 100.0, 0.001);
    CHECK(pid.terms().error > 0.0);

    cubean::PidController hot;
    hot.set_setpoint(100.0);
    hot.seed(120.0, 0.0);
    hot.set_mode(cubean::PidMode::Automatic);
    CHECK(hot.compute(120.0, 1000, output));
    CHECK_NEAR(output, 0.0, 0.001);
}

/* Configured output limits are honoured. */
void test_output_limits()
{
    cubean::PidConfig config;
    config.output_min = 10.0;
    config.output_max = 90.0;
    cubean::PidController pid(config);
    pid.set_setpoint(100.0);
    pid.seed(20.0, 0.0);
    pid.set_mode(cubean::PidMode::Automatic);

    double output = 0.0;
    CHECK(pid.compute(20.0, 1000, output));
    CHECK_NEAR(output, 90.0, 0.001);

    pid.set_output_limits(20.0, 30.0);
    CHECK(pid.compute(20.0, 2000, output));
    CHECK_NEAR(output, 30.0, 0.001);
}

/* The integral term is clamped (anti-windup). */
void test_integral_clamp()
{
    cubean::PidConfig integral_config;
    integral_config.integral_limit = 5.0;
    cubean::PidController clamped(integral_config);
    clamped.set_setpoint(100.0);
    clamped.seed(20.0, 0.0);
    clamped.set_mode(cubean::PidMode::Automatic);

    double output = 0.0;
    CHECK(clamped.compute(20.0, 1000, output));
    CHECK_NEAR(output, 5.0, 0.001);
}

/* Setpoints outside the configured range are rejected, keeping the old one. */
void test_setpoint_validation()
{
    cubean::PidController pid;
    CHECK_NEAR(pid.setpoint(), 0.0, 0.0);

    CHECK(!pid.set_setpoint(500.0));
    CHECK(!pid.set_setpoint(0.0));
    CHECK(!pid.set_setpoint(-5.0));
    CHECK_NEAR(pid.setpoint(), 0.0, 0.0);

    CHECK(pid.set_setpoint(200.0));
    CHECK_NEAR(pid.setpoint(), 200.0, 0.001);
    CHECK(pid.set_setpoint(220.0));
    CHECK_NEAR(pid.setpoint(), 220.0, 0.001);
}

/* Manual -> automatic continues from the applied output (no step). */
void test_bumpless_handover()
{
    cubean::PidController pid;
    pid.set_setpoint(50.0);
    pid.seed(50.0, 40.0);
    pid.set_mode(cubean::PidMode::Automatic);

    double output = 0.0;
    CHECK(pid.compute(50.0, 1000, output));
    CHECK_NEAR(output, 40.0, 0.001);
}

/* Tunings and proportional mode are applied to the running controller. */
void test_tunings_and_proportional_mode()
{
    cubean::PidController pid;
    pid.set_tunings(0.0, 0.0, 0.0);
    pid.set_setpoint(100.0);
    pid.seed(20.0, 0.0);
    pid.set_mode(cubean::PidMode::Automatic);

    double output = -1.0;
    CHECK(pid.compute(20.0, 1000, output));
    CHECK_NEAR(output, 0.0, 0.001);

    cubean::PidConfig on_error;
    on_error.kp = 1.0;
    on_error.ki = 0.0;
    on_error.kd = 0.0;
    on_error.proportional = cubean::PidProportional::OnError;
    cubean::PidController proportional_on_error(on_error);
    proportional_on_error.set_setpoint(30.0);
    proportional_on_error.seed(20.0, 0.0);
    proportional_on_error.set_mode(cubean::PidMode::Automatic);
    CHECK(proportional_on_error.compute(20.0, 1000, output));
    CHECK_NEAR(output, 10.0, 0.001);

    cubean::PidConfig on_measurement = on_error;
    on_measurement.proportional = cubean::PidProportional::OnMeasurement;
    cubean::PidController proportional_on_measurement(on_measurement);
    proportional_on_measurement.set_setpoint(30.0);
    proportional_on_measurement.seed(20.0, 0.0);
    proportional_on_measurement.set_mode(cubean::PidMode::Automatic);
    CHECK(proportional_on_measurement.compute(20.0, 1000, output));
    CHECK_NEAR(output, 0.0, 0.001);
}

/* Negative gains and a zero sample time are ignored, as in PID_v1. */
void test_invalid_inputs_are_ignored()
{
    cubean::PidController pid;
    const cubean::PidConfig before = pid.config();

    pid.set_tunings(-1.0, 1.0, 1.0);
    CHECK_NEAR(pid.config().kp, before.kp, 0.0);

    CHECK(!pid.set_sample_time(0));
    CHECK(pid.config().sample_time_ms == before.sample_time_ms);

    pid.set_output_limits(50.0, 50.0); // min must be < max
    CHECK_NEAR(pid.config().output_min, before.output_min, 0.0);
}

/* reset() forgets the integral history and the sample clock. */
void test_reset()
{
    cubean::PidController pid;
    pid.set_setpoint(100.0);
    pid.seed(20.0, 0.0);
    pid.set_mode(cubean::PidMode::Automatic);

    double output = 0.0;
    CHECK(pid.compute(20.0, 1000, output));
    CHECK_NEAR(pid.output(), 100.0, 0.001);

    pid.reset();
    CHECK_NEAR(pid.output(), 0.0, 0.001);
    CHECK_NEAR(pid.terms().output, 0.0, 0.001);
    CHECK(pid.compute(20.0, 1100, output)); // sample clock restarted
}

} // namespace

int main()
{
    test_manual_mode_is_inert();
    test_sample_time_gating();
    test_direct_action_and_output_clamp();
    test_output_limits();
    test_integral_clamp();
    test_setpoint_validation();
    test_bumpless_handover();
    test_tunings_and_proportional_mode();
    test_invalid_inputs_are_ignored();
    test_reset();

    std::printf("%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
