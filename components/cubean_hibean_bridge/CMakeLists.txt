# Cubean TC4/HiBean bridge component.
#
# Connects the UART interface (cubean_uart_interface), unit conversion
# (cubean_metric_handler), the TC4/HiBean ASCII codec (cubean_tc4_hibean) and the
# Nordic UART Service transport (cubean_ble_stream).
idf_component_register(
    SRCS
        "src/cubean_hibean_bridge.cpp"
    INCLUDE_DIRS "include"
    REQUIRES
        cubean_uart_interface
        cubean_metric_handler
        cubean_tc4_hibean
        cubean_ble_stream
        cubean_pid
    PRIV_REQUIRES freertos log)

target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
