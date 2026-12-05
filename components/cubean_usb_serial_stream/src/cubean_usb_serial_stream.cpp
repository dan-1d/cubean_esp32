/*
 * Native USB-Serial/JTAG implementation of the direct host TC4 link.
 *
 * Uses the ESP-IDF usb_serial_jtag driver (GPIO19/20, exposed to the host as a
 * CDC-ACM serial port) instead of a UART controller. The RX task forwards raw
 * bytes to the listener from its own context; the bridge does the TC4 line
 * framing and command parsing.
 */
#include "cubean_usb_serial_stream.hpp"

#include "sdkconfig.h"

#if defined(CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED)

#include <array>

#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace cubean
{
namespace
{
const char *TAG = "cubean_usb";

// Read granularity of the RX task; the driver blocks up to 100 ms per call, so
// this only bounds the per-wakeup batch size.
constexpr std::size_t READ_CHUNK = 256;
} // namespace

class UsbSerialJtagStream : public UsbSerialStream
{
  public:
    explicit UsbSerialJtagStream(const UsbSerialConfig &config) : config_(config)
    {
    }

    ~UsbSerialJtagStream() override
    {
        stop();
    }

    bool start() override;
    void stop() override;

    bool ready() const override
    {
        return running_ && usb_serial_jtag_is_connected();
    }

    bool send(const std::uint8_t *data, std::size_t len) override;

    void set_listener(ITc4TransportListener *listener) override
    {
        listener_ = listener;
    }

  private:
    static void task_entry(void *arg)
    {
        static_cast<UsbSerialJtagStream *>(arg)->loop();
        vTaskDelete(nullptr);
    }

    void loop();
    void poll_connection();

    UsbSerialConfig config_;
    ITc4TransportListener *listener_ = nullptr;
    TaskHandle_t task_ = nullptr;
    volatile bool running_ = false;
    volatile bool exited_ = false;
    bool was_connected_ = false;
};

bool UsbSerialJtagStream::start()
{
    if (running_)
    {
        return true;
    }

    usb_serial_jtag_driver_config_t driver_config = {};
    driver_config.rx_buffer_size = config_.rx_buffer_size;
    driver_config.tx_buffer_size = config_.tx_buffer_size;

    const esp_err_t err = usb_serial_jtag_driver_install(&driver_config);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG,
                 "usb_serial_jtag_driver_install failed: %s "
                 "(is the USB-Serial/JTAG console still enabled?)",
                 esp_err_to_name(err));
        return false;
    }

    exited_ = false;
    running_ = true;
    if (xTaskCreate(task_entry, "cubean_usb_rx", config_.task_stack_size, this, config_.task_priority, &task_) !=
        pdPASS)
    {
        ESP_LOGE(TAG, "failed to create the USB-Serial/JTAG RX task");
        running_ = false;
        task_ = nullptr;
        (void)usb_serial_jtag_driver_uninstall();
        return false;
    }

    ESP_LOGI(TAG, "USB-Serial/JTAG TC4 link started (host sees /dev/ttyACM* or a COM port)");
    return true;
}

void UsbSerialJtagStream::stop()
{
    if (!running_ && task_ == nullptr)
    {
        return;
    }

    running_ = false;
    for (int i = 0; i < 100 && !exited_; ++i)
    {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (!exited_ && task_ != nullptr)
    {
        vTaskDelete(task_);
    }
    task_ = nullptr;

    (void)usb_serial_jtag_driver_uninstall();
    exited_ = false;
    was_connected_ = false;
}

bool UsbSerialJtagStream::send(const std::uint8_t *data, std::size_t len)
{
    if (!running_ || data == nullptr || len == 0 || !usb_serial_jtag_is_connected())
    {
        return false;
    }

    std::size_t sent = 0;
    while (sent < len)
    {
        const int written = usb_serial_jtag_write_bytes(data + sent, len - sent, pdMS_TO_TICKS(100));
        if (written <= 0)
        {
            return false;
        }
        sent += static_cast<std::size_t>(written);
    }
    return usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(100)) == ESP_OK;
}

void UsbSerialJtagStream::poll_connection()
{
    const bool connected = usb_serial_jtag_is_connected();
    if (connected == was_connected_)
    {
        return;
    }
    was_connected_ = connected;

    if (listener_ == nullptr)
    {
        return;
    }

    if (connected)
    {
        // Artisan polls with READ; do not push a status line on connect.
        ESP_LOGI(TAG, "host opened the USB-Serial/JTAG port (polled TC4)");
        listener_->on_connect();
    }
    else
    {
        ESP_LOGW(TAG, "host closed the USB-Serial/JTAG port");
        listener_->on_disconnect();
    }
}

void UsbSerialJtagStream::loop()
{
    std::array<std::uint8_t, READ_CHUNK> buffer = {};

    while (running_)
    {
        poll_connection();

        const int read = usb_serial_jtag_read_bytes(buffer.data(), buffer.size(), pdMS_TO_TICKS(100));
        if (read > 0 && listener_ != nullptr)
        {
            listener_->on_command(buffer.data(), static_cast<std::size_t>(read));
        }
    }

    exited_ = true;
}

std::unique_ptr<UsbSerialStream> UsbSerialStream::create(const UsbSerialConfig &config)
{
    return std::make_unique<UsbSerialJtagStream>(config);
}

} // namespace cubean

#else // USB-Serial/JTAG not available on this target: null factory.

namespace cubean
{

std::unique_ptr<UsbSerialStream> UsbSerialStream::create(const UsbSerialConfig &config)
{
    (void)config;
    return nullptr;
}

} // namespace cubean

#endif // CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED
