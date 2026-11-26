cmake_minimum_required(VERSION 3.22)

# The firmware version comes from one file only.
file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/VERSION" PROJECT_VER LIMIT_COUNT 1)
# Configure again when it changes, so the firmware reports the new version.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/VERSION")

# core: decision code without ESP-IDF calls (also built by tests/run_tests.sh)
# platform: ESP-IDF glue
set(EXTRA_COMPONENT_DIRS core platform)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(c5_airdrop_v2)
