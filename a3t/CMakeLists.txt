# SPDX-FileCopyrightText: 2026 Raphael Eismann
# SPDX-License-Identifier: GPL-3.0-or-later
# JUCE's module code is compiled once, here: a juce:: target hands its module
# .cpp files to every target that links it publicly, so each consumer would
# carry its own copy. Distro JUCE builds also leave zlib to the system.
# A host that already has such a library names it in A3T_JUCE_TARGET instead.
if(A3T_JUCE_TARGET)
    if(NOT TARGET ${A3T_JUCE_TARGET})
        message(FATAL_ERROR "A3T_JUCE_TARGET names '${A3T_JUCE_TARGET}', which is not a target")
    endif()
    set(A3T_JUCE ${A3T_JUCE_TARGET})
else()
    find_package(ZLIB REQUIRED)
    add_library(a3t-juce STATIC)
    target_link_libraries(a3t-juce PRIVATE juce::juce_core ZLIB::ZLIB)
    target_compile_definitions(a3t-juce PUBLIC
        JUCE_STANDALONE_APPLICATION=1
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0)
    target_compile_definitions(a3t-juce INTERFACE $<TARGET_PROPERTY:a3t-juce,COMPILE_DEFINITIONS>)
    target_include_directories(a3t-juce INTERFACE $<TARGET_PROPERTY:a3t-juce,INCLUDE_DIRECTORIES>)
    target_link_libraries(a3t-juce INTERFACE ZLIB::ZLIB)
    set(A3T_JUCE a3t-juce)
endif()

# The reader: what a player needs to list, open and decode a file (and apply its sidecar).
add_library(a3t-read STATIC src/Model.cpp src/NoteValue.cpp src/Events.cpp src/Json.cpp src/Sidecar.cpp src/Derived.cpp src/Audio.cpp src/Reader.cpp src/Attachments.cpp src/Limits.cpp src/MkvScan.cpp src/AvFormat.cpp src/Cache.cpp)
target_include_directories(a3t-read PUBLIC include)
target_link_libraries(a3t-read PUBLIC ${A3T_JUCE} PkgConfig::LIBAV_READ)

# Everything: the reader plus writing, merging, rewriting and the seek benchmark.
add_library(a3t STATIC src/Merge.cpp src/MkvMuxer.cpp src/TrackSource.cpp src/WriteSteps.cpp src/Writer.cpp src/Rewrite.cpp src/InPlace.cpp src/Bench.cpp)
target_link_libraries(a3t PUBLIC a3t-read PkgConfig::LIBAV_RESAMPLE)

if(A3T_LIBRARY_ONLY)
    return()
endif()

add_executable(a3t-tests tests/Smoke.cpp tests/NoteValue.cpp tests/Events.cpp tests/EventPose.cpp tests/Model.cpp tests/Json.cpp tests/Sidecar.cpp tests/Merge.cpp tests/Derived.cpp tests/Audio.cpp tests/Writer.cpp tests/Rewrite.cpp tests/Reader.cpp tests/Cli.cpp tests/Bench.cpp tests/Attachments.cpp tests/StemSource.cpp tests/TrackTags.cpp tests/Limits.cpp tests/InPlace.cpp tests/AddStems.cpp tests/Levels.cpp tests/Cache.cpp tests/TestCacheDir.cpp)
target_link_libraries(a3t-tests PRIVATE a3t GTest::gtest_main)
# The writer tests inspect the container through the internal libav helpers.
target_include_directories(a3t-tests PRIVATE src)
# The CLI tests (Task 10) run the built binary; building the tests builds it.
add_dependencies(a3t-tests a3t-cli)
target_compile_definitions(a3t-tests PRIVATE A3T_CLI_PATH="$<TARGET_FILE:a3t-cli>")
add_test(NAME a3t-tests COMMAND a3t-tests)

# The reader on its own: links a3t-read only, so a writer dependency breaks the build, and the
# second test fails if writer symbols got in anyway.
add_executable(a3t-read-check tests/ReadTarget.cpp)
target_link_libraries(a3t-read-check PRIVATE a3t-read GTest::gtest_main)
add_test(NAME a3t-read-check COMMAND a3t-read-check)
add_test(NAME a3t-read-no-writer
    COMMAND sh -c "! ${CMAKE_NM} -C \"$1\" | grep -E 'a3t::(writeTrack|rewriteMetadata)'" sh $<TARGET_FILE:a3t-read-check>)
