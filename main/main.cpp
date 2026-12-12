/*
 * Cubean ESP32 roaster controller - application entry point.
 *
 * Placeholder entry point for the System Controller firmware. It brings up the
 * logging subsystem so the CMake build system, the container toolchain and the
 * flash/monitor path can be validated end to end; the roaster control modules
 * (UART link to HW Control, BLE stream, MQTT bridge) are added as ESP-IDF
 * components under ../components/ and wired up from here.
 */

#include "sdkconfig.h"

#include "esp_log.h"

#include "cubean_status_led_app.hpp"

#if CONFIG_CUBEAN_UART_ENABLE_DEMO
/* Implemented with C linkage in the C++ bring-up demo of this component. */
extern "C" void cubean_uart_demo_start(void);
#endif

#if CONFIG_CUBEAN_BLE_ENABLE || CONFIG_CUBEAN_USB_SERIAL_ENABLE
/* TC4 bridge bring-up over BLE and/or direct USB-Serial (main/cubean_bridge_demo.cpp). */
extern "C" void cubean_bridge_demo_start(void);
#endif

namespace
{
const char *TAG = "cubean";
} // namespace

/* app_main() is called from C code in esp_system, so it needs C linkage. */
extern "C" void app_main(void)
{
    ESP_LOGI(TAG, "Cubean ESP32 roaster controller starting (board %s, target %s)", CONFIG_CUBEAN_BOARD_NAME,
             CONFIG_IDF_TARGET);

    // Bring the status LED up first so the steady purple boot state is
    // visible before any transport or roaster link starts.
    (void)cubean::start_status_led();

#if CONFIG_CUBEAN_UART_ENABLE_DEMO
    cubean_uart_demo_start();
#endif
#if CONFIG_CUBEAN_BLE_ENABLE || CONFIG_CUBEAN_USB_SERIAL_ENABLE
    cubean_bridge_demo_start();
#endif
}
