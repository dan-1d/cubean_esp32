#include "sdkconfig.h"

#include "cubean_status_led_app.hpp"

#if CONFIG_CUBEAN_STATUS_LED_ENABLE

#include <memory>

#include "cubean_status_led.hpp"
#include "esp_log.h"

namespace cubean
{
namespace
{
const char *TAG = "cubean_status_led_app";
std::unique_ptr<StatusLed> g_status_led;
} // namespace

bool start_status_led()
{
    if (g_status_led)
    {
        return true;
    }

    StatusLedConfig config;
    config.gpio = CONFIG_CUBEAN_STATUS_LED_GPIO;
    config.period_ms = CONFIG_CUBEAN_STATUS_LED_PERIOD_MS;
    config.flash_ms = CONFIG_CUBEAN_STATUS_LED_FLASH_MS;
    config.activity_window_ms = CONFIG_CUBEAN_STATUS_LED_ACTIVITY_WINDOW_MS;

    g_status_led = StatusLed::create(config);
    if (!g_status_led)
    {
        ESP_LOGE(TAG, "failed to create the status LED");
        return false;
    }
    if (!g_status_led->start())
    {
        ESP_LOGE(TAG, "failed to start the status LED");
        g_status_led.reset();
        return false;
    }
    return true;
}

IStatusIndicator *status_indicator()
{
    return g_status_led.get();
}

} // namespace cubean

#else

namespace cubean
{

bool start_status_led()
{
    return false;
}

IStatusIndicator *status_indicator()
{
    return nullptr;
}

} // namespace cubean

#endif // CONFIG_CUBEAN_STATUS_LED_ENABLE
