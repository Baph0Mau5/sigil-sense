# ESP-IDF v5.4+ project (ESP32-C5 support). Build via ./build.sh <target>.
cmake_minimum_required(VERSION 3.16)
# The firmware version lives in VERSION (one line, e.g. 1.0); bump it there for a release.
file(STRINGS ${CMAKE_CURRENT_LIST_DIR}/VERSION SIGIL_VERSION LIMIT_COUNT 1)
set(PROJECT_VER "${SIGIL_VERSION}")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(sigil-sense)
