# SPDX-License-Identifier: GPL-2.0-or-later
cmake_minimum_required(VERSION 3.20)
project(trident_z5_for_icue CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Compiler settings first: CMAKE_MSVC_RUNTIME_LIBRARY and add_compile_options
# only apply to targets created after them, and tz5_core is linked into
# tz5svc, so it must use the same (static) MSVC runtime.
if(WIN32)
    if(MSVC)
        add_compile_options(/W4 /permissive- /utf-8)
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")   # no VC++ redist needed
        add_compile_definitions(_CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
    else()   # MinGW, used for cross-compile checks
        add_compile_options(-Wall -Wextra)
        add_link_options(-static -static-libgcc -static-libstdc++)
        add_compile_definitions(UNICODE _UNICODE)
    endif()
    add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
endif()

# Platform-independent core, covered by tz5_tests on any OS.
add_library(tz5_core STATIC
    src/common/protocol.cpp
    src/service/ene_dram.cpp
    src/service/dimm_service.cpp)
target_include_directories(tz5_core PUBLIC src)

find_package(Threads REQUIRED)
add_executable(tz5_tests tests/test_main.cpp)
target_link_libraries(tz5_tests PRIVATE tz5_core Threads::Threads)
enable_testing()
add_test(NAME tz5_tests COMMAND tz5_tests)

if(WIN32)
    add_library(tz5_win STATIC src/common/winutil.cpp)
    target_link_libraries(tz5_win PUBLIC shell32 ole32)

    # Service: owns SMBus access through PawnIO, runs as LocalSystem.
    add_executable(tz5svc src/service/service_main.cpp src/service/smbus_pawnio.cpp)
    target_link_libraries(tz5svc PRIVATE tz5_core tz5_win advapi32)
    if(NOT MSVC)
        target_link_options(tz5svc PRIVATE -municode)
    endif()

    # iCUE plugin DLL: loaded by iCUEDevicePluginHost.exe, talks to tz5svc.
    add_library(TridentZ5ForIcue SHARED
        src/common/protocol.cpp
        src/plugin/plugin.cpp
        src/plugin/pipe_client.cpp
        src/plugin/device_description.cpp)
    target_include_directories(TridentZ5ForIcue PRIVATE src)
    target_link_libraries(TridentZ5ForIcue PRIVATE tz5_win bcrypt)
    set_target_properties(TridentZ5ForIcue PROPERTIES PREFIX "")
endif()
