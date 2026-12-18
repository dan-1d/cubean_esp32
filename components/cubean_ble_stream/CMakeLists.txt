# Cubean BLE stream component (Nordic UART Service for HiBean/TC4).
#
# The single source compiles the NimBLE-backed GATT server when Bluetooth/NimBLE
# is enabled, and a null factory otherwise (the QEMU build, which has no
# Bluetooth, then links a stream that never becomes ready).
idf_component_register(
    SRCS "src/cubean_ble_stream.cpp"
    INCLUDE_DIRS "include"
    REQUIRES bt nvs_flash freertos log cubean_tc4_protocol)

target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)

