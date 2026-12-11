# Cubean TC4 bridge component (HiBean over BLE, Artisan over USB-Serial).
#
# Connects the UART interface (cubean_uart_interface), unit conversion
# (cubean_metric_handler), the TC4 ASCII codec (cubean_tc4_protocol) and a
# transport (cubean_ble_stream or cubean_usb_serial_stream).
idf_component_register(
    SRCS
        "src/cubean_tc4_bridge.cpp"
    INCLUDE_DIRS "include"
    REQUIRES
        cubean_uart_interface
        cubean_metric_handler
        cubean_tc4_protocol
        cubean_ble_stream
        cubean_pid
        cubean_status_led
    PRIV_REQUIRES freertos log)

target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
