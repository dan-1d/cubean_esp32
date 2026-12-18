/*
 * Generic WS2812 driver implemented with the ESP-IDF RMT TX peripheral.
 */
#include "led_control_ws2812.hpp"

#include <mutex>
#include <vector>

#include "driver/rmt_tx.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"

#include "ws2812_encoder.h"

namespace led_control
{
namespace
{
const char *TAG = "led_ws2812";
} // namespace

struct Ws2812::Impl
{
    explicit Impl(const Ws2812Config &input) : config(input)
    {
        if (config.led_count == 0)
        {
            config.led_count = 1;
        }
        frame.assign(static_cast<std::size_t>(config.led_count) * 3, 0);
    }

    Ws2812Config config;
    rmt_channel_handle_t channel = nullptr;
    rmt_encoder_handle_t encoder = nullptr;
    std::vector<std::uint8_t> frame;

    mutable std::mutex mutex;
    bool started = false;
};

Ws2812::Ws2812(const Ws2812Config &config) : impl_(std::make_unique<Impl>(config))
{
}

Ws2812::~Ws2812()
{
    stop();
}

bool Ws2812::start()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->started)
    {
        return true;
    }
    if (impl_->config.gpio < 0)
    {
        ESP_LOGE(TAG, "invalid WS2812 GPIO %d", impl_->config.gpio);
        return false;
    }

    rmt_tx_channel_config_t tx_config = {};
    tx_config.clk_src = RMT_CLK_SRC_DEFAULT;
    tx_config.gpio_num = static_cast<gpio_num_t>(impl_->config.gpio);
    tx_config.mem_block_symbols = impl_->config.mem_block_symbols;
    tx_config.resolution_hz = impl_->config.resolution_hz;
    tx_config.trans_queue_depth = impl_->config.trans_queue_depth;

    esp_err_t err = rmt_new_tx_channel(&tx_config, &impl_->channel);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "rmt_new_tx_channel failed: %s", esp_err_to_name(err));
        return false;
    }

    ws2812_encoder_config_t encoder_config = {};
    encoder_config.resolution = impl_->config.resolution_hz;
    err = rmt_new_ws2812_encoder(&encoder_config, &impl_->encoder);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "rmt_new_ws2812_encoder failed: %s", esp_err_to_name(err));
        rmt_del_channel(impl_->channel);
        impl_->channel = nullptr;
        return false;
    }

    err = rmt_enable(impl_->channel);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "rmt_enable failed: %s", esp_err_to_name(err));
        rmt_del_encoder(impl_->encoder);
        impl_->encoder = nullptr;
        rmt_del_channel(impl_->channel);
        impl_->channel = nullptr;
        return false;
    }

    impl_->started = true;
    ESP_LOGI(TAG, "WS2812 ready on GPIO%d (%u pixel(s))", impl_->config.gpio,
             static_cast<unsigned>(impl_->config.led_count));
    return true;
}

void Ws2812::stop()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->channel != nullptr)
    {
        if (impl_->started)
        {
            (void)rmt_disable(impl_->channel);
        }
        rmt_del_channel(impl_->channel);
        impl_->channel = nullptr;
    }
    if (impl_->encoder != nullptr)
    {
        rmt_del_encoder(impl_->encoder);
        impl_->encoder = nullptr;
    }
    impl_->started = false;
}

bool Ws2812::set_pixel(std::uint16_t index, Rgb color)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (index >= impl_->config.led_count)
    {
        return false;
    }
    // WS2812 wire order is GRB, while callers use RGB.
    const std::size_t offset = static_cast<std::size_t>(index) * 3;
    impl_->frame[offset + 0] = color.g;
    impl_->frame[offset + 1] = color.r;
    impl_->frame[offset + 2] = color.b;
    return true;
}

bool Ws2812::set_all(Rgb color)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (std::size_t i = 0; i < impl_->config.led_count; ++i)
    {
        const std::size_t offset = i * 3;
        impl_->frame[offset + 0] = color.g;
        impl_->frame[offset + 1] = color.r;
        impl_->frame[offset + 2] = color.b;
    }
    return true;
}

bool Ws2812::show()
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->started || impl_->channel == nullptr || impl_->encoder == nullptr)
    {
        return false;
    }

    rmt_transmit_config_t tx_config = {};
    tx_config.loop_count = 0; // no transfer loop

    esp_err_t err = rmt_transmit(impl_->channel, impl_->encoder, impl_->frame.data(), impl_->frame.size(), &tx_config);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "rmt_transmit failed: %s", esp_err_to_name(err));
        return false;
    }

    err = rmt_tx_wait_all_done(impl_->channel, pdMS_TO_TICKS(100));
    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "rmt_tx_wait_all_done failed: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

} // namespace led_control
