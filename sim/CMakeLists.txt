cmake_minimum_required(VERSION 3.20)
project(wavelock_sim LANGUAGES CXX)

set(WAVELOCK_NUM_CHANNELS 8 CACHE STRING "Number of WDM wavelength channels")
if(NOT WAVELOCK_NUM_CHANNELS MATCHES "^[1-9][0-9]*$")
  message(FATAL_ERROR "WAVELOCK_NUM_CHANNELS must be a positive integer")
endif()

add_executable(wavelock_sim wavelock_sim.cpp)
target_compile_features(wavelock_sim PRIVATE cxx_std_20)
target_compile_definitions(wavelock_sim PRIVATE
  WAVELOCK_NUM_CHANNELS=${WAVELOCK_NUM_CHANNELS}
)
if(MSVC)
  target_compile_options(wavelock_sim PRIVATE /W4 /permissive-)
else()
  target_compile_options(wavelock_sim PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
