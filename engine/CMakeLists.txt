cmake_minimum_required(VERSION 3.20)
project(ArshRecoveryEngine VERSION 1.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

option(ARSH_BUILD_TESTS "Build GoogleTest suite" ON)
option(ARSH_SANITIZE "Build with AddressSanitizer + UBSan (non-MSVC)" OFF)

set(ENGINE_SOURCES
    src/common/sha256.cpp
    src/common/crc32.cpp
    src/common/json.cpp
    src/common/inflate.cpp
    src/common/lznt1.cpp
    src/fs/lostpart.cpp
    src/fs/ext4.cpp
    src/fs/hfsplus.cpp
    src/fs/apfs_refs.cpp
    src/io/device.cpp
    src/fs/partition.cpp
    src/fs/ntfs.cpp
    src/fs/fat32.cpp
    src/fs/exfat.cpp
    src/carve/source.cpp
    src/carve/formats.cpp
    src/carve/carver.cpp
    src/recovery/recovery.cpp
    src/imaging/imager.cpp
    src/platform/fileio.cpp
    src/platform/disks.cpp
)

add_library(arsh_core STATIC ${ENGINE_SOURCES})
target_include_directories(arsh_core PUBLIC include src)

if(MSVC)
    target_compile_options(arsh_core PRIVATE /W4 /permissive- /guard:cf /sdl /utf-8)
    target_compile_definitions(arsh_core PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    target_compile_options(arsh_core PRIVATE -Wall -Wextra -Wno-unused-parameter)
    if(ARSH_SANITIZE)
        target_compile_options(arsh_core PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(arsh_core PUBLIC -fsanitize=address,undefined)
    endif()
endif()

# Shared library exposing the C ABI (ArshEngine.dll on Windows).
add_library(ArshEngine SHARED src/capi/capi.cpp)
target_link_libraries(ArshEngine PRIVATE arsh_core)
target_compile_definitions(ArshEngine PRIVATE ARSH_ENGINE_BUILD=1)
set_target_properties(ArshEngine PROPERTIES OUTPUT_NAME ArshEngine PREFIX "")
if(WIN32 AND NOT MSVC)
    target_link_options(ArshEngine PRIVATE -static -static-libgcc -static-libstdc++)
endif()

if(ARSH_BUILD_TESTS)
    enable_testing()
    set(ARSH_GTEST_SOURCE_DIR "" CACHE PATH "Build GoogleTest from this source tree (cross builds)")
    if(ARSH_GTEST_SOURCE_DIR)
        set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
        add_subdirectory(${ARSH_GTEST_SOURCE_DIR} ${CMAKE_BINARY_DIR}/googletest EXCLUDE_FROM_ALL)
        if(NOT TARGET GTest::gtest)
            add_library(GTest::gtest ALIAS gtest)
        endif()
    else()
        find_package(GTest QUIET)
    endif()
    if(NOT TARGET GTest::gtest)
        include(FetchContent)
        FetchContent_Declare(googletest URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.zip)
        set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(googletest)
    endif()
    add_executable(arsh_tests
        tests/test_main.cpp
        tests/test_common.cpp
        tests/test_partition.cpp
        tests/test_ntfs.cpp
        tests/test_fat32.cpp
        tests/test_exfat.cpp
        tests/test_formats.cpp
        tests/test_carver.cpp
        tests/test_recovery.cpp
    tests/test_accuracy.cpp
    tests/test_phase2.cpp
    tests/test_phase4.cpp
    tests/test_phase5.cpp
        tests/test_imaging.cpp
        tests/test_capi.cpp
        src/capi/capi.cpp
    )
    target_compile_definitions(arsh_tests PRIVATE ARSH_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
                                                  ARSH_ENGINE_BUILD=1)
    target_include_directories(arsh_tests PRIVATE tests)
    target_link_libraries(arsh_tests PRIVATE arsh_core GTest::gtest)
    if(WIN32 AND NOT MSVC)
        target_link_options(arsh_tests PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
    if(NOT CMAKE_CROSSCOMPILING)
        include(GoogleTest)
        gtest_discover_tests(arsh_tests DISCOVERY_TIMEOUT 60)
    endif()
endif()
