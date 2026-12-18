/*
 * Roaster status LED task.
 *
 * The generic WS2812 driver lives in led_control_ws2812; this file only maps
 * roaster/BLE/Artisan activity to colors and pushes them to that driver.
 */
#include "cubean_status_led.hpp"

#include <mutex>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led_control_ws2812.hpp"

namespace cubean
{
namespace
{
const char *TAG = "cubean_status_led";

std::uint32_t now_ms()
{
    return static_cast<std::uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);
}
} // namespace

struct StatusLed::Impl
{
    explicit Impl(const StatusLedConfig &input) : config(input), policy(input)
    {
        led_control::Ws2812Config led_config;
        led_config.gpio = config.gpio;
        led_config.led_count = 1;
        ws2812 = std::make_unique<led_control::Ws2812>(led_config);
    }

    StatusLedConfig config;
    std::unique_ptr<led_control::Ws2812> ws2812;
    StatusLedPolicy policy;

    mutable std::mutex mutex;
    TaskHandle_t task = nullptr;
    volatile bool running = false;
    volatile bool exited = false;

    // Only touched by the status task after start().
    led_control::Rgb last_color = {};
    bool have_last_color = false;
};

StatusLed::StatusLed(const StatusLedConfig &config) : impl_(std::make_unique<Impl>(config))
{
}

StatusLed::~StatusLed()
{
    stop();
}

std::unique_ptr<StatusLed> StatusLed::create(const StatusLedConfig &config)
{
    return std::unique_ptr<StatusLed>(new StatusLed(config));
}

bool StatusLed::start()
{
    if (impl_->running)
    {
        return true;
    }

    if (!impl_->ws2812->start())
    {
        ESP_LOGE(TAG, "failed to start the WS2812 driver");
        return false;
    }

    // Boot state: steady purple, before the task starts its slot cycle.
    if (!impl_->ws2812->set_all(status_led_colors::Purple) || !impl_->ws2812->show())
    {
        ESP_LOGE(TAG, "failed to show the initial LED color");
        impl_->ws2812->stop();
        return false;
    }
    impl_->last_color = status_led_colors::Purple;
    impl_->have_last_color = true;

    impl_->running = true;
    impl_->exited = false;
    if (xTaskCreate(task_entry, "cubean_status_led", 4096, this, 5, &impl_->task) != pdPASS)
    {
        ESP_LOGE(TAG, "failed to create the status LED task");
        impl_->running = false;
        impl_->ws2812->stop();
        return false;
    }

    ESP_LOGI(TAG, "status LED started on GPIO%d (period=%u ms, flash=%u ms, window=%u ms)", impl_->config.gpio,
             static_cast<unsigned>(impl_->config.period_ms), static_cast<unsigned>(impl_->config.flash_ms),
             static_cast<unsigned>(impl_->config.activity_window_ms));
    return true;
}

void StatusLed::stop()
{
    impl_->running = false;
    if (impl_->task != nullptr)
    {
        for (int i = 0; i < 100 && !impl_->exited; ++i)
        {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (!impl_->exited)
        {
            vTaskDelete(impl_->task);
        }
        impl_->task = nullptr;
    }
    impl_->ws2812->stop();
}

void StatusLed::task_entry(void *arg)
{
    static_cast<StatusLed *>(arg)->loop();
}

void StatusLed::loop()
{
    const std::uint32_t tick_ms = impl_->config.tick_ms > 0 ? impl_->config.tick_ms : 10;

    while (impl_->running)
    {
        led_control::Rgb color;
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            color = impl_->policy.color_at(now_ms());
        }

        if (!impl_->have_last_color || color != impl_->last_color)
        {
            if (impl_->ws2812->set_all(color) && impl_->ws2812->show())
            {
                impl_->last_color = color;
                impl_->have_last_color = true;
            }
        }

        vTaskDelay(pdMS_TO_TICKS(tick_ms));
    }

    impl_->exited = true;
    vTaskDelete(nullptr);
}

void StatusLed::on_roaster_data()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->policy.on_roaster_data(now_ms());
}

void StatusLed::on_bluetooth_connected(bool connected)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->policy.set_bluetooth_connected(connected);
}

void StatusLed::on_artisan_request()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->policy.on_artisan_request(now_ms());
}

void StatusLed::on_artisan_response()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->policy.on_artisan_response(now_ms());
}

} // namespace cubean
