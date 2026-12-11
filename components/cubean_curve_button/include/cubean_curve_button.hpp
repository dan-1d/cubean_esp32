/*
 * Physical curve button (ESP32-S3-Zero BOOT/"B" button, GPIO0).
 *
 * Polls an active-low button on its own FreeRTOS task and toggles the
 * temperature decode curve between HIGH and LOW through an
 * ITemperatureCurveSink (the TC4 bridge). A press is latched until release, so
 * holding the button does not keep toggling.
 */
#pragma once

#include <cstdint>
#include <memory>

#include "cubean_metrics.hpp"

namespace cubean
{

struct CurveButtonConfig
{
    int gpio = 0;                   // ESP32-S3-Zero BOOT/"B" button on GPIO0
    std::uint32_t poll_ms = 20;     // sampling period
    std::uint32_t debounce_ms = 60; // level must be stable this long
};

class CurveButton
{
  public:
    static std::unique_ptr<CurveButton> create(const CurveButtonConfig &config, ITemperatureCurveSink &sink);
    ~CurveButton();

    CurveButton(const CurveButton &) = delete;
    CurveButton &operator=(const CurveButton &) = delete;

    // Configure the GPIO and start the polling task. Idempotent.
    bool start();
    void stop();
    bool running() const;

  private:
    CurveButton(const CurveButtonConfig &config, ITemperatureCurveSink &sink);

    static void task_entry(void *arg);
    void loop();

    CurveButtonConfig config_;
    ITemperatureCurveSink &sink_;
    void *task_ = nullptr;
    volatile bool running_ = false;
    volatile bool exited_ = false;
};

} // namespace cubean
