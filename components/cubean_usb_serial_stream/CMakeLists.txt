# Cubean direct USB-Serial/JTAG transport (TC4/Artisan over the native USB port).
#
# The single source compiles the ESP-IDF usb_serial_jtag-backed transport when
# the target supports the peripheral, and a null factory otherwise (targets
# without USB-Serial/JTAG then link a stream that never starts).
idf_component_register(
    SRCS "src/cubean_usb_serial_stream.cpp"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_usb_serial_jtag cubean_tc4_protocol freertos log)

target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
