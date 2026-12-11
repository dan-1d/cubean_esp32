/*
 * NimBLE-backed implementation of the BLE stream (Nordic UART Service).
 *
 * Provides the same GATT surface as the reference firmware's initBLE():
 *   - service 6e400001-b5a3-f393-e0a9-e50e24dcca9e
 *   - TX characteristic 6e400003-... (READ | NOTIFY)
 *   - RX characteristic 6e400002-... (WRITE | WRITE_NR)
 * Inbound writes are copied into a FreeRTOS queue and dispatched from a task, so
 * the NimBLE host task is never blocked by command handling.
 */
#include "cubean_ble_stream.hpp"

#include "sdkconfig.h"

#if defined(CONFIG_BT_ENABLED) && defined(CONFIG_BT_NIMBLE_ENABLED)

#include <algorithm>
#include <cstring>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs_flash.h"

extern "C"
{
#include "host/ble_att.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "os/os_mbuf.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
}

namespace
{
const char *TAG = "cubean_ble";
} // namespace

namespace cubean
{

class NimbleBleStream : public BleStream
{
  public:
    explicit NimbleBleStream(const BleStreamConfig &config) : config_(config)
    {
    }

    bool start() override;
    void stop() override;
    bool ready() const override
    {
        return connected_ && subscribed_;
    }
    std::uint16_t mtu() const override;
    bool notify(const std::uint8_t *data, std::size_t len) override;

    // Called from the NimBLE GATT access callback (host task).
    void enqueue_write(struct os_mbuf *om, std::uint16_t len);

    void on_sync();
    void on_reset();
    void advertise();
    int gap_event(struct ble_gap_event *event);

  private:
    struct WriteMsg
    {
        std::uint16_t len;
        std::uint8_t buf[128];
    };

    static void host_task(void *param);
    static void dispatch_task(void *param);
    void dispatch_loop();

    BleStreamConfig config_;
    QueueHandle_t write_queue_ = nullptr;
    TaskHandle_t dispatch_task_ = nullptr;
    std::uint16_t conn_handle_ = BLE_HS_CONN_HANDLE_NONE;
    volatile bool connected_ = false;
    volatile bool subscribed_ = false;
    volatile bool running_ = false;
    bool host_started_ = false;
};

namespace
{

NimbleBleStream *s_instance = nullptr;
std::uint16_t s_tx_val_handle = 0;
std::uint16_t s_rx_val_handle = 0;
std::uint8_t s_own_addr_type = 0;

/* UUIDs in little-endian byte order for BLE_UUID128_INIT (reference values). */
const ble_uuid128_t s_service_uuid =
    BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e);
const ble_uuid128_t s_rx_uuid =
    BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x02, 0x00, 0x40, 0x6e);
const ble_uuid128_t s_tx_uuid =
    BLE_UUID128_INIT(0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0, 0x93, 0xf3, 0xa3, 0xb5, 0x03, 0x00, 0x40, 0x6e);

int gatt_access(std::uint16_t conn_handle, std::uint16_t attr_handle, struct ble_gatt_access_ctxt *ctxt, void *arg);

/* TX (notify) then RX (write), field order per struct ble_gatt_chr_def. */
const struct ble_gatt_chr_def s_chrs[] = {
    {&s_tx_uuid.u, gatt_access, nullptr, nullptr, BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY, 0, &s_tx_val_handle,
     nullptr},
    {&s_rx_uuid.u, gatt_access, nullptr, nullptr, BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP, 0,
     &s_rx_val_handle, nullptr},
    {nullptr, nullptr, nullptr, nullptr, 0, 0, nullptr, nullptr},
};

const struct ble_gatt_svc_def s_svcs[] = {
    {BLE_GATT_SVC_TYPE_PRIMARY, &s_service_uuid.u, nullptr, s_chrs},
    {0, nullptr, nullptr, nullptr},
};

int gatt_access(std::uint16_t conn_handle, std::uint16_t attr_handle, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)arg;

    switch (ctxt->op)
    {
    case BLE_GATT_ACCESS_OP_READ_CHR:
        // Values are delivered via notifications; a read returns an empty value.
        return 0;

    case BLE_GATT_ACCESS_OP_WRITE_CHR:
        if (attr_handle == s_rx_val_handle && s_instance != nullptr)
        {
            const std::uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
            if (len > 0)
            {
                s_instance->enqueue_write(ctxt->om, len);
            }
        }
        return 0;

    default:
        return BLE_ATT_ERR_UNLIKELY;
    }
}

void on_reset_cb(int reason)
{
    ESP_LOGW(TAG, "NimBLE host reset (reason %d)", reason);
    if (s_instance != nullptr)
    {
        s_instance->on_reset();
    }
}

