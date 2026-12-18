/*
 * PID control task for the Cubean roaster.
 *
 * Samples a temperature source on its own FreeRTOS task, runs PidController and
 * pushes the heater percentage to a heat sink. Everything ESP-IDF-specific
 * lives here; the algorithm and the plant interfaces (ITemperatureSource,
 * IHeatSink) are in cubean_pid.hpp so they build on the host too.
 */
#pragma once

#include <cstdint>

#include "cubean_pid.hpp"

namespace cubean
{

struct PidLoopConfig
{
    std::uint32_t sample_time_ms = CUBEAN_PID_SAMPLE_MS;
    std::uint32_t stale_timeout_ms = CUBEAN_PID_STALE_TIMEOUT_MS;
    double input_min_c = CUBEAN_PID_INPUT_MIN_C;
    double input_max_c = CUBEAN_PID_INPUT_MAX_C;
};

/*
 * Drives the heater from the bean temperature.
 *
 * The loop is inert while the controller is in manual mode. It fails safe (heat
 * 0 % and back to manual) when the reading is stale or out of range, and emits
 * only when the rounded output changes by at least one percent.
 */
class PidLoop
{
  public:
    PidLoop(PidController &pid, ITemperatureSource &source, IHeatSink &sink,
            const PidLoopConfig &config = PidLoopConfig{});
    ~PidLoop();

    // Start the control task. Calling start() twice is a no-op returning true.
    bool start();
    void stop();
    bool running() const;

  private:
    static void task_entry(void *arg);
    void loop();
    void fail_safe(const char *reason);

    PidController &pid_;
    ITemperatureSource &source_;
    IHeatSink &sink_;
    PidLoopConfig config_;
    volatile bool running_ = false;
    void *task_ = nullptr;
    bool was_automatic_ = false;
    int last_sent_percent_ = -1;
};

} // namespace cubean
