/*
 * Native USB-Serial/JTAG implementation of the direct host TC4 link.
 *
 * Uses the ESP-IDF usb_serial_jtag driver (GPIO19/20, exposed to the host as a
 * CDC-ACM serial port) instead of a UART controller. Two tasks own the link:
 *
 *   cubean_usb_rx : reads bytes, reassembles TC4 lines (Tc4LineAssembler) and
 *                   forwards each complete line to the listener.
 *   cubean_usb_tx : drains the outbound queue into the driver.
 *
 * Replies are only *queued* by send(); the RX task never writes to the driver.
 * That matters because the listener renders and replies to a READ inline: when
 * the host stops draining its IN endpoint (Artisan busy, Windows suspend) the
 * old in-line write retried for ~700 ms per reply and starved the RX path until
 * commands stopped being received. Now a stalled host costs a dropped status
 * line in the TX task, never the command path.
 */
#include "cubean_usb_serial_stream.hpp"

#include "sdkconfig.h"

#if defined(CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED)

#include <array>
#include <atomic>
#include <mutex>
#include <string_view>

#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "tc4_line_assembler.hpp"

namespace cubean
{
namespace
{
const char *TAG = "cubean_usb";

// Read granularity of the RX task; the driver blocks up to 100 ms per call, so
// this only bounds the per-wakeup batch size.
constexpr std::size_t READ_CHUNK = 256;

// TX task read granularity: the largest chunk handed to the driver per write.
constexpr std::size_t TX_CHUNK = 128;

// Attempts to hand one chunk to the driver that make no progress before the
// line is dropped. Paid by the TX task, so RX keeps running.
constexpr int TX_IDLE_RETRIES = 2;

// How long the TX task blocks on an empty queue before re-checking running_.
constexpr TickType_t TX_QUEUE_WAIT = pdMS_TO_TICKS(50);
} // namespace

class UsbSerialJtagStream : public UsbSerialStream
{
  public:
    explicit UsbSerialJtagStream(const UsbSerialConfig &config)
        : config_(config),
          assembler_(config.max_pending_command > 0 ? config.max_pending_command : Tc4LineAssembler::kDefaultMaxPending)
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
    static void rx_task_entry(void *arg)
    {
        static_cast<UsbSerialJtagStream *>(arg)->rx_loop();
        vTaskDelete(nullptr);
    }

    static void tx_task_entry(void *arg)
    {
        static_cast<UsbSerialJtagStream *>(arg)->tx_loop();
        vTaskDelete(nullptr);
    }

    void rx_loop();
    void tx_loop();
    // Reassemble one transport read and dispatch its complete TC4 lines.
    void dispatch(const std::uint8_t *data, std::size_t len);
    // TX task only: push one chunk to the driver, bounded.
    void write_to_host(const std::uint8_t *data, std::size_t len);
    void poll_connection();

    UsbSerialConfig config_;

    // Reassembly buffer for commands that arrive split across USB reads. A host
    // command such as "READ\r\n" can be delivered in two pieces (Windows CDC
    // coalesces writes, so the pieces can be seconds apart); buffering the
    // trailing partial line until its terminator arrives keeps it parseable.
    Tc4LineAssembler assembler_;

    ITc4TransportListener *listener_ = nullptr;
    TaskHandle_t rx_task_ = nullptr;
    TaskHandle_t tx_task_ = nullptr;
    volatile bool running_ = false;
    volatile bool rx_exited_ = false;
    volatile bool tx_exited_ = false;
    bool was_connected_ = false;

    // Outbound queue. send() serialises on this mutex because the stream buffer
    // is byte-oriented: whole lines must be queued atomically so concurrently
    // generated status lines (e.g. a READ polled on USB while a BLE-triggered
    // reply is also being broadcast) cannot interleave on the wire.
    std::mutex send_mutex_;
    StreamBufferHandle_t tx_queue_ = nullptr;
    std::atomic<std::size_t> tx_dropped_bytes_{0};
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

    tx_queue_ = xStreamBufferCreate(config_.tx_queue_size, 1);
    if (tx_queue_ == nullptr)
    {
        ESP_LOGE(TAG, "failed to create the USB-Serial/JTAG TX queue");
        (void)usb_serial_jtag_driver_uninstall();
        return false;
    }

    rx_exited_ = false;
    tx_exited_ = false;
    running_ = true;

    if (xTaskCreate(tx_task_entry, "cubean_usb_tx", config_.tx_task_stack_size, this, config_.tx_task_priority,
                    &tx_task_) != pdPASS)
    {
        ESP_LOGE(TAG, "failed to create the USB-Serial/JTAG TX task");
        running_ = false;
        tx_task_ = nullptr;
        vStreamBufferDelete(tx_queue_);
        tx_queue_ = nullptr;
        (void)usb_serial_jtag_driver_uninstall();
        return false;
    }

