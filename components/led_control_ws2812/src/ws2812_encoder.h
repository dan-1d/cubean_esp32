/*
 * RMT encoder for WS2812 addressable LEDs.
 *
 * Adapted from the ESP-IDF v6.1.1 example
 * examples/peripherals/rmt/led_strip/main/led_strip_encoder.c (Apache-2.0).
 * The encoder sends the GRB pixel bytes and appends an explicit 50 us low
 * reset/latch pulse.
 */
#pragma once

#include <stdint.h>

#include "driver/rmt_encoder.h"

#ifdef __cplusplus
extern "C"
{
#endif

    typedef struct
    {
        uint32_t resolution; /*!< Encoder resolution, in Hz */
    } ws2812_encoder_config_t;

    /**
     * @brief Create an RMT encoder for WS2812 pixels.
     *
     * @param[in]  config       Encoder configuration (resolution in Hz).
     * @param[out] ret_encoder  Returned encoder handle.
     * @return ESP_OK on success, an esp_err_t otherwise.
     */
    esp_err_t rmt_new_ws2812_encoder(const ws2812_encoder_config_t *config, rmt_encoder_handle_t *ret_encoder);

#ifdef __cplusplus
}
#endif
