/*
 * UART driver + FreeRTOS RX task implementation for the Cubean roaster link.
 *
 * Uses the ESP-IDF UART driver (event queue + uart_read_bytes) and delivers
 * validated frame objects to the registered listener. Each UART is wrapped in
 * a UartRxChannel (driver + queue + task + deframer); full-control mode runs
 * one channel (roaster RX/TX), monitor-only mode runs two (roaster RX + panel
 * RX).
 */
#include "uart_transport.hpp"

#include <algorithm>
#include <array>
#include <utility>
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

bool UartRxChannel::start(const char *task_name, int port, const CubeanUartConfig &config, int rx_buffer_size,
                          int tx_buffer_size, const PinBinder &bind_pins, FrameCallback on_frame)
{
    if (running_)
    {
        return true;
    }

    port_ = port;
    on_frame_ = std::move(on_frame);
    const uart_port_t uart_port = static_cast<uart_port_t>(port_);

    uart_config_t uart_cfg = {};
    uart_cfg.baud_rate = config.baud_rate;
    uart_cfg.data_bits = to_word_length(config.data_bits);
    uart_cfg.parity = to_parity(config.parity);
    uart_cfg.stop_bits = to_stop_bits(config.stop_bits);
    uart_cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    uart_cfg.rx_flow_ctrl_thresh = 0;
    uart_cfg.source_clk = to_source_clock();

    esp_err_t err = uart_param_config(uart_port, &uart_cfg);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "uart_param_config(UART%d) failed: %s", port_, esp_err_to_name(err));
        return false;
    }

    if (!bind_pins(port_))
    {
        ESP_LOGE(TAG, "pin configuration failed for UART%d", port_);
        return false;
    }

    err = uart_driver_install(uart_port, rx_buffer_size, tx_buffer_size, config.event_queue_size, &event_queue_, 0);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "uart_driver_install(UART%d) failed: %s", port_, esp_err_to_name(err));
        event_queue_ = nullptr;
        return false;
    }

    parser_.reset();
    exited_ = false;
    running_ = true;

    if (xTaskCreate(task_entry, task_name, static_cast<uint32_t>(config.task_stack_size), this,
                    static_cast<UBaseType_t>(config.task_priority), &task_) != pdPASS)
    {
        ESP_LOGE(TAG, "failed to create the %s RX task", task_name);
        running_ = false;
        task_ = nullptr;
        uart_driver_delete(uart_port);
        event_queue_ = nullptr;
        return false;
    }

    ESP_LOGI(TAG, "%s RX listening on UART%d at %d baud", task_name, port_, config.baud_rate);
    return true;
}

bool UartTransportBase::start(const CubeanUartConfig &config)
{
    if (roaster_rx_.running())
    {
        return true;
    }

    config_ = config;
    port_ = config.serial_port;
    can_transmit_ = (config.mode == Mode::FullControl);
    tx_disabled_warned_ = false;

    if (config.mode == Mode::MonitorOnly && config.panel_serial_port == port_)
    {
        ESP_LOGE(TAG, "monitor-only mode needs two UARTs, but the panel port equals the roaster port (%d)", port_);
        return false;
    }

    // Roaster channel: UART0 RX (GPIO44) in both modes plus TX (GPIO43) in
    // full-control mode (the pin binding hook leaves TX unmapped in monitor-only
    // mode).
    if (!roaster_rx_.start(
            "cubean_uart_rx", port_, config, config.rx_buffer_size, config.tx_buffer_size,
            [this](int port) { return configure_pins(port, config_); },
            [this](const std::array<std::uint8_t, FRAME_LEN> &raw) { dispatch_roaster_frame(raw); }))
    {
        ESP_LOGE(TAG, "failed to start the roaster RX channel on UART%d", port_);
        return false;
    }

    if (config.mode == Mode::MonitorOnly)
    {
        // Panel channel: GPIO43 tapped as a second, RX-only line. No TX buffer.
        const int panel_buffer = config.panel_rx_buffer_size > 0 ? config.panel_rx_buffer_size : config.rx_buffer_size;
        if (!panel_rx_.start(
                "cubean_uart_pnl", config.panel_serial_port, config, panel_buffer, 0,
                [this](int port) { return configure_panel_pins(port, config_); },
                [this](const std::array<std::uint8_t, FRAME_LEN> &raw) { dispatch_panel_frame(raw); }))
        {
            ESP_LOGE(TAG, "failed to start the panel RX channel on UART%d", config.panel_serial_port);
            roaster_rx_.stop();
            return false;
        }
    }

    if (config.mode == Mode::MonitorOnly)
    {
        ESP_LOGI(TAG, "monitor-only mode: roaster RX on UART%d, panel RX on UART%d (TX disabled)", port_,
                 config.panel_serial_port);
    }
    else
    {
        ESP_LOGI(TAG, "full-control mode: roaster RX/TX on UART%d", port_);
    }
    return true;
}

