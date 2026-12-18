# Cubean PID control component.
#
# PidController is header/implementation-only C++17 (no ESP-IDF headers) so it
# can be unit-tested on the host (see test_host/ and `make test-pid`). PidLoop
# is the FreeRTOS task that samples the temperature source and drives the heat
# sink; it is the only source that needs FreeRTOS and logging.
idf_component_register(
    SRCS
        "src/cubean_pid.cpp"
        "src/cubean_pid_loop.cpp"
    INCLUDE_DIRS "include"
    REQUIRES freertos log)

target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
