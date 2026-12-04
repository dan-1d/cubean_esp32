# TC4/HiBean ASCII protocol codec component.
#
# Pure C++ (no ESP-IDF headers): converts cubean_metric_handler structs to the
# TC4/HiBean status/channel strings that HiBean and Artisan (TC4 mode) expect,
# and parses their inbound ASCII commands back into RoasterCommand objects.
idf_component_register(
    SRCS
        "src/tc4_hibean_protocol.cpp"
    INCLUDE_DIRS "include"
    REQUIRES cubean_metric_handler)

# Public headers use std::optional / std::string_view (C++17).
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
