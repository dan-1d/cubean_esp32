# Generic WS2812 LED controller built on the ESP-IDF RMT peripheral.
#
# This component knows nothing about the Cubean roaster, BLE, or Artisan. It
# exposes a small RGB buffer + show() API; roaster-specific policy lives in
# cubean_status_led.
idf_component_register(
    SRCS
        "src/led_control_ws2812.cpp"
        "src/ws2812_encoder.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES esp_driver_rmt
    PRIV_REQUIRES freertos log)

target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
