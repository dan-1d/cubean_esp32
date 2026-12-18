/*
 * Optional bring-up demo for the Cubean roaster link.
 *
 * Compiled only when CONFIG_CUBEAN_UART_ENABLE_DEMO is set (see
 * components/cubean_uart_interface/Kconfig). It constructs the UART interface
 * from the Kconfig defaults, converts every received roaster frame into
 * engineering units with cubean_metric_handler and logs the decoded bean
 * temperature together with the raw 11-byte frame. In monitor-only mode it also
 * logs the control frames tapped from the factory panel line. Send timing stays
 * with the application, so the demo never transmits.
 *
 * It lives in the application component because it composes two components:
 * cubean_uart_interface owns the UART link and cubean_metric_handler converts
 * its frames into metrics (and already depends on the interface, so the demo
 * cannot live inside the interface component without a dependency cycle).
 */
#include "sdkconfig.h"

#if CONFIG_CUBEAN_UART_ENABLE_DEMO

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "cubean_metric_handler.hpp"
#include "cubean_uart_interface.hpp"
#include "esp_log.h"

namespace
{
const char *TAG = "cubean_uart";

// "FE EF ...": three characters ("XX ") per frame byte plus the terminator.
constexpr std::size_t FRAME_HEX_LEN = cubean::FRAME_LEN * 3 + 1;

using FrameHex = std::array<char, FRAME_HEX_LEN>;

// Render the full 11-byte frame (header, payload, markers, checksum) as hex.
FrameHex format_frame(const std::array<std::uint8_t, cubean::FRAME_LEN> &frame)
{
    constexpr char HEX_DIGITS[] = "0123456789ABCDEF";

    FrameHex hex{};
    std::size_t pos = 0;
    for (std::size_t i = 0; i < frame.size(); ++i)
    {
        if (i != 0)
        {
            hex[pos++] = ' ';
        }
        hex[pos++] = HEX_DIGITS[frame[i] >> 4];
        hex[pos++] = HEX_DIGITS[frame[i] & 0x0F];
    }
    return hex;
}

/*
 * Decodes each received frame into metrics and logs the result: the bean
 * temperature in degrees Celsius (LOW/HIGH family curve chosen by the metric
 * handler) plus the raw frame it came from. In monitor-only mode the factory
 * panel's control frames are logged as well.
 */
class LoggingListener : public cubean::IFrameListener
{
  public:
    void on_roaster_frame(const cubean::RoasterToControllerFrame &frame) override
    {
        now_ms_ += 200; // reference/roaster frame cadence
        const cubean::RoasterMetrics metrics = handler_.to_metrics(frame, now_ms_);
        const FrameHex hex = format_frame(frame.raw);

        ESP_LOGI(TAG, "RX bean_temp=%.1f C (family=%u source=%u) temperature_raw=0x%04X frame=%s", metrics.bean_temp_c,
                 static_cast<unsigned>(metrics.family), static_cast<unsigned>(metrics.source),
                 static_cast<unsigned>(frame.temperature_raw), hex.data());
    }

    // Monitor-only: the factory panel's command stream, tapped on UART1 RX (GPIO43).
    void on_control_frame(const cubean::ControllerToRoasterFrame &frame) override
    {
        // The panel's family nibble selects the decode curve while it is fresh.
        handler_.set_panel_family(cubean::classify_temperature_family(static_cast<std::uint8_t>(frame.family)));
        ESP_LOGI(TAG, "RX panel>hw filter=%u heat=%u fan=%u mode=0x%02X family=0x%02X state=0x%X",
                 static_cast<unsigned>(frame.filter), static_cast<unsigned>(frame.heat),
                 static_cast<unsigned>(frame.fan), static_cast<unsigned>(frame.mode),
                 static_cast<unsigned>(frame.family), static_cast<unsigned>(frame.state));
    }

  private:
    cubean::MetricHandler handler_;
    std::uint32_t now_ms_ = 0;
};

LoggingListener g_listener;
std::unique_ptr<cubean::CubeanUartInterface> g_interface;
} // namespace

extern "C" void cubean_uart_demo_start(void)
{
    cubean::CubeanUartConfig config;

#if defined(CONFIG_CUBEAN_UART_MODE_MONITOR)
    config.mode = cubean::Mode::MonitorOnly;
#else
    config.mode = cubean::Mode::FullControl;
#endif

#if defined(CONFIG_CUBEAN_UART_TRANSPORT_PINS)
    config.transport = cubean::Transport::Pins;
    config.tx_gpio = CONFIG_CUBEAN_UART_TX_GPIO;
    config.rx_gpio = CONFIG_CUBEAN_UART_RX_GPIO;
#if defined(CONFIG_CUBEAN_UART_MODE_MONITOR)
    config.panel_rx_gpio = CONFIG_CUBEAN_UART_PANEL_RX_GPIO;
#endif
#else
    config.transport = cubean::Transport::SerialPort;
#endif

#if defined(CONFIG_CUBEAN_UART_MODE_MONITOR)
    config.panel_serial_port = CONFIG_CUBEAN_UART_PANEL_PORT;
#endif

    config.serial_port = CONFIG_CUBEAN_UART_PORT;
    config.baud_rate = CONFIG_CUBEAN_UART_BAUD_RATE;

#if defined(CONFIG_CUBEAN_UART_PARITY_EVEN)
    config.parity = cubean::Parity::Even;
#elif defined(CONFIG_CUBEAN_UART_PARITY_ODD)
    config.parity = cubean::Parity::Odd;
#else
    config.parity = cubean::Parity::Disabled;
#endif

#if defined(CONFIG_CUBEAN_UART_STOP_BITS_2)
    config.stop_bits = cubean::StopBits::Two;
#elif defined(CONFIG_CUBEAN_UART_STOP_BITS_1_5)
    config.stop_bits = cubean::StopBits::OnePointFive;
#else
    config.stop_bits = cubean::StopBits::One;
#endif

    g_interface = cubean::CubeanUartInterface::create(config);
    g_interface->set_listener(&g_listener);
    if (!g_interface->start(config))
    {
        ESP_LOGE(TAG, "failed to start the Cubean UART interface");
        g_interface.reset();
        return;
    }

    if (config.mode == cubean::Mode::MonitorOnly)
    {
        ESP_LOGI(TAG, "Cubean UART interface started in monitor-only mode (roaster RX on UART%d, panel RX on UART%d)",
                 config.serial_port, config.panel_serial_port);
    }
    else
    {
        ESP_LOGI(TAG, "Cubean UART interface started in full-control mode (roaster RX/TX on UART%d)",
                 config.serial_port);
    }
}

#endif // CONFIG_CUBEAN_UART_ENABLE_DEMO