    if (xTaskCreate(rx_task_entry, "cubean_usb_rx", config_.task_stack_size, this, config_.task_priority, &rx_task_) !=
        pdPASS)
    {
        ESP_LOGE(TAG, "failed to create the USB-Serial/JTAG RX task");
        running_ = false;
        rx_task_ = nullptr;
        // Let the TX task notice running_ == false and leave the driver on its
        // own before the teardown below.
        for (int i = 0; i < 100 && !tx_exited_; ++i)
        {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        if (!tx_exited_ && tx_task_ != nullptr)
        {
            vTaskDelete(tx_task_);
        }
        tx_task_ = nullptr;
        vStreamBufferDelete(tx_queue_);
        tx_queue_ = nullptr;
        (void)usb_serial_jtag_driver_uninstall();
        return false;
    }

    ESP_LOGI(TAG, "USB-Serial/JTAG TC4 link started (host sees /dev/ttyACM* or a COM port)");
    return true;
}

void UsbSerialJtagStream::stop()
{
    if (!running_ && rx_task_ == nullptr && tx_task_ == nullptr)
    {
        return;
    }

    running_ = false;
    for (int i = 0; i < 100 && (!rx_exited_ || !tx_exited_); ++i)
    {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (!rx_exited_ && rx_task_ != nullptr)
    {
        vTaskDelete(rx_task_);
    }
    if (!tx_exited_ && tx_task_ != nullptr)
    {
        vTaskDelete(tx_task_);
    }
    rx_task_ = nullptr;
    tx_task_ = nullptr;

    if (tx_queue_ != nullptr)
    {
        // A sender may be between running_ and the stream buffer: delete under
        // the same mutex send() uses, so it cannot touch a freed handle.
        std::lock_guard<std::mutex> lock(send_mutex_);
        vStreamBufferDelete(tx_queue_);
        tx_queue_ = nullptr;
    }

    (void)usb_serial_jtag_driver_uninstall();

    assembler_.reset();
    rx_exited_ = false;
    tx_exited_ = false;
    was_connected_ = false;
}

bool UsbSerialJtagStream::send(const std::uint8_t *data, std::size_t len)
{
    if (!running_ || data == nullptr || len == 0)
    {
        return false;
    }

    std::lock_guard<std::mutex> lock(send_mutex_);
    if (tx_queue_ == nullptr)
    {
        return false;
    }

    // Queue whole lines only: a partially queued line would interleave with the
    // next one. A queue that cannot take the line means the host has not drained
    // its port for ~tx_queue_size bytes, so this status is stale: dropping beats
    // blocking the caller, which may be the RX task.
    if (xStreamBufferSpacesAvailable(tx_queue_) < len || xStreamBufferSend(tx_queue_, data, len, 0) != len)
    {
        tx_dropped_bytes_ += len;
        ESP_LOGW(TAG, "host not draining: dropped %u status byte(s) (total %u)", static_cast<unsigned>(len),
                 static_cast<unsigned>(tx_dropped_bytes_.load()));
        return false;
    }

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
        // A partial command from the closed session must not prefix the next one.
        assembler_.reset();
        listener_->on_disconnect(*this);
    }
}

void UsbSerialJtagStream::dispatch(const std::uint8_t *data, std::size_t len)
{
    // Replies are only queued by send(); nothing here may wait on the host, or a
    // stalled TX would stop RX (and with it every inbound Artisan command).
    const std::size_t dropped_before = assembler_.dropped_bytes();

    (void)assembler_.feed(data, len,
                          [this](std::string_view line)
                          {
                              if (listener_ != nullptr)
                              {
                                  listener_->on_command(*this, reinterpret_cast<const std::uint8_t *>(line.data()),
                                                        line.size());
                              }
                          });

    const std::size_t dropped = assembler_.dropped_bytes() - dropped_before;
    if (dropped > 0)
    {
        ESP_LOGW(TAG, "dropped %u byte(s): TC4 command had no CR/LF within %u bytes", static_cast<unsigned>(dropped),
                 static_cast<unsigned>(assembler_.max_pending()));
    }
}

void UsbSerialJtagStream::rx_loop()
{
    std::array<std::uint8_t, READ_CHUNK> buffer = {};

    while (running_)
    {
        poll_connection();

        const int read = usb_serial_jtag_read_bytes(buffer.data(), buffer.size(), pdMS_TO_TICKS(100));
        if (read > 0)
        {
            dispatch(buffer.data(), static_cast<std::size_t>(read));
        }
    }

    rx_exited_ = true;
}

void UsbSerialJtagStream::tx_loop()
{
    std::array<std::uint8_t, TX_CHUNK> buffer = {};

    while (running_)
    {
        const std::size_t queued = xStreamBufferReceive(tx_queue_, buffer.data(), buffer.size(), TX_QUEUE_WAIT);
        if (queued == 0)
        {
            continue;
        }
        write_to_host(buffer.data(), queued);
    }

    tx_exited_ = true;
}

void UsbSerialJtagStream::write_to_host(const std::uint8_t *data, std::size_t len)
{
    // Do not bail out just because usb_serial_jtag_is_connected() momentarily
    // reads false: the host can report a brief disconnect (DTR toggle, hub
    // re-enumeration) while the IN endpoint is still drainable. Attempt the
    // write and let the driver report a real failure. When the port looks
    // closed, use a non-blocking attempt so a missing host cannot stall this
    // task.
    const bool connected = usb_serial_jtag_is_connected();

    std::size_t sent = 0;
    int idle_retries = 0;
    while (running_ && sent < len)
    {
        const TickType_t wait = connected ? pdMS_TO_TICKS(100) : 0;
        const int written = usb_serial_jtag_write_bytes(data + sent, len - sent, wait);
        if (written < 0)
        {
            return; // driver error (not installed / not ready)
        }
        if (written == 0)
        {
            // TX ring full or host not draining; retry briefly, then drop.
            if (++idle_retries > TX_IDLE_RETRIES)
            {
                tx_dropped_bytes_ += len - sent;
                return;
            }
            continue;
        }
        sent += static_cast<std::size_t>(written);
        idle_retries = 0;
    }

    // The bytes are queued by now; a tx-done timeout must not turn a delivered
    // line into a dropped one, so this wait is best-effort only.
    (void)usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(100));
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
