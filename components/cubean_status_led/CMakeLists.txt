# Cubean roaster status LED (roaster data, BLE, Artisan activity).
#
# The hardware side is the generic led_control_ws2812 component. This component
# owns the roaster-specific event model, the 2 s activity windows and the
# 2 s / 200 ms time-slot color policy.
idf_component_register(
    SRCS
        "src/cubean_status_led.cpp"
        "src/cubean_status_led_policy.cpp"
    INCLUDE_DIRS "include"
    REQUIRES led_control_ws2812
    PRIV_REQUIRES freertos log)

target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