void on_sync_cb(void)
{
    if (s_instance != nullptr)
    {
        s_instance->on_sync();
    }
}

int gap_event_cb(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    return s_instance != nullptr ? s_instance->gap_event(event) : 0;
}

} // namespace

void NimbleBleStream::host_task(void *param)
{
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void NimbleBleStream::dispatch_task(void *param)
{
    static_cast<NimbleBleStream *>(param)->dispatch_loop();
}

void NimbleBleStream::dispatch_loop()
{
    WriteMsg message;
    while (running_)
    {
        if (xQueueReceive(write_queue_, &message, pdMS_TO_TICKS(100)) == pdTRUE && listener_ != nullptr)
        {
            listener_->on_command(*this, message.buf, message.len);
        }
    }
    vTaskDelete(nullptr);
}

void NimbleBleStream::enqueue_write(struct os_mbuf *om, std::uint16_t len)
{
    if (write_queue_ == nullptr || om == nullptr)
    {
        return;
    }

    WriteMsg message;
    const std::uint16_t capacity = static_cast<std::uint16_t>(sizeof(message.buf));
    if (len > capacity)
    {
        len = capacity;
    }
    if (os_mbuf_copydata(om, 0, len, message.buf) != 0)
    {
        return;
    }
    message.len = len;

    if (xQueueSend(write_queue_, &message, 0) != pdTRUE)
    {
        // Queue full: drop the oldest command so the newest one is handled.
        WriteMsg dropped;
        (void)xQueueReceive(write_queue_, &dropped, 0);
        (void)xQueueSend(write_queue_, &message, 0);
    }
}

void NimbleBleStream::on_reset()
{
    connected_ = false;
    subscribed_ = false;
    conn_handle_ = BLE_HS_CONN_HANDLE_NONE;
}

void NimbleBleStream::on_sync()
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "ble_hs_util_ensure_addr failed: %d", rc);
        return;
    }

    rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "ble_hs_id_infer_auto failed: %d", rc);
        return;
    }

    advertise();
}

void NimbleBleStream::advertise()
{
    // Legacy advertising data is limited to 31 bytes. Flags (3) + TX power (2)
    // + the 128-bit NUS service UUID (18) already fill 23 bytes, so the device
    // name goes into the scan response instead of the advertisement.
    struct ble_hs_adv_fields fields;
    std::memset(&fields, 0, sizeof(fields));
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.tx_pwr_lvl_is_present = 1;
    fields.tx_pwr_lvl = BLE_HS_ADV_TX_PWR_LVL_AUTO;

    fields.uuids128 = &s_service_uuid;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;

    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "ble_gap_adv_set_fields failed: %d", rc);
        return;
    }

    // Scan response carries the (complete) device name so a scanner / HiBean
    // can identify the device. Active scanning collects it alongside the
    // advertisement above.
    struct ble_hs_adv_fields rsp_fields;
    std::memset(&rsp_fields, 0, sizeof(rsp_fields));
    const char *name = ble_svc_gap_device_name();
    rsp_fields.name = reinterpret_cast<std::uint8_t *>(const_cast<char *>(name));
    rsp_fields.name_len = static_cast<std::uint8_t>(std::strlen(name));
    rsp_fields.name_is_complete = 1;

    rc = ble_gap_adv_rsp_set_fields(&rsp_fields);
    if (rc != 0)
    {
        // Non-fatal: the device still advertises, just without a name.
        ESP_LOGW(TAG, "ble_gap_adv_rsp_set_fields failed: %d", rc);
    }

    struct ble_gap_adv_params params;
    std::memset(&params, 0, sizeof(params));
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    params.itvl_min = config_.adv_min_interval;
    params.itvl_max = config_.adv_max_interval;

    rc = ble_gap_adv_start(s_own_addr_type, nullptr, BLE_HS_FOREVER, &params, gap_event_cb, nullptr);
    if (rc != 0 && rc != BLE_HS_EALREADY)
    {
        ESP_LOGE(TAG, "ble_gap_adv_start failed: %d", rc);
    }
}

int NimbleBleStream::gap_event(struct ble_gap_event *event)
{
    switch (event->type)
    {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0)
        {
            conn_handle_ = event->connect.conn_handle;
            connected_ = true;
            ESP_LOGI(TAG, "central connected");
            if (listener_ != nullptr)
            {
                listener_->on_connect(*this);
            }
        }
        else
        {
            advertise();
        }
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "central disconnected");
        conn_handle_ = BLE_HS_CONN_HANDLE_NONE;
        connected_ = false;
        subscribed_ = false;
        if (write_queue_ != nullptr)
        {
            xQueueReset(write_queue_);
        }
        if (listener_ != nullptr)
        {
            listener_->on_disconnect(*this);
        }
        advertise();
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == s_tx_val_handle)
        {
            subscribed_ = event->subscribe.cur_notify != 0;
            ESP_LOGI(TAG, "notifications %s", subscribed_ ? "enabled" : "disabled");
            if (listener_ != nullptr)
            {
                listener_->on_subscribe(subscribed_);
            }
        }
        return 0;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "MTU updated to %u", static_cast<unsigned>(event->mtu.value));
        return 0;

    default:
        return 0;
    }
}

