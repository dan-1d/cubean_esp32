/*
 * Optional bring-up demo for the Cubean UART interface.
 *
 * Compiled only when CONFIG_CUBEAN_UART_ENABLE_DEMO is set (see Kconfig). It
 * constructs the interface from Kconfig defaults, logs received roaster frames
 * and otherwise leaves send timing to the application. Exposes a C-callable
 * entry point so app_main() can start it.
 */
#include "sdkconfig.h"

#if CONFIG_CUBEAN_UART_ENABLE_DEMO

#include <memory>

#include "cubean_uart_interface.hpp"
#include "esp_log.h"

namespace
{
const char *TAG = "cubean_uart";

class LoggingListener : public cubean::IFrameListener
{
  public:
    void on_roaster_frame(const cubean::RoasterToControllerFrame &frame) override
    {
        ESP_LOGI(TAG, "RX temperature_raw=%u reserved=%02X %02X %02X %02X", frame.temperature_raw,
                 frame.reserved_bytes[0], frame.reserved_bytes[1], frame.reserved_bytes[2], frame.reserved_bytes[3]);
    }
};

LoggingListener g_listener;
std::unique_ptr<cubean::CubeanUartInterface> g_interface;
} // namespace

extern "C" void cubean_uart_demo_start(void)
{
    cubean::CubeanUartConfig config;

#if defined(CONFIG_CUBEAN_UART_TRANSPORT_PINS)
    config.transport = cubean::Transport::Pins;
    config.tx_gpio = CONFIG_CUBEAN_UART_TX_GPIO;
    config.rx_gpio = CONFIG_CUBEAN_UART_RX_GPIO;
#else
    config.transport = cubean::Transport::SerialPort;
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
    ESP_LOGI(TAG, "Cubean UART interface started");
}

#endif // CONFIG_CUBEAN_UART_ENABLE_DEMO
