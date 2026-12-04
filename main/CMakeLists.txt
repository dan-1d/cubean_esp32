# "main" component: the application entry point.
#
# Components that are added over time (protocol handlers, BLE bridge, UART
# link to the roaster's HW Control, ...) live in ../components/<name>/ and are
# pulled in here, e.g.:
#
#   idf_component_register(SRCS "main.cpp"
#                          INCLUDE_DIRS "."
#                          PRIV_REQUIRES uart ble_protocol roast_control)
idf_component_register(SRCS "main.cpp"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES cubean_uart_interface)
