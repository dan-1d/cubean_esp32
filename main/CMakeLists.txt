# "main" component: the application entry point.
#
# Components that are added over time (protocol handlers, BLE bridge, UART
# link to the roaster's HW Control, ...) live in ../components/<name>/ and are
# pulled in here, e.g.:
#
#   idf_component_register(SRCS "main.cpp"
#                          INCLUDE_DIRS "."
#                          PRIV_REQUIRES uart ble_protocol roast_control)
#
# cubean_uart_demo.cpp is the CONFIG_CUBEAN_UART_ENABLE_DEMO bring-up wiring: it
# composes cubean_uart_interface with cubean_metric_handler, so it lives here
# rather than in either component (the metric handler already depends on the
# interface, and a component must not depend on the application).
idf_component_register(SRCS "main.cpp" "cubean_uart_demo.cpp" "cubean_bridge_demo.cpp" "cubean_status_led_app.cpp"
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES cubean_uart_interface cubean_metric_handler
                                     cubean_tc4_protocol cubean_ble_stream cubean_tc4_bridge
                                     cubean_usb_serial_stream cubean_pid cubean_status_led
                                     cubean_curve_button)
