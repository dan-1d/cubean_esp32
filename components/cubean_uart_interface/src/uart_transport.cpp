/*
 * UART driver + FreeRTOS RX task implementation for the Cubean roaster link.
 *
 * Uses the ESP-IDF UART driver (event queue + uart_read_bytes) and delivers
 * validated RoasterToControllerFrame objects to the registered listener.
 */
#include "uart_transport.hpp"

#include <algorithm>
#include <array>
#include <vector>

#include "driver/uart.h"
#include "esp_idf_version.h"
#include "esp_log.h"

namespace cubean
{
namespace
{
const char *TAG = "cubean_uart";

uart_word_length_t to_word_length(DataBits bits)
{
    switch (bits)
    {
    case DataBits::Five:
        return UART_DATA_5_BITS;
    case DataBits::Six:
        return UART_DATA_6_BITS;
    case DataBits::Seven:
        return UART_DATA_7_BITS;
    case DataBits::Eight:
    default:
        return UART_DATA_8_BITS;
    }
}

uart_parity_t to_parity(Parity parity)
{
    switch (parity)
    {
    case Parity::Even:
        return UART_PARITY_EVEN;
    case Parity::Odd:
        return UART_PARITY_ODD;
    case Parity::Disabled:
    default:
        return UART_PARITY_DISABLE;
    }
}

uart_stop_bits_t to_stop_bits(StopBits bits)
{
    switch (bits)
    {
    case StopBits::Two:
        return UART_STOP_BITS_2;
    case StopBits::OnePointFive:
        return UART_STOP_BITS_1_5;
    case StopBits::One:
    default:
        return UART_STOP_BITS_1;
    }
}

uart_sclk_t to_source_clock()
{
#if defined(ESP_IDF_VERSION_MAJOR) && (ESP_IDF_VERSION_MAJOR >= 5)
    return UART_SCLK_DEFAULT;
#else
    return UART_SCLK_APB;
#endif
}

} // namespace

bool UartTransportBase::start(const CubeanUartConfig &config)
{
    if (running_)
    {
        return true;
    }

    config_ = config;
    port_ = config.serial_port;
    const uart_port_t port = static_cast<uart_port_t>(port_);

    uart_config_t uart_cfg = {};
    uart_cfg.baud_rate = config.baud_rate;
    uart_cfg.data_bits = to_word_length(config.data_bits);
    uart_cfg.parity = to_parity(config.parity);
    uart_cfg.stop_bits = to_stop_bits(config.stop_bits);
    uart_cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    uart_cfg.rx_flow_ctrl_thresh = 0;
    uart_cfg.source_clk = to_source_clock();

    esp_err_t err = uart_param_config(port, &uart_cfg);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "uart_param_config(UART%d) failed: %s", port_, esp_err_to_name(err));
        return false;
    }

    if (!configure_pins(port_, config))
    {
        ESP_LOGE(TAG, "transport pin configuration failed for UART%d", port_);
        return false;
    }

    err = uart_driver_install(port, config.rx_buffer_size, config.tx_buffer_size, config.event_queue_size,
                              &event_queue_, 0);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "uart_driver_install(UART%d) failed: %s", port_, esp_err_to_name(err));
        event_queue_ = nullptr;
        return false;
    }

    parser_.reset();
    exited_ = false;
    running_ = true;

    if (xTaskCreate(rx_task_entry, "cubean_uart", static_cast<uint32_t>(config.task_stack_size), this,
                    static_cast<UBaseType_t>(config.task_priority), &task_) != pdPASS)
    {
        ESP_LOGE(TAG, "failed to create UART RX task");
        running_ = false;
        task_ = nullptr;
        uart_driver_delete(port);
        event_queue_ = nullptr;
        return false;
    }

    ESP_LOGI(TAG, "started on UART%d at %d baud", port_, config.baud_rate);
    return true;
}

