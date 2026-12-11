/*
 * Roaster status LED time-slot policy.
 */
#include "cubean_status_led_policy.hpp"

namespace cubean
{

StatusLedPolicy::StatusLedPolicy(const StatusLedConfig &config) : config_(config)
{
    if (config_.period_ms == 0)
    {
        config_.period_ms = 2000;
    }
    if (config_.flash_ms == 0)
    {
        config_.flash_ms = 200;
    }
    if (config_.activity_window_ms == 0)
    {
        config_.activity_window_ms = 2000;
    }

    // Keep all active slots inside one period even with an aggressive
    // menuconfig combination (e.g. a short period with a long flash slot).
    const std::uint32_t max_flash_ms = config_.period_ms / static_cast<std::uint32_t>(MAX_ACTIVE);
    if (max_flash_ms == 0)
    {
        config_.flash_ms = 1;
    }
    else if (config_.flash_ms > max_flash_ms)
    {
        config_.flash_ms = max_flash_ms;
    }
}

void StatusLedPolicy::on_roaster_data(std::uint32_t now_ms)
{
    have_roaster_data_ = true;
    last_roaster_data_ms_ = now_ms;
}

void StatusLedPolicy::set_bluetooth_connected(bool connected)
{
    bluetooth_connected_ = connected;
}

void StatusLedPolicy::on_artisan_request(std::uint32_t now_ms)
{
    have_artisan_request_ = true;
    last_artisan_request_ms_ = now_ms;
}

void StatusLedPolicy::on_artisan_response(std::uint32_t now_ms)
{
    have_artisan_response_ = true;
    last_artisan_response_ms_ = now_ms;
}

bool StatusLedPolicy::is_active(bool have_event, std::uint32_t last_event_ms, std::uint32_t now_ms) const
{
    if (!have_event)
    {
        return false;
    }
    // Unsigned arithmetic also handles the FreeRTOS tick wrap.
    return (now_ms - last_event_ms) < config_.activity_window_ms;
}

void StatusLedPolicy::refresh_slots(std::uint32_t now_ms)
{
    const std::uint32_t period = now_ms / config_.period_ms;
    if (period_valid_ && period == last_period_)
    {
        return;
    }
    period_valid_ = true;
    last_period_ = period;

    active_count_ = 0;
    auto add_active = [this](bool active, led_control::Rgb color)
    {
        if (active && active_count_ < MAX_ACTIVE)
        {
            active_[active_count_++] = color;
        }
    };

    add_active(is_active(have_roaster_data_, last_roaster_data_ms_, now_ms), status_led_colors::DarkGreen);
    add_active(bluetooth_connected_, status_led_colors::LightBlue);
    add_active(is_active(have_artisan_request_, last_artisan_request_ms_, now_ms), status_led_colors::Orange);
    add_active(is_active(have_artisan_response_, last_artisan_response_ms_, now_ms), status_led_colors::White);
}

led_control::Rgb StatusLedPolicy::color_at(std::uint32_t now_ms)
{
    refresh_slots(now_ms);

    const std::uint32_t phase = now_ms % config_.period_ms;
    const std::uint32_t flash_window = static_cast<std::uint32_t>(active_count_) * config_.flash_ms;
    if (phase < flash_window)
    {
        const std::size_t slot = static_cast<std::size_t>(phase / config_.flash_ms);
        if (slot < active_count_)
        {
            return active_[slot];
        }
    }
    return status_led_colors::Purple;
}

} // namespace cubean
