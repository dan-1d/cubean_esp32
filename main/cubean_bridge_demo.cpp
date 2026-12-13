/*
 * App wiring for the TC4 path: one roaster link, one or more host transports.
 *
 * Compiled when CONFIG_CUBEAN_BLE_ENABLE and/or CONFIG_CUBEAN_USB_SERIAL_ENABLE
 * is set. It builds a single Cubean UART interface (the roaster), the BLE Nordic
 * UART Service stream and/or the direct USB-Serial/JTAG stream, and one
 * Tc4Bridge attached to both transports. The bridge registers its listener on
 * the shared UART and on every transport first, so no frame or command is missed
 * during bring-up.
 *
 * Both transports share the same bridge, so a host connected over USB (Artisan,
 * TC4) and a host connected over BLE (HiBean) see the same roaster data and the
 * same commanded heat/fan state at the same time.
 */
#include "sdkconfig.h"

#if CONFIG_CUBEAN_BLE_ENABLE || CONFIG_CUBEAN_USB_SERIAL_ENABLE

#include <cstring>
#include <memory>

#include "cubean_ble_stream.hpp"
#include "cubean_curve_button.hpp"
#include "cubean_status_led_app.hpp"
#include "cubean_tc4_bridge.hpp"
#include "cubean_pid.hpp"
#include "cubean_pid_loop.hpp"
#include "cubean_uart_interface.hpp"
#if CONFIG_CUBEAN_USB_SERIAL_ENABLE
#include "cubean_usb_serial_stream.hpp"
#endif
#include "esp_log.h"

namespace
{
const char *TAG = "cubean_tc4_app";

std::unique_ptr<cubean::CubeanUartInterface> g_uart;
std::unique_ptr<cubean::BleStream> g_ble;
#if CONFIG_CUBEAN_USB_SERIAL_ENABLE
std::unique_ptr<cubean::UsbSerialStream> g_usb;
#endif
std::unique_ptr<cubean::Tc4Bridge> g_bridge;
std::unique_ptr<cubean::PidController> g_pid;
std::unique_ptr<cubean::PidLoop> g_pid_loop;
std::unique_ptr<cubean::CurveButton> g_curve_button;
} // namespace