void UartTransportBase::stop()
{
    if (!running_ && task_ == nullptr && event_queue_ == nullptr)
    {
        return;
    }

    running_ = false;

    // Let the RX task observe running_ == false and exit on its own. It sets
    // exited_ (volatile) just before self-deleting.
    for (int i = 0; i < 100 && !exited_; ++i)
    {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (!exited_ && task_ != nullptr)
    {
        // Task did not exit in time; force-delete it.
        vTaskDelete(task_);
    }
    task_ = nullptr;

    if (event_queue_ != nullptr)
    {
        uart_driver_delete(static_cast<uart_port_t>(port_));
        event_queue_ = nullptr;
    }
    parser_.reset();
}

bool UartTransportBase::send(const ControllerToRoasterFrame &frame)
{
    if (!running_)
    {
        return false;
    }

    const auto bytes = frame.serialize();
    const uart_port_t port = static_cast<uart_port_t>(port_);
    const int written = uart_write_bytes(port, bytes.data(), bytes.size());
    if (written != static_cast<int>(bytes.size()))
    {
        ESP_LOGE(TAG, "uart_write_bytes wrote %d of %u bytes", written, static_cast<unsigned>(bytes.size()));
        return false;
    }
    return uart_wait_tx_done(port, pdMS_TO_TICKS(100)) == ESP_OK;
}

void UartTransportBase::rx_task_entry(void *arg)
{
    static_cast<UartTransportBase *>(arg)->rx_loop();
    vTaskDelete(nullptr);
}

void UartTransportBase::rx_loop()
{
    const uart_port_t port = static_cast<uart_port_t>(port_);
    uart_event_t event = {};
    std::array<std::uint8_t, 256> buffer = {};

    while (running_)
    {
        if (xQueueReceive(event_queue_, &event, pdMS_TO_TICKS(100)) != pdTRUE)
        {
            continue;
        }

        switch (event.type)
        {
        case UART_DATA:
        {
            std::size_t remaining = event.size;
            while (remaining > 0 && running_)
            {
                const std::size_t chunk = std::min(remaining, buffer.size());
                const int read = uart_read_bytes(port, buffer.data(), chunk, pdMS_TO_TICKS(20));
                if (read <= 0)
                {
                    break;
                }
                process_bytes(buffer.data(), static_cast<std::size_t>(read));
                remaining -= static_cast<std::size_t>(read);
            }
            break;
        }
        case UART_FIFO_OVF:
        case UART_BUFFER_FULL:
            ESP_LOGW(TAG, "UART RX overflow on UART%d, flushing", port_);
            uart_flush_input(port);
            xQueueReset(event_queue_);
            parser_.reset();
            break;
        case UART_PARITY_ERR:
        case UART_FRAME_ERR:
            parser_.reset();
            break;
        default:
            break;
        }
    }

    exited_ = true;
}

void UartTransportBase::process_bytes(const std::uint8_t *data, std::size_t len)
{
    std::vector<std::array<std::uint8_t, FRAME_LEN>> frames;
    parser_.feed(data, len, frames);

    if (listener_ == nullptr)
    {
        return;
    }

    for (const auto &raw : frames)
    {
        const auto frame = RoasterToControllerFrame::parse(raw);
        if (frame)
        {
            listener_->on_roaster_frame(*frame);
        }
    }
}

bool HardwareUartInterface::configure_pins(int port, const CubeanUartConfig &config)
{
    return uart_set_pin(static_cast<uart_port_t>(port), config.tx_gpio, config.rx_gpio, UART_PIN_NO_CHANGE,
                        UART_PIN_NO_CHANGE) == ESP_OK;
}

bool QemuUartInterface::configure_pins(int port, const CubeanUartConfig &config)
{
    // QEMU binds the emulated UART to a serial chardev; the GPIO matrix is not
    // emulated, so pin assignment is intentionally skipped.
    (void)port;
    (void)config;
    return true;
}

} // namespace cubean
