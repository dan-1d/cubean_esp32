/*
 * Roaster status LED color/time-slot policy.
 *
 * Pure C++ (no ESP-IDF includes) so it can be unit-tested on the host. The
 * StatusLed class in cubean_status_led.hpp drives a generic led_control::Ws2812
 * from color_at().
 */
#pragma once

#include <cstddef>
#include <cstdint>

#include "led_control_ws2812.hpp"

namespace cubean
{

struct StatusLedConfig
{
    int gpio = 21;
    std::uint32_t period_ms = 2000;
    std::uint32_t flash_ms = 200;
    std::uint32_t activity_window_ms = 2000;
    std::uint32_t tick_ms = 10;
};

namespace status_led_colors
{
inline constexpr led_control::Rgb Purple{128, 0, 128};
inline constexpr led_control::Rgb DarkGreen{0, 80, 0};
inline constexpr led_control::Rgb LightBlue{0, 140, 255};
inline constexpr led_control::Rgb Orange{255, 80, 0};
inline constexpr led_control::Rgb White{255, 255, 255};
} // namespace status_led_colors

/*
 * Maps the roaster/BLE/Artisan activity state to the LED color at an instant.
 *
 * Each active state gets one flash slot. Slots are packed back-to-back at the
 * start of every period in this fixed order:
 *   roaster data -> Bluetooth -> Artisan request -> Artisan response
 * The remainder of the period is purple.
 */
class StatusLedPolicy
{
  public:
    explicit StatusLedPolicy(const StatusLedConfig &config);

    // Event inputs. Timestamps are in the same millisecond timebase as
    // color_at(). Calls are not thread-safe; StatusLed serializes them.
    void on_roaster_data(std::uint32_t now_ms);
    void set_bluetooth_connected(bool connected);
    void on_artisan_request(std::uint32_t now_ms);
    void on_artisan_response(std::uint32_t now_ms);

    // Color for this instant. Recomputes the active slot list at each period
    // boundary so the layout stays stable within a period.
    led_control::Rgb color_at(std::uint32_t now_ms);

  private:
    static constexpr std::size_t MAX_ACTIVE = 4;

    bool is_active(bool have_event, std::uint32_t last_event_ms, std::uint32_t now_ms) const;
    void refresh_slots(std::uint32_t now_ms);

    StatusLedConfig config_;

    bool have_roaster_data_ = false;
    std::uint32_t last_roaster_data_ms_ = 0;

    bool bluetooth_connected_ = false;

    bool have_artisan_request_ = false;
    std::uint32_t last_artisan_request_ms_ = 0;

    bool have_artisan_response_ = false;
    std::uint32_t last_artisan_response_ms_ = 0;

    bool period_valid_ = false;
    std::uint32_t last_period_ = 0;
    std::size_t active_count_ = 0;
    led_control::Rgb active_[MAX_ACTIVE] = {};
};

} // namespace cubean
