# Cubean roaster UART interface component.
#
# Owns the UART peripheral that talks to the roaster HW Control, deframes the
# incoming 11-byte status frames into RoasterToControllerFrame objects and
# transmits ControllerToRoasterFrame objects. See
# docs/spec_cubean_wire_protocol.md for the design.
idf_component_register(
    SRCS
        "src/cubean_frames.cpp"
        "src/cubean_frame_parser.cpp"
        "src/uart_transport.cpp"
        "src/mock_uart_transport.cpp"
        "src/cubean_mock_roaster.cpp"
        "src/cubean_uart_interface.cpp"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_driver_uart freertos log)

# Public headers use std::optional / std::array (C++17).
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
