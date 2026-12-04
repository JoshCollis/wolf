cmake_minimum_required(VERSION 3.16)
project(wolf_cadence_tests C)

# Standalone, GPU-free regression: no Wolf/Wayland/container runtime required.
find_package(PkgConfig REQUIRED)
pkg_check_modules(GST REQUIRED IMPORTED_TARGET gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0 gstreamer-allocators-1.0)
add_executable(interpipe-cadence interpipe-cadence.c)
target_link_libraries(interpipe-cadence PRIVATE PkgConfig::GST)
target_compile_options(interpipe-cadence PRIVATE -Wall -Wextra -Werror)
enable_testing()
add_test(NAME interpipe-cadence COMMAND interpipe-cadence
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/moonlight-server/state/default/config.v7.toml)
set_tests_properties(interpipe-cadence PROPERTIES TIMEOUT 90)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME cadence-safety COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-safety.py
        $<TARGET_FILE:interpipe-cadence>
        ${CMAKE_CURRENT_SOURCE_DIR}/../../src/moonlight-server/state/default/config.v7.toml)
set_tests_properties(cadence-safety PROPERTIES TIMEOUT 30)
add_test(NAME sdr10-safety COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test-sdr10-safety.py)
set_tests_properties(sdr10-safety PROPERTIES TIMEOUT 10)
