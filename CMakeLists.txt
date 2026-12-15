cmake_minimum_required(VERSION 3.21)
project(citadel_dsp VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Pure C++17 fixed-point DSP core
add_library(dsp_core INTERFACE)
target_include_directories(dsp_core INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})

# Host unit test binary
add_executable(dsp_test targets/tests/dsp_test.cpp)
target_link_libraries(dsp_test PRIVATE dsp_core)
