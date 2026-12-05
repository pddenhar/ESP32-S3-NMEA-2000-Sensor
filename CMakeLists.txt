cmake_minimum_required(VERSION 3.22)

# The NMEA2000 core library still declares cmake_minimum_required(VERSION 3.0),
# which CMake 4 refuses outright. Raise the compatibility floor on its behalf.
# 3.10 rather than the 3.5 CMake 4 insists on, because anything below 3.10
# still draws a deprecation warning on every configure.
# Both forms are needed: the cache entry covers this configure, and the
# environment variable covers the separate `cmake -P` process that IDF spawns to
# scan component requirements, which does not inherit our cache. FORCE so that
# existing build directories pick up a change to the value.
set(CMAKE_POLICY_VERSION_MINIMUM 3.10 CACHE STRING "Floor for third-party CMakeLists" FORCE)
set(ENV{CMAKE_POLICY_VERSION_MINIMUM} 3.10)

# Hardware board profile: one of boards/<name>.defaults. Pass it once per build
# directory and it is remembered there:
#
#   idf.py -B build/rs485-can -DBOARD=esp32-s3-rs485-can build
#
# The profile is applied on top of the shared sdkconfig.defaults, and each board
# keeps its own sdkconfig.<board>, so building for one board never inherits
# settings left behind by another.
set(BOARD "esp32-s3-touch-lcd-4_3b" CACHE STRING "Hardware board profile (boards/<name>.defaults)")
file(GLOB _board_files RELATIVE "${CMAKE_CURRENT_LIST_DIR}/boards" "${CMAKE_CURRENT_LIST_DIR}/boards/*.defaults")
string(REPLACE ".defaults" "" _boards "${_board_files}")
set_property(CACHE BOARD PROPERTY STRINGS ${_boards})
if(NOT BOARD IN_LIST _boards)
    message(FATAL_ERROR "Unknown BOARD '${BOARD}'. Available: ${_boards}")
endif()
set(SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults;${CMAKE_CURRENT_LIST_DIR}/boards/${BOARD}.defaults")
set(SDKCONFIG "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.${BOARD}")
message(STATUS "Board: ${BOARD} (config ${SDKCONFIG})")

set(IDF_TARGET esp32s3)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Build only main and what it requires, not every component in ESP-IDF. Besides
# a faster build, this keeps out the Wi-Fi and Bluetooth stacks, which this
# project does not use and whose CMake files warn about each other.
idf_build_set_property(MINIMAL_BUILD ON)
project(nmea-2k-rudder)

# Lock Target: Fail hard if target is not esp32s3
if(NOT IDF_TARGET STREQUAL "esp32s3")
    message(FATAL_ERROR "Target '${IDF_TARGET}' is not supported. This project is specific to esp32s3. Please run: idf.py
  set-target esp32s3")
endif()
