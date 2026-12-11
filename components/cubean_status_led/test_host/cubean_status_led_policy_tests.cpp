/*
 * Host unit tests for the Cubean status LED time-slot policy.
 *
 * Built and run by `make test-led` (host g++, no ESP-IDF, no FreeRTOS).
 * No test framework is used; failures print and the process exits 1.
 */
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "cubean_status_led_policy.hpp"

namespace
{

int g_checks = 0;
int g_failures = 0;

void check_color(led_control::Rgb actual, led_control::Rgb expected, const char *expression, int line)
{
    ++g_checks;
    if (actual != expected)
    {
        ++g_failures;
        std::printf("FAIL line %d: %s (expected %u,%u,%u, got %u,%u,%u)\n", line, expression,
                    static_cast<unsigned>(expected.r), static_cast<unsigned>(expected.g),
                    static_cast<unsigned>(expected.b), static_cast<unsigned>(actual.r), static_cast<unsigned>(actual.g),
                    static_cast<unsigned>(actual.b));
    }
}

#define CHECK_COLOR(actual, expected) check_color((actual), (expected), #actual, __LINE__)

using cubean::StatusLedConfig;
using cubean::StatusLedPolicy;
using namespace cubean::status_led_colors;

void test_idle_is_purple()
{
    StatusLedPolicy policy(StatusLedConfig{});
    CHECK_COLOR(policy.color_at(0), Purple);
    CHECK_COLOR(policy.color_at(1999), Purple);
}

void test_roaster_data_gets_one_slot()
{
    StatusLedPolicy policy(StatusLedConfig{});
    policy.on_roaster_data(0);

    CHECK_COLOR(policy.color_at(0), DarkGreen);
    CHECK_COLOR(policy.color_at(199), DarkGreen);
    CHECK_COLOR(policy.color_at(200), Purple);
    CHECK_COLOR(policy.color_at(1999), Purple);

    // Renew the data inside the 2 s window: the next period flashes dark green.
    policy.on_roaster_data(1000);
    CHECK_COLOR(policy.color_at(2000), DarkGreen);
    CHECK_COLOR(policy.color_at(2200), Purple);
}

void test_activity_window_expires()
{
    StatusLedPolicy policy(StatusLedConfig{});
    policy.on_roaster_data(1000);

    // Inside the window the next period starts with a dark-green slot.
    CHECK_COLOR(policy.color_at(2000), DarkGreen);
    CHECK_COLOR(policy.color_at(2200), Purple);

    // By 4 s the last frame is more than 2 s old, so the new period is purple.
    CHECK_COLOR(policy.color_at(3999), Purple);
    CHECK_COLOR(policy.color_at(4000), Purple);
}

void test_roaster_data_then_bluetooth_are_back_to_back()
{
    StatusLedPolicy policy(StatusLedConfig{});
    policy.on_roaster_data(0);
    policy.set_bluetooth_connected(true);

    CHECK_COLOR(policy.color_at(0), DarkGreen);
    CHECK_COLOR(policy.color_at(200), LightBlue);
    CHECK_COLOR(policy.color_at(400), Purple);
    CHECK_COLOR(policy.color_at(1999), Purple);
}

void test_all_four_states_get_consecutive_slots()
{
    StatusLedPolicy policy(StatusLedConfig{});
    policy.on_roaster_data(0);
    policy.set_bluetooth_connected(true);
    policy.on_artisan_request(0);
    policy.on_artisan_response(0);

    CHECK_COLOR(policy.color_at(0), DarkGreen);
    CHECK_COLOR(policy.color_at(200), LightBlue);
    CHECK_COLOR(policy.color_at(400), Orange);
    CHECK_COLOR(policy.color_at(600), White);
    CHECK_COLOR(policy.color_at(800), Purple);
    CHECK_COLOR(policy.color_at(1999), Purple);
}

void test_bluetooth_disconnect_removes_slot()
{
    StatusLedPolicy policy(StatusLedConfig{});
    policy.on_roaster_data(0);
    policy.set_bluetooth_connected(true);

    CHECK_COLOR(policy.color_at(0), DarkGreen);
    CHECK_COLOR(policy.color_at(200), LightBlue);

    policy.set_bluetooth_connected(false);
    policy.on_roaster_data(1000);
    CHECK_COLOR(policy.color_at(2000), DarkGreen);
    CHECK_COLOR(policy.color_at(2200), Purple);
}

void test_artisan_windows_expire_independently()
{
    StatusLedPolicy policy(StatusLedConfig{});
    policy.on_artisan_request(0);
    policy.on_artisan_response(1500);

    CHECK_COLOR(policy.color_at(0), Orange);

    policy.on_roaster_data(1900);
    policy.set_bluetooth_connected(true);

    // At the 2 s boundary the request has expired but the response is active.
    CHECK_COLOR(policy.color_at(2000), DarkGreen);
    CHECK_COLOR(policy.color_at(2200), LightBlue);
    CHECK_COLOR(policy.color_at(2400), White);
    CHECK_COLOR(policy.color_at(2600), Purple);
}

} // namespace

int main()
{
    test_idle_is_purple();
    test_roaster_data_gets_one_slot();
    test_activity_window_expires();
    test_roaster_data_then_bluetooth_are_back_to_back();
    test_all_four_states_get_consecutive_slots();
    test_bluetooth_disconnect_removes_slot();
    test_artisan_windows_expire_independently();

    std::printf("%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