std::uint16_t NimbleBleStream::mtu() const
{
    if (connected_)
    {
        const std::uint16_t value = ble_att_mtu(conn_handle_);
        if (value > 0)
        {
            return value;
        }
    }
    return config_.preferred_mtu;
}

bool NimbleBleStream::notify(const std::uint8_t *data, std::size_t len)
{
    if (!ready() || data == nullptr || len == 0)
    {
        return false;
    }

    const std::uint16_t mtu_value = mtu();
    std::size_t chunk = mtu_value > 3 ? static_cast<std::size_t>(mtu_value - 3) : 20;
    if (chunk == 0)
    {
        chunk = 1;
    }

    std::size_t offset = 0;
    while (offset < len)
    {
        const std::size_t n = std::min(chunk, len - offset);
        struct os_mbuf *om = ble_hs_mbuf_from_flat(data + offset, static_cast<std::uint16_t>(n));
        if (om == nullptr)
        {
            return false;
        }
        const int rc = ble_gatts_notify_custom(conn_handle_, s_tx_val_handle, om);
        if (rc != 0)
        {
            ESP_LOGW(TAG, "ble_gatts_notify_custom failed: %d", rc);
            return false;
        }
        offset += n;
    }
    return true;
}

bool NimbleBleStream::start()
{
    if (host_started_)
    {
        return true;
    }
    s_instance = this;

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        (void)nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE)
    {
        ESP_LOGE(TAG, "nvs_flash_init failed: %s", esp_err_to_name(err));
        return false;
    }

    err = nimble_port_init();
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "nimble_port_init failed: %s", esp_err_to_name(err));
        return false;
    }

    ble_hs_cfg.reset_cb = on_reset_cb;
    ble_hs_cfg.sync_cb = on_sync_cb;
    (void)ble_att_set_preferred_mtu(config_.preferred_mtu);

    ble_svc_gap_init();
    ble_svc_gatt_init();

    int rc = ble_gatts_count_cfg(s_svcs);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "ble_gatts_count_cfg failed: %d", rc);
        return false;
    }
    rc = ble_gatts_add_svcs(s_svcs);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "ble_gatts_add_svcs failed: %d", rc);
        return false;
    }
    rc = ble_svc_gap_device_name_set(config_.device_name);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "ble_svc_gap_device_name_set failed: %d", rc);
        return false;
    }

    write_queue_ = xQueueCreate(config_.write_queue_depth, sizeof(WriteMsg));
    if (write_queue_ == nullptr)
    {
        ESP_LOGE(TAG, "failed to create BLE write queue");
        return false;
    }

    running_ = true;
    if (xTaskCreate(dispatch_task, "cubean_ble_rx", 4096, this, 5, &dispatch_task_) != pdPASS)
    {
        ESP_LOGE(TAG, "failed to create BLE dispatch task");
        running_ = false;
        vQueueDelete(write_queue_);
        write_queue_ = nullptr;
        return false;
    }

    nimble_port_freertos_init(host_task);
    host_started_ = true;
    ESP_LOGI(TAG, "NUS advertising as \"%s\"", config_.device_name);
    return true;
}

void NimbleBleStream::stop()
{
    if (!host_started_)
    {
        return;
    }

    running_ = false;
    if (dispatch_task_ != nullptr)
    {
        vTaskDelay(pdMS_TO_TICKS(20));
        vTaskDelete(dispatch_task_);
        dispatch_task_ = nullptr;
    }

    (void)nimble_port_stop();

    if (write_queue_ != nullptr)
    {
        vQueueDelete(write_queue_);
        write_queue_ = nullptr;
    }

    host_started_ = false;
    connected_ = false;
    subscribed_ = false;
    conn_handle_ = BLE_HS_CONN_HANDLE_NONE;
    if (s_instance == this)
    {
        s_instance = nullptr;
    }
}

std::unique_ptr<BleStream> BleStream::create(const BleStreamConfig &config)
{
    return std::make_unique<NimbleBleStream>(config);
}

} // namespace cubean

#else // Bluetooth / NimBLE disabled: provide a null factory (e.g. QEMU build).

namespace cubean
{

std::unique_ptr<BleStream> BleStream::create(const BleStreamConfig &config)
{
    (void)config;
    return nullptr;
}

} // namespace cubean

#endif // CONFIG_BT_ENABLED && CONFIG_BT_NIMBLE_ENABLED
