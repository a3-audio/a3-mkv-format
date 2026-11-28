# SPDX-FileCopyrightText: 2026 Raphael Eismann
# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.22)
project(a3-mkv-format VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# A host application (StemDeck) adds this directory with A3T_LIBRARY_ONLY=ON and names its own
# JUCE library target in A3T_JUCE_TARGET, so the reader compiles against the one JUCE of the app.
option(A3T_LIBRARY_ONLY "Only the libraries a3t-read and a3t: no tests, no CLI" OFF)
set(A3T_JUCE_TARGET "" CACHE STRING
    "Existing JUCE library target to link instead of building a3t-juce (empty: build a3t-juce)")

if(NOT A3T_JUCE_TARGET)
    find_package(JUCE CONFIG REQUIRED)
endif()
find_package(PkgConfig REQUIRED)
# The reader decodes only: no libswresample, so a host that plays files does not link it.
pkg_check_modules(LIBAV_READ REQUIRED IMPORTED_TARGET libavformat libavcodec libavutil)
# The writer's 44.1 kHz / 24 bit conversion (same FFmpeg source package).
pkg_check_modules(LIBAV_RESAMPLE REQUIRED IMPORTED_TARGET libswresample)

if(NOT A3T_LIBRARY_ONLY)
    find_package(GTest REQUIRED)
    # Before add_subdirectory: add_test in a3t/ registers only when testing is already on.
    enable_testing()
endif()
add_subdirectory(a3t)
if(A3T_LIBRARY_ONLY)
    return()
endif()

add_executable(a3t-cli cli/main.cpp)
# bin/ because build/a3t is the library's directory
set_target_properties(a3t-cli PROPERTIES OUTPUT_NAME a3t
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
target_link_libraries(a3t-cli PRIVATE a3t)
