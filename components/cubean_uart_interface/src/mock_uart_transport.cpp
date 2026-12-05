/*
 * Synthetic roaster link for BLE bring-up (Transport::Mock).
 *
 * Emits a ramping bean-temperature profile as valid 11-byte Cubean status
 * frames, decoded by cubean_metric_handler exactly like live UART data. No UART
 * driver and no GPIOs are used, so it is safe to run alongside the USB-Serial/
 * JTAG console (GPIO19/20) and does not touch the roaster UART (UART0 GPIO43/44).
 */
#include "mock_uart_transport.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

#include "cubean_protocol.hpp"
#include "esp_log.h"

namespace cubean
{
namespace
{
const char *TAG = "cubean_mock";

/*
 * Synthetic roast profile: temperature_raw codes that the HIGH-family curve
 * decodes to 80, 90, ... 260 degrees Celsius (the monotonic branch). Emitting
 * this ramp while the bridge uses TemperatureCurve::High produces a smooth
 * rising/falling bean temperature for HiBean / Artisan.
 */
constexpr std::uint16_t TEMP_RAW_PROFILE[] = {
    3797, 3705, 3582, 3429, 3250, 3049, 2832, 2602, 2365, 2126, 1891, 1666, 1454, 1262, 1094, 952, 842, 764, 721,
};
constexpr std::size_t PROFILE_LEN = sizeof(TEMP_RAW_PROFILE) / sizeof(TEMP_RAW_PROFILE[0]);

} // namespace

bool MockUartInterface::start(const CubeanUartConfig &config)
{
    if (running_)
    {
        return true;
    }

    config_ = config;
    profile_index_ = 0;
    exited_ = false;
    running_ = true;

    if (xTaskCreate(task_entry, "cubean_mock", static_cast<std::uint32_t>(config.task_stack_size), this,
                    static_cast<UBaseType_t>(config.task_priority), &task_) != pdPASS)
    {
        ESP_LOGE(TAG, "failed to create the mock roaster task");
        running_ = false;
        task_ = nullptr;
        return false;
    }

    ESP_LOGI(TAG, "mock roaster started (no UART, %d ms between frames)", config_.mock_interval_ms);
    return true;
}

void MockUartInterface::stop()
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
    exited_ = false;
}

bool MockUartInterface::send(const ControllerToRoasterFrame &frame)
{
    // No hardware: accept the command so the bridge behaves as if the roaster
    // acknowledged it, and log it for the host-side USB console.
    ESP_LOGI(TAG, "TX (mock) filter=%u heat=%u fan=%u mode=0x%02X family=0x%02X state=0x%X",
             static_cast<unsigned>(frame.filter), static_cast<unsigned>(frame.heat), static_cast<unsigned>(frame.fan),
             static_cast<unsigned>(frame.mode), static_cast<unsigned>(frame.family),
             static_cast<unsigned>(frame.state));
    return true;
}

void MockUartInterface::task_entry(void *arg)
{
    static_cast<MockUartInterface *>(arg)->loop();
    vTaskDelete(nullptr);
}

void MockUartInterface::loop()
{
    const int interval = config_.mock_interval_ms > 0 ? config_.mock_interval_ms : 200;
    int direction = 1;

    while (running_)
    {
        publish(TEMP_RAW_PROFILE[profile_index_]);

        // Ping-pong so the bean temperature rises then falls again.
        if (direction > 0 && profile_index_ + 1 >= PROFILE_LEN)
        {
            direction = -1;
        }
        else if (direction < 0 && profile_index_ == 0)
        {
            direction = 1;
        }
        profile_index_ = static_cast<std::size_t>(static_cast<int>(profile_index_) + direction);

        vTaskDelay(pdMS_TO_TICKS(interval));
    }

    exited_ = true;
}

void MockUartInterface::publish(std::uint16_t temperature_raw)
{
    std::array<std::uint8_t, FRAME_LEN> raw{};
    raw[0] = H1;
    raw[1] = H2;
    raw[2] = static_cast<std::uint8_t>((temperature_raw >> 8) & 0xFF);
    raw[3] = static_cast<std::uint8_t>(temperature_raw & 0xFF);
    raw[4] = 0x00;
    raw[5] = 0x00;
    raw[6] = 0x00;
    raw[7] = 0x00;
    raw[8] = MARKER_A;
    raw[9] = MARKER_B;
    raw[CHECKSUM_INDEX] = checksum(raw.data(), CHECKSUM_SPAN);

    const auto frame = RoasterToControllerFrame::parse(raw);
    if (frame && listener_ != nullptr)
    {
        listener_->on_roaster_frame(*frame);
    }
}

} // namespace cubean
