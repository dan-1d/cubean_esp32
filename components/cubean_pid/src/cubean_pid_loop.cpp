/*
 * PID control task implementation.
 */
#include "cubean_pid_loop.hpp"

#include <cmath>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace cubean
{
namespace
{

const char *TAG = "cubean_pid";

std::uint32_t now_ms()
{
    return static_cast<std::uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

} // namespace

PidLoop::PidLoop(PidController &pid, ITemperatureSource &source, IHeatSink &sink, const PidLoopConfig &config)
    : pid_(pid), source_(source), sink_(sink), config_(config)
{
    if (config_.sample_time_ms == 0)
    {
        config_.sample_time_ms = 1;
    }
    if (config_.stale_timeout_ms < config_.sample_time_ms)
    {
        config_.stale_timeout_ms = config_.sample_time_ms;
    }
}

PidLoop::~PidLoop()
{
    stop();
}

bool PidLoop::start()
{
    if (running_)
    {
        return true;
    }

    last_sent_percent_ = -1;
    was_automatic_ = false;
    running_ = true;

    TaskHandle_t handle = nullptr;
    if (xTaskCreate(task_entry, "cubean_pid", 3072, this, 5, &handle) != pdPASS)
    {
        running_ = false;
        ESP_LOGE(TAG, "failed to create the PID task");
        return false;
    }

    task_ = handle;
    return true;
}

void PidLoop::stop()
{
    running_ = false;
    if (task_ != nullptr)
    {
        vTaskDelay(pdMS_TO_TICKS(20));
        vTaskDelete(reinterpret_cast<TaskHandle_t>(task_));
        task_ = nullptr;
    }
}

bool PidLoop::running() const
{
    return running_;
}

void PidLoop::fail_safe(const char *reason)
{
    ESP_LOGW(TAG, "PID fail-safe: %s; heater off, control back to manual", reason);
    pid_.set_mode(PidMode::Manual);
    sink_.set_heat_percent(0);
    last_sent_percent_ = 0;
    was_automatic_ = false;
}

void PidLoop::task_entry(void *arg)
{
    static_cast<PidLoop *>(arg)->loop();
}

void PidLoop::loop()
{
    while (running_)
    {
        vTaskDelay(pdMS_TO_TICKS(config_.sample_time_ms));
        if (!running_)
        {
            break;
        }

        float temperature = 0.0f;
        if (!source_.read_celsius(temperature))
        {
            if (pid_.enabled())
            {
                fail_safe("temperature reading is stale");
            }
            continue;
        }

        if (!std::isfinite(temperature) || temperature < config_.input_min_c || temperature > config_.input_max_c)
        {
            if (pid_.enabled())
            {
                fail_safe("temperature reading is out of range");
            }
            continue;
        }

        if (!pid_.enabled())
        {
            was_automatic_ = false;
            continue;
        }

        if (!was_automatic_)
        {
            // Bumpless manual -> automatic: continue from the applied heat.
            pid_.seed(static_cast<double>(temperature), static_cast<double>(sink_.heat_percent()));
            was_automatic_ = true;
        }

        double output = 0.0;
        if (!pid_.compute(static_cast<double>(temperature), now_ms(), output))
        {
            continue;
        }

        int percent = static_cast<int>(output + (output >= 0.0 ? 0.5 : -0.5));
        if (percent < 0)
        {
            percent = 0;
        }
        else if (percent > 100)
        {
            percent = 100;
        }

        if (percent != last_sent_percent_)
        {
            sink_.set_heat_percent(static_cast<std::uint8_t>(percent));
            last_sent_percent_ = percent;
            ESP_LOGD(TAG, "PID input=%.1f C setpoint=%.1f C output=%d %%", static_cast<double>(temperature),
                     pid_.setpoint(), percent);
        }
    }

    vTaskDelete(nullptr);
}

} // namespace cubean
