cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# The version an update compares (main/ota.c): CI sets KNOB_VERSION to the release tag (v1.2.3).
# Local builds take `git describe` (ESP-IDF's default), which the knob treats as a dev build.
if(DEFINED ENV{KNOB_VERSION} AND NOT "$ENV{KNOB_VERSION}" STREQUAL "")
    set(PROJECT_VER "$ENV{KNOB_VERSION}")
endif()
project(knob_starter)
