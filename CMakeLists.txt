# Cubean ESP32 roaster controller — ESP32-S3 System Controller firmware.
#
# This project uses the ESP-IDF CMake-based build system. See the ESP-IDF
# "Get Started (CMake)" documentation for the project layout and the build
# steps (`idf.py set-target`, `idf.py menuconfig`, `idf.py build`, ...).
#
# The boilerplate below has to stay in the project's CMakeLists in this exact
# order for CMake to work correctly: `cmake_minimum_required()`, the
# `project.cmake` include, then `project()`.
cmake_minimum_required(VERSION 3.22)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(cubean_esp32)
