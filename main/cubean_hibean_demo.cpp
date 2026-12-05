/*
 * App wiring for the BLE / TC4-HiBean path.
 *
 * Compiled only when CONFIG_CUBEAN_BLE_ENABLE is set. It constructs the UART
 * interface, the Nordic UART Service BLE stream and the TC4/HiBean bridge, then
 * starts them: the bridge registers its listeners first so no frame or command
 * is missed during bring-up.
 *
 * When CONFIG_CUBEAN_BLE_DUMMY_SOURCE is set the roaster UART is replaced by a
 * synthetic frame source (Transport::Mock): no peripheral or GPIO is touched, so
 * BLE advertising works even when the Cubean UART bring-up would fail. This is
 * the BLE-only bring-up path used to check that a scanner / HiBean can discover
 * the device.
 */
#include "sdkconfig.h"

#if CONFIG_CUBEAN_BLE_ENABLE

#include <cstring>
#include <memory>

#include "cubean_ble_stream.hpp"
#include "cubean_hibean_bridge.hpp"
#include "cubean_pid.hpp"
#include "cubean_pid_loop.hpp"
#include "cubean_uart_interface.hpp"
#include "esp_log.h"

namespace
{
const char *TAG = "cubean_hibean_app";

std::unique_ptr<cubean::CubeanUartInterface> g_uart;
std::unique_ptr<cubean::BleStream> g_ble;
std::unique_ptr<cubean::HibeanBridge> g_bridge;
std::unique_ptr<cubean::PidController> g_pid;
std::unique_ptr<cubean::PidLoop> g_pid_loop;
} // namespace

extern "C" void cubean_hibean_demo_start(void)
{
    cubean::CubeanUartConfig uart_config;
#if defined(CONFIG_CUBEAN_UART_MODE_MONITOR)
    uart_config.mode = cubean::Mode::MonitorOnly;
#else
    uart_config.mode = cubean::Mode::FullControl;
#endif

#if defined(CONFIG_CUBEAN_BLE_DUMMY_SOURCE)
    // No hardware: the mock transport synthesises roaster frames on a task.
    uart_config.transport = cubean::Transport::Mock;
    uart_config.mock_interval_ms = CONFIG_CUBEAN_BLE_DUMMY_INTERVAL_MS;
#else
    uart_config.transport = cubean::Transport::Pins;
#endif

    cubean::BleStreamConfig ble_config;
    std::strncpy(ble_config.device_name, CONFIG_CUBEAN_BLE_DEVICE_NAME, sizeof(ble_config.device_name) - 1);
    ble_config.preferred_mtu = CONFIG_CUBEAN_BLE_PREFERRED_MTU;

    g_uart = cubean::CubeanUartInterface::create(uart_config);
    g_ble = cubean::BleStream::create(ble_config);
    if (!g_uart || !g_ble)
    {
        ESP_LOGE(TAG, "failed to construct the UART interface or the BLE stream");
        g_uart.reset();
        g_ble.reset();
        return;
    }

    cubean::HibeanBridgeConfig bridge_config;
#if defined(CONFIG_CUBEAN_BLE_DUMMY_SOURCE)
    // Push a status line periodically (no READ needed) and decode the synthetic
    // raw ramp with the HIGH curve for a smooth 80..260 C profile.
    bridge_config.stream_status = true;
    bridge_config.stream_interval_ms = CONFIG_CUBEAN_BLE_DUMMY_INTERVAL_MS;
    bridge_config.curve = cubean::TemperatureCurve::High;
#else
    bridge_config.stream_status = CONFIG_CUBEAN_BLE_STREAM_INTERVAL_MS > 0;
    bridge_config.stream_interval_ms = CONFIG_CUBEAN_BLE_STREAM_INTERVAL_MS;
#endif
    bridge_config.unit = cubean::TemperatureUnit::Celsius;
    bridge_config.initial_command.family_state.family = cubean::RoasterFamily::Low;
    bridge_config.initial_command.family_state.state = cubean::RoasterState::Idle;

    g_bridge = std::make_unique<cubean::HibeanBridge>(*g_uart, *g_ble, bridge_config);
    g_bridge->start();

    // PID temperature control. The controller starts in manual mode, so the loop
    // is inert until a client sends PID;ON. It reads the bridge's cached bean
    // temperature and applies heat through the bridge's control frames.
    g_pid = std::make_unique<cubean::PidController>();
    g_bridge->attach_pid(g_pid.get());
    g_pid_loop = std::make_unique<cubean::PidLoop>(*g_pid, *g_bridge, *g_bridge);

    // Start BLE before the UART: advertising must not depend on the roaster
    // link coming up (the UART bring-up can fail, e.g. a pin clash with the
    // USB-Serial/JTAG console on GPIO19/20).
    if (!g_ble->start())
    {
        ESP_LOGE(TAG, "failed to start the BLE stream");
        g_bridge->stop();
        return;
    }

    const bool uart_started = g_uart->start(uart_config);
    if (!uart_started)
    {
        ESP_LOGW(TAG, "Cubean UART interface failed to start; BLE stays up but no roaster data will flow");
    }

    // Only run the control task when the ESP32 owns the TX line: in monitor-only
    // mode the factory panel keeps control of the roaster.
    if (uart_started && g_uart->can_transmit())
    {
        const cubean::PidConfig pid_config = g_pid->config();
        g_pid_loop->start();
        ESP_LOGI(TAG, "PID control ready (manual, Kp=%.2f Ki=%.2f Kd=%.2f, sample %u ms)", pid_config.kp, pid_config.ki,
                 pid_config.kd, static_cast<unsigned>(pid_config.sample_time_ms));
    }
    else
    {
        ESP_LOGW(TAG, "PID control disabled: monitor-only mode has no transmit path");
    }

    ESP_LOGI(TAG, "HiBean/TC4 bridge started (BLE name \"%s\", MTU %u, mode %s%s)", ble_config.device_name,
             static_cast<unsigned>(ble_config.preferred_mtu),
             uart_config.mode == cubean::Mode::MonitorOnly ? "monitor-only" : "full-control",
             uart_config.transport == cubean::Transport::Mock ? ", dummy roaster data" : "");
}

#endif // CONFIG_CUBEAN_BLE_ENABLE