extern "C" void cubean_bridge_demo_start(void)
{
    cubean::CubeanUartConfig uart_config;
#if defined(CONFIG_CUBEAN_UART_MODE_MONITOR)
    uart_config.mode = cubean::Mode::MonitorOnly;
#else
    uart_config.mode = cubean::Mode::FullControl;
#endif

#if defined(CONFIG_CUBEAN_ROASTSIM_ENABLE)
    // No hardware: the mock transport synthesises both the roaster status frames
    // and the factory-panel control frames. This feeds every enabled host
    // transport (BLE and/or USB), so either host sees the synthetic profile.
    uart_config.transport = cubean::Transport::Mock;
    uart_config.mock_interval_ms = CONFIG_CUBEAN_ROASTSIM_INTERVAL_MS;
#if defined(CONFIG_CUBEAN_ROASTSIM_PROFILE_HOT_START)
    uart_config.mock_scenario = cubean::MockScenario::HotStart;
#elif defined(CONFIG_CUBEAN_ROASTSIM_PROFILE_DROP)
    uart_config.mock_scenario = cubean::MockScenario::Drop;
#elif defined(CONFIG_CUBEAN_ROASTSIM_PROFILE_HOT_CHARGE)
    uart_config.mock_scenario = cubean::MockScenario::HotCharge;
#elif defined(CONFIG_CUBEAN_ROASTSIM_PROFILE_LEGACY_RAMP)
    uart_config.mock_scenario = cubean::MockScenario::LegacyRamp;
#elif defined(CONFIG_CUBEAN_ROASTSIM_PROFILE_NORMAL_PREHEAT)
    uart_config.mock_scenario = cubean::MockScenario::NormalPreheat;
#else
    uart_config.mock_scenario = cubean::MockScenario::FullRoast;
#endif
    uart_config.mock_rate_c_per_s = static_cast<float>(CONFIG_CUBEAN_ROASTSIM_RATE_DECI_C_PER_S) / 10.0f;
    uart_config.mock_emit_panel = CONFIG_CUBEAN_ROASTSIM_EMIT_PANEL;
    // The legacy profile keeps its original ping-pong behaviour; the scenario
    // profiles hold at their target so the published temperature never jumps.
    uart_config.mock_loop = (uart_config.mock_scenario == cubean::MockScenario::LegacyRamp);
#else
    // Hardware roaster link: use the configured UART pins/ports (the Cubean
    // board preset supplies the defaults; every value stays overridable).
    // GPIO44 always receives the roaster's Tx stream (UART0 RX); GPIO43 is the
    // roaster TX line in full-control mode or the panel Tx tap in monitor-only
    // mode. All pins remain configurable for custom wiring.
    uart_config.transport = cubean::Transport::Pins;
    uart_config.tx_gpio = CONFIG_CUBEAN_UART_TX_GPIO;
    uart_config.rx_gpio = CONFIG_CUBEAN_UART_RX_GPIO;
    uart_config.serial_port = CONFIG_CUBEAN_UART_PORT;
    uart_config.baud_rate = CONFIG_CUBEAN_UART_BAUD_RATE;
#if defined(CONFIG_CUBEAN_UART_MODE_MONITOR)
    uart_config.panel_rx_gpio = CONFIG_CUBEAN_UART_PANEL_RX_GPIO;
    uart_config.panel_serial_port = CONFIG_CUBEAN_UART_PANEL_PORT;
    ESP_LOGI(TAG, "roaster UART%d RX=GPIO%d (monitor-only), panel UART%d RX=GPIO%d", uart_config.serial_port,
             uart_config.rx_gpio, uart_config.panel_serial_port, uart_config.panel_rx_gpio);
#else
    ESP_LOGI(TAG, "roaster UART%d TX=GPIO%d RX=GPIO%d", uart_config.serial_port, uart_config.tx_gpio,
             uart_config.rx_gpio);
#endif
#endif

    g_uart = cubean::CubeanUartInterface::create(uart_config);
    if (!g_uart)
    {
        ESP_LOGE(TAG, "failed to construct the Cubean UART interface");
        return;
    }

    // BLE transport (optional).
#if CONFIG_CUBEAN_BLE_ENABLE
    cubean::BleStreamConfig ble_config;
    std::strncpy(ble_config.device_name, CONFIG_CUBEAN_BLE_DEVICE_NAME, sizeof(ble_config.device_name) - 1);
    ble_config.preferred_mtu = CONFIG_CUBEAN_BLE_PREFERRED_MTU;
    g_ble = cubean::BleStream::create(ble_config);
    if (!g_ble)
    {
        ESP_LOGW(TAG, "BLE stream unavailable; continuing without BLE");
    }
#endif

    // USB-Serial/JTAG transport (optional).
#if CONFIG_CUBEAN_USB_SERIAL_ENABLE
    cubean::UsbSerialConfig usb_config;
    usb_config.rx_buffer_size = CONFIG_CUBEAN_USB_SERIAL_RX_BUFFER_SIZE;
    usb_config.tx_buffer_size = CONFIG_CUBEAN_USB_SERIAL_TX_BUFFER_SIZE;
    // Outbound line queue drained by the stream's own TX task (the driver's TX
    // ring is a separate buffer); matching sizes keeps both ends in step.
    usb_config.tx_queue_size = CONFIG_CUBEAN_USB_SERIAL_TX_BUFFER_SIZE;
    g_usb = cubean::UsbSerialStream::create(usb_config);
    if (!g_usb)
    {
        ESP_LOGW(TAG, "USB-Serial transport unavailable; continuing without it");
    }
#endif

    cubean::ITc4Transport *first = nullptr;
    if (g_ble)
    {
        first = g_ble.get();
    }
#if CONFIG_CUBEAN_USB_SERIAL_ENABLE
    if (first == nullptr && g_usb)
    {
        first = g_usb.get();
    }
#endif
    if (first == nullptr)
    {
        ESP_LOGE(TAG, "no TC4 transport available (BLE and USB both unavailable)");
        return;
    }

    // The status LED is roaster-facing: it reacts to roaster data, BLE connect
    // state, and Artisan request/response activity. nullptr is fine when the
    // LED is disabled.

    cubean::Tc4BridgeConfig bridge_config;
#if defined(CONFIG_CUBEAN_ROASTSIM_ENABLE)
    // Make the polled-vs-stream decision exactly as a real BLE build does, so
    // the simulator behaves like production: strictly polled (HiBean writes
    // READ) unless CONFIG_CUBEAN_BLE_STREAM_INTERVAL_MS opts into streaming.
    // The mock frame cadence stays CONFIG_CUBEAN_ROASTSIM_INTERVAL_MS. The mock
    // panel frame supplies the LOW/HIGH family nibble, so decoding stays on the
    // normal panel-authoritative path rather than forcing one curve.
#if CONFIG_CUBEAN_BLE_ENABLE
    bridge_config.stream_status = CONFIG_CUBEAN_BLE_STREAM_INTERVAL_MS > 0;
    bridge_config.stream_interval_ms = CONFIG_CUBEAN_BLE_STREAM_INTERVAL_MS > 0 ? CONFIG_CUBEAN_BLE_STREAM_INTERVAL_MS
                                                                                : CONFIG_CUBEAN_ROASTSIM_INTERVAL_MS;
#else
    // No BLE in this build (e.g. QEMU): the USB-Serial/Artisan link is poll-only.
    bridge_config.stream_status = false;
    bridge_config.stream_interval_ms = CONFIG_CUBEAN_ROASTSIM_INTERVAL_MS;
#endif
    bridge_config.curve = cubean::TemperatureCurve::Auto;
    bridge_config.use_panel_curve = true;
#elif CONFIG_CUBEAN_BLE_ENABLE
    bridge_config.stream_status = CONFIG_CUBEAN_BLE_STREAM_INTERVAL_MS > 0;
    bridge_config.stream_interval_ms = CONFIG_CUBEAN_BLE_STREAM_INTERVAL_MS;
#endif
    bridge_config.unit = cubean::TemperatureUnit::Celsius;
    bridge_config.initial_command.family_state.family = cubean::RoasterFamily::Low;
    bridge_config.initial_command.family_state.state = cubean::RoasterState::Idle;

    g_bridge = std::make_unique<cubean::Tc4Bridge>(*g_uart, *first, bridge_config);
    if (g_ble && first != g_ble.get())
    {
        g_bridge->attach_transport(*g_ble);
    }
#if CONFIG_CUBEAN_USB_SERIAL_ENABLE
    if (g_usb && first != g_usb.get())
    {
        g_bridge->attach_transport(*g_usb);
    }
#endif

    // The status LED is roaster-facing: it reacts to roaster data, BLE connect
    // state, and Artisan request/response activity. nullptr is fine when the
    // LED is disabled.
    g_bridge->attach_status_indicator(cubean::status_indicator());
    g_bridge->start();

#if CONFIG_CUBEAN_CURVE_BUTTON_ENABLE
    // The ESP32-S3-Zero BOOT/"B" button (GPIO0) toggles the temperature decode
    // curve between HIGH (upper range) and LOW. The first press forces HIGH,
    // which fixes a roaster that is already hot when the firmware boots.
    cubean::CurveButtonConfig button_config;
    button_config.gpio = CONFIG_CUBEAN_CURVE_BUTTON_GPIO;
    button_config.poll_ms = CONFIG_CUBEAN_CURVE_BUTTON_POLL_MS;
    button_config.debounce_ms = CONFIG_CUBEAN_CURVE_BUTTON_DEBOUNCE_MS;
    g_curve_button = cubean::CurveButton::create(button_config, *g_bridge);
    if (!g_curve_button->start())
    {
        ESP_LOGW(TAG, "curve button unavailable; temperature curve stays automatic");
        g_curve_button.reset();
    }
#endif

    // PID temperature control. The controller starts in manual mode, so the loop
    // is inert until a client sends PID;ON. It reads the bridge's cached bean
    // temperature and applies heat through the bridge's control frames.
    g_pid = std::make_unique<cubean::PidController>();
    g_bridge->attach_pid(g_pid.get());
    g_pid_loop = std::make_unique<cubean::PidLoop>(*g_pid, *g_bridge, *g_bridge);

    // Start the host transports before the roaster link so clients can connect
    // even if the UART bring-up fails.
    if (g_ble && !g_ble->start())
    {
        ESP_LOGE(TAG, "failed to start the BLE stream");
    }
#if CONFIG_CUBEAN_USB_SERIAL_ENABLE
    if (g_usb && !g_usb->start())
    {
        ESP_LOGE(TAG, "failed to start the USB-Serial/JTAG transport");
    }
#endif

    const bool uart_started = g_uart->start(uart_config);
    if (!uart_started)
    {
        ESP_LOGW(TAG, "Cubean UART interface failed to start; transports stay up but no roaster data will flow");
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

    ESP_LOGI(TAG, "TC4 bridge started (mode %s)",
             uart_config.mode == cubean::Mode::MonitorOnly ? "monitor-only" : "full-control");
    if (g_ble)
    {
        ESP_LOGI(TAG, "  BLE transport active");
    }
#if CONFIG_CUBEAN_USB_SERIAL_ENABLE
    if (g_usb)
    {
        ESP_LOGI(TAG, "  USB-Serial/JTAG transport active");
    }
#endif
}

#endif // CONFIG_CUBEAN_BLE_ENABLE || CONFIG_CUBEAN_USB_SERIAL_ENABLE
