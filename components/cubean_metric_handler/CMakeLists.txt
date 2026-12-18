# Cubean metric handler component.
#
# Converts the wire frame structs of cubean_uart_interface to/from
# user-facing metric objects: RX temperature_raw -> bean_temp_c (degrees C) and
# user commands (filter, heat/fan percentages, mode, family+state) -> TX control
# frames. Struct-to-struct only: it never touches the UART driver.
idf_component_register(
    SRCS
        "src/cubean_metric_handler.cpp"
    INCLUDE_DIRS "include"
    REQUIRES cubean_uart_interface)

# Public headers use std::uint8_t and the C++17 curve helpers.
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
