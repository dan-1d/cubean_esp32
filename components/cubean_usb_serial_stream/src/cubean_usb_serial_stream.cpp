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
#include <mutex>
#include <string>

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

// Cap on a command that has not been terminated yet, so a peer that never sends
// CR/LF cannot grow the reassembly buffer without bound.
constexpr std::size_t MAX_PENDING_COMMAND = 256;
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

    // Serialize send() so concurrently generated status lines (e.g. a READ
    // polled on USB while a BLE-triggered reply is also being broadcast) cannot
    // interleave on the TX ring.
    std::mutex send_mutex_;

    // Reassembly buffer for commands that arrive split across USB reads. A host
    // command such as "READ\r\n" can be delivered in two pieces; buffering the
    // trailing partial line until its terminator arrives keeps it parseable.
    std::string line_buffer_;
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
    if (!running_ || data == nullptr || len == 0)
    {
        return false;
    }

    std::lock_guard<std::mutex> lock(send_mutex_);

    // Do not bail out just because usb_serial_jtag_is_connected() momentarily
    // reads false: the host can report a brief disconnect (DTR toggle, hub
    // re-enumeration) while the IN endpoint is still drainable. Attempt the
    // write and let the driver report a real failure. When the port looks
    // closed, use a non-blocking attempt so a missing host cannot stall the
    // caller for hundreds of milliseconds.
    const bool connected = usb_serial_jtag_is_connected();

    std::size_t sent = 0;
    int idle_retries = 0;
    while (sent < len)
    {
        const TickType_t wait = connected ? pdMS_TO_TICKS(100) : 0;
        const int written = usb_serial_jtag_write_bytes(data + sent, len - sent, wait);
        if (written < 0)
        {
            return false; // driver error (not installed / not ready)
        }
        if (written == 0)
        {
            // TX ring full or host not draining; retry briefly before giving up.
            if (++idle_retries > 5)
            {
                return false;
            }
            continue;
        }
        sent += static_cast<std::size_t>(written);
        idle_retries = 0;
    }

    // The bytes are queued by now; a tx-done timeout must not turn a delivered
    // line into a dropped one, so this wait is best-effort only.
    (void)usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(100));
    return true;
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
        listener_->on_connect(*this);
    }
    else
    {
        ESP_LOGW(TAG, "host closed the USB-Serial/JTAG port");
        listener_->on_disconnect(*this);
    }
}

void UsbSerialJtagStream::loop()
{
    std::array<std::uint8_t, READ_CHUNK> buffer = {};

    while (running_)
    {
        poll_connection();

        const int read = usb_serial_jtag_read_bytes(buffer.data(), buffer.size(), pdMS_TO_TICKS(100));

        if (read > 0)
        {
            line_buffer_.append(reinterpret_cast<const char *>(buffer.data()), static_cast<std::size_t>(read));

            // Forward every complete CR/LF-terminated line and keep the trailing
            // partial line (if any) until the rest of it arrives. Without this,
            // a host command split across two USB reads (e.g. "REA" + "D\r\n")
            // failed to parse as two fragments and the poll got no reply.
            std::size_t start = 0;
            for (std::size_t i = 0; i < line_buffer_.size(); ++i)
            {
                const char c = line_buffer_[i];
                if (c == '\r' || c == '\n')
                {
                    const std::size_t begin = start;
                    const std::size_t count = i - begin;
                    start = i + 1;
                    if (count > 0 && listener_ != nullptr)
                    {
                        listener_->on_command(*this, reinterpret_cast<const std::uint8_t *>(line_buffer_.data() + begin),
                                              count);
                    }
                }
            }
            if (start > 0)
            {
                line_buffer_.erase(0, start);
            }

            // Guard against a peer that never terminates a line.
            if (line_buffer_.size() > MAX_PENDING_COMMAND)
            {
                line_buffer_.clear();
            }
        }
        else if (!line_buffer_.empty() && listener_ != nullptr)
        {
            // No terminator arrived before the read timed out: treat the pending
            // bytes as a complete bare command (some clients omit the trailing
            // CR/LF). A genuinely split line is completed within microseconds,
            // far below this 100 ms idle window, so it is not mis-flushed.
            listener_->on_command(*this, reinterpret_cast<const std::uint8_t *>(line_buffer_.data()),
                                  line_buffer_.size());
            line_buffer_.clear();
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
