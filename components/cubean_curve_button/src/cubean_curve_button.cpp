/*
 * Curve button task: debounced active-low press -> forced HIGH/LOW curve.
 */
#include "cubean_curve_button.hpp"

#include "cubean_temperature_curve_toggle.hpp"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace cubean
{
namespace
{
const char *TAG = "cubean_curve_btn";

std::uint32_t now_ms()
{
    return static_cast<std::uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

const char *curve_name(TemperatureCurve curve)
{
    switch (curve)
    {
    case TemperatureCurve::High:
        return "HIGH (upper range)";
    case TemperatureCurve::Low:
        return "LOW (lower range)";
    case TemperatureCurve::Auto:
    default:
        return "AUTO";
    }
}
} // namespace

CurveButton::CurveButton(const CurveButtonConfig &config, ITemperatureCurveSink &sink)
    : config_(config), sink_(sink)
{
    if (config_.poll_ms == 0)
    {
        config_.poll_ms = 20;
    }
    if (config_.debounce_ms == 0)
    {
        config_.debounce_ms = 20;
    }
}

CurveButton::~CurveButton()
{
    stop();
}

std::unique_ptr<CurveButton> CurveButton::create(const CurveButtonConfig &config, ITemperatureCurveSink &sink)
{
    return std::unique_ptr<CurveButton>(new CurveButton(config, sink));
}

bool CurveButton::start()
{
    if (running_)
    {
        return true;
    }

    gpio_config_t io_config = {};
    io_config.pin_bit_mask = 1ULL << static_cast<unsigned>(config_.gpio);
    io_config.mode = GPIO_MODE_INPUT;
    io_config.pull_up_en = GPIO_PULLUP_ENABLE;
    io_config.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io_config.intr_type = GPIO_INTR_DISABLE;
    const esp_err_t err = gpio_config(&io_config);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "failed to configure GPIO%d (0x%X)", config_.gpio, static_cast<unsigned>(err));
        return false;
    }

    running_ = true;
    exited_ = false;
    TaskHandle_t handle = nullptr;
    if (xTaskCreate(task_entry, "cubean_curve_btn", 3072, this, 4, &handle) != pdPASS)
    {
        ESP_LOGE(TAG, "failed to create the curve button task");
        running_ = false;
        return false;
    }
    task_ = handle;

    ESP_LOGI(TAG, "curve button ready on GPIO%d (active low, poll %u ms, debounce %u ms)", config_.gpio,
             static_cast<unsigned>(config_.poll_ms), static_cast<unsigned>(config_.debounce_ms));
    return true;
}

void CurveButton::stop()
{
    running_ = false;
    if (task_ != nullptr)
    {
        for (int i = 0; i < 100 && !exited_; ++i)
        {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (!exited_)
        {
            vTaskDelete(reinterpret_cast<TaskHandle_t>(task_));
        }
        task_ = nullptr;
    }
}

bool CurveButton::running() const
{
    return running_;
}

void CurveButton::task_entry(void *arg)
{
    static_cast<CurveButton *>(arg)->loop();
}

void CurveButton::loop()
{
    TemperatureCurveToggle toggle;

    // Active-low button: 0 = pressed. If the button is held while the task
    // starts, treat that as already handled so booting with BOOT held does not
    // immediately force a curve.
    int stable_level = gpio_get_level(static_cast<gpio_num_t>(config_.gpio));
    int raw_level = stable_level;
    std::uint32_t last_change_ms = now_ms();
    bool press_handled = stable_level == 0;

    while (running_)
    {
        vTaskDelay(pdMS_TO_TICKS(config_.poll_ms));

        const int level = gpio_get_level(static_cast<gpio_num_t>(config_.gpio));
        const std::uint32_t now = now_ms();
        if (level != raw_level)
        {
            raw_level = level;
            last_change_ms = now;
        }

        if (raw_level != stable_level && (now - last_change_ms) >= config_.debounce_ms)
        {
            stable_level = raw_level;
            if (stable_level == 0)
            {
                if (!press_handled)
                {
                    press_handled = true;
                    const TemperatureCurve curve = toggle.press();
                    sink_.set_temperature_curve(curve);
                    ESP_LOGI(TAG, "button pressed: temperature curve -> %s", curve_name(curve));
                }
            }
            else
            {
                // Released: re-arm for the next press.
                press_handled = false;
            }
        }
    }

    exited_ = true;
    vTaskDelete(nullptr);
}

} // namespace cubean
