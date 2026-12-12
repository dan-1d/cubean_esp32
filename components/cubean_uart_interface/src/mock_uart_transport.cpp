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

const char *scenario_name(MockScenario scenario)
{
    switch (scenario)
    {
    case MockScenario::NormalPreheat:
        return "normal preheat (16 -> 180 C)";
    case MockScenario::HotStart:
        return "hot start (90 -> 180 C)";
    case MockScenario::Drop:
        return "drop (190 -> 60 C)";
    case MockScenario::LegacyRamp:
    default:
        return "legacy ramp (80 -> 260 C)";
    }
}

} // namespace

bool MockUartInterface::start(const CubeanUartConfig &config)
{
    if (running_)
    {
        return true;
    }

    config_ = config;
    MockProfileConfig profile_config;
    profile_config.scenario = config.mock_scenario;
    profile_config.rate_c_per_s = config.mock_rate_c_per_s;
    profile_config.loop = config.mock_loop;
    profile_.reset(profile_config);
    elapsed_ms_ = 0;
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

    ESP_LOGI(TAG, "mock roaster started: %s, %.1f C/s, %d ms frames, panel frames %s",
             scenario_name(config_.mock_scenario), static_cast<double>(config_.mock_rate_c_per_s),
             config_.mock_interval_ms, config_.mock_emit_panel ? "enabled" : "disabled");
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

    while (running_)
    {
        const MockSample sample = profile_.next(elapsed_ms_);

        if (!profile_.self_check(sample))
        {
            ESP_LOGW(TAG, "mock profile self-check failed at %.1f C raw=0x%04X family=0x%02X",
                     static_cast<double>(sample.temperature_c), static_cast<unsigned>(sample.temperature_raw),
                     static_cast<unsigned>(sample.family));
        }

        // Publish the panel frame first so its family nibble is already fresh
        // when the bridge decodes the status frame below.
        if (config_.mock_emit_panel)
        {
            publish_panel(sample);
        }
        publish_status(sample);

        if ((elapsed_ms_ % 5000) == 0)
        {
            ESP_LOGI(TAG, "mock: target=%.1f C raw=0x%04X family=0x%02X state=0x%X mode=0x%02X",
                     static_cast<double>(sample.temperature_c), static_cast<unsigned>(sample.temperature_raw),
                     static_cast<unsigned>(sample.family), static_cast<unsigned>(sample.state),
                     static_cast<unsigned>(sample.mode));
        }

        elapsed_ms_ += static_cast<std::uint32_t>(interval);
        vTaskDelay(pdMS_TO_TICKS(interval));
    }

    exited_ = true;
}

void MockUartInterface::publish_panel(const MockSample &sample)
{
    ControllerToRoasterFrame frame;
    frame.filter = 5;
    frame.heat = sample.heat;
    frame.fan = sample.fan;
    frame.mode = sample.mode;
    frame.family = sample.family;
    frame.state = sample.state;

    if (listener_ != nullptr)
    {
        listener_->on_control_frame(frame);
    }
}

void MockUartInterface::publish_status(const MockSample &sample)
{
    std::array<std::uint8_t, FRAME_LEN> raw{};
    raw[0] = H1;
    raw[1] = H2;
    raw[2] = static_cast<std::uint8_t>((sample.temperature_raw >> 8) & 0xFF);
    raw[3] = static_cast<std::uint8_t>(sample.temperature_raw & 0xFF);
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
