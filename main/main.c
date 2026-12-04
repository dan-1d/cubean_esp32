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

static const char *TAG = "cubean";

void app_main(void)
{
    ESP_LOGI(TAG, "Cubean ESP32 roaster controller starting (target %s)", CONFIG_IDF_TARGET);
}
