# Curve button component (ESP32-S3-Zero BOOT/"B" button on GPIO0).
#
# Polls an active-low button and toggles the temperature decode curve between
# HIGH and LOW through cubean_metric_handler's ITemperatureCurveSink (implemented
# by cubean_tc4_bridge). The toggle rule is pure C++ so it is host-testable.
idf_component_register(
    SRCS
        "src/cubean_curve_button.cpp"
    INCLUDE_DIRS "include"
    REQUIRES cubean_metric_handler
    PRIV_REQUIRES esp_driver_gpio freertos log)

target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