void UartRxChannel::stop()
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
    on_frame_ = nullptr;
    port_ = -1;
}

void UartTransportBase::stop()
{
    // Panel first: it was started last and depends on the roaster channel only
    // for bookkeeping, so tearing it down first keeps the order symmetric.
    panel_rx_.stop();
    roaster_rx_.stop();
    tx_disabled_warned_ = false;
}

bool UartTransportBase::send(const ControllerToRoasterFrame &frame)
{
    if (!can_transmit_)
    {
        // Monitor-only: the roaster TX line is unassigned (both lines are
        // inputs, one per RX-only UART), so nothing may be driven. Report the
        // misconfiguration once, not per call.
        if (!tx_disabled_warned_)
        {
            ESP_LOGW(TAG, "send() ignored: transmit is disabled in monitor-only mode");
            tx_disabled_warned_ = true;
        }
        return false;
    }

    if (!roaster_rx_.running())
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

void UartRxChannel::task_entry(void *arg)
{
    static_cast<UartRxChannel *>(arg)->loop();
    vTaskDelete(nullptr);
}

void UartRxChannel::loop()
{
    const uart_port_t uart_port = static_cast<uart_port_t>(port_);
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
                const int read = uart_read_bytes(uart_port, buffer.data(), chunk, pdMS_TO_TICKS(20));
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
            uart_flush_input(uart_port);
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

void UartRxChannel::process_bytes(const std::uint8_t *data, std::size_t len)
{
    std::vector<std::array<std::uint8_t, FRAME_LEN>> frames;
    parser_.feed(data, len, frames);

    if (!on_frame_)
    {
        return;
    }

    for (const auto &raw : frames)
    {
        on_frame_(raw);
    }
}

void UartTransportBase::dispatch_roaster_frame(const std::array<std::uint8_t, FRAME_LEN> &raw)
{
    if (listener_ == nullptr)
    {
        return;
    }

    const auto frame = RoasterToControllerFrame::parse(raw);
    if (frame)
    {
        listener_->on_roaster_frame(*frame);
    }
}

void UartTransportBase::dispatch_panel_frame(const std::array<std::uint8_t, FRAME_LEN> &raw)
{
    if (listener_ == nullptr)
    {
        return;
    }

    // Panel frames use the control-frame layout, so the same struct that is
    // serialised for TX decodes them.
    const auto frame = ControllerToRoasterFrame::deserialize(raw);
    if (frame)
    {
        listener_->on_control_frame(*frame);
    }
}

bool HardwareUartInterface::configure_pins(int port, const CubeanUartConfig &config)
{
    if (config.mode == Mode::MonitorOnly)
    {
        // Monitor-only: the roaster channel is UART0 RX-only and always reads the
        // roaster's Tx line on rx_gpio (GPIO44). UART_PIN_NO_CHANGE leaves the TX
        // pin unassigned in the GPIO matrix; the panel tap runs on its own UART.
        return uart_set_pin(static_cast<uart_port_t>(port), UART_PIN_NO_CHANGE, config.rx_gpio, UART_PIN_NO_CHANGE,
                            UART_PIN_NO_CHANGE) == ESP_OK;
    }

    // Full control: ESP32-S3 default UART0 pins, GPIO43 TX / GPIO44 RX.
    return uart_set_pin(static_cast<uart_port_t>(port), config.tx_gpio, config.rx_gpio, UART_PIN_NO_CHANGE,
                        UART_PIN_NO_CHANGE) == ESP_OK;
}

bool HardwareUartInterface::configure_panel_pins(int port, const CubeanUartConfig &config)
{
    // Panel tap is RX only: the factory panel keeps driving the line towards
    // the HW Control, and the ESP32 only listens (UART1 RX = config.panel_rx_gpio,
    // default GPIO43).
    return uart_set_pin(static_cast<uart_port_t>(port), UART_PIN_NO_CHANGE, config.panel_rx_gpio, UART_PIN_NO_CHANGE,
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

bool QemuUartInterface::configure_panel_pins(int port, const CubeanUartConfig &config)
{
    // Same as configure_pins(): the second emulated UART is bound to its own
    // chardev and needs no pin mapping.
    (void)port;
    (void)config;
    return true;
}

} // namespace cubean
