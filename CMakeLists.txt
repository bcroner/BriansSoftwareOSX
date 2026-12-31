# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

cmake_minimum_required(VERSION 3.20)

file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/frameworks/Foundation/include/BSVersion.hpp" _version_line REGEX "define BOSX_VERSION")
string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" BOSX_VERSION "${_version_line}")
project(BriansSoftwareOSX VERSION ${BOSX_VERSION} LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

option(BOSX_BUILD_SHELL "Build the desktop shell (needs SDL2 and Dear ImGui)" ON)
option(BOSX_SANITIZE "Build with AddressSanitizer and UBSan" OFF)
if(BOSX_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

if(NOT EXISTS "${CMAKE_SOURCE_DIR}/deps/BriansSoftwareNet/src/bs_net.c")
    message(FATAL_ERROR "BriansSoftwareNet is missing. Run: git submodule update --init")
endif()

find_package(Threads REQUIRED)

add_library(bosx_warnings INTERFACE)
target_compile_options(bosx_warnings INTERFACE -Wall -Wextra)

add_library(bosx_net STATIC
    deps/BriansSoftwareNet/src/bs_net.c
    frameworks/Foundation/src/HostGateway.cpp
    frameworks/Foundation/src/OsxNetBridge.cpp
)
# bs_net defines its own htons/ntohl helpers and is built as freestanding C.
set_source_files_properties(deps/BriansSoftwareNet/src/bs_net.c PROPERTIES COMPILE_OPTIONS "-ffreestanding")
target_include_directories(bosx_net PUBLIC
    frameworks/Foundation/include
    deps/BriansSoftwareNet/include
)
target_link_libraries(bosx_net PRIVATE bosx_warnings PUBLIC Threads::Threads)

add_library(bosx_macho STATIC
    kernel/macho/MachOLoader.cpp
    kernel/emu/MachOEmulator.cpp
    kernel/emu/Arm64Assembler.cpp
    kernel/ipc/MachIPC.cpp
)
target_include_directories(bosx_macho PUBLIC
    kernel/macho
    kernel/emu
    kernel/ipc
)
target_link_libraries(bosx_macho PRIVATE bosx_warnings)

add_library(bosx_shell_core STATIC desktop/Shell/CommandInterpreter.cpp)
target_include_directories(bosx_shell_core PUBLIC desktop/Shell frameworks/Foundation/include)
target_link_libraries(bosx_shell_core PRIVATE bosx_warnings PUBLIC bosx_macho bosx_net)

if(BOSX_BUILD_SHELL)
    find_package(SDL2 REQUIRED)
    if(TARGET SDL2::SDL2)
        set(BOSX_SDL2 SDL2::SDL2)
    else()
        set(BOSX_SDL2 ${SDL2_LIBRARIES})
    endif()

    # A checkout in ThirdParty/imgui wins; otherwise a pinned release is downloaded.
    set(IMGUI_DIR "${CMAKE_SOURCE_DIR}/ThirdParty/imgui")
    if(NOT EXISTS "${IMGUI_DIR}/imgui.cpp")
        include(FetchContent)
        FetchContent_Declare(imgui_src
            GIT_REPOSITORY https://github.com/ocornut/imgui.git
            GIT_TAG v1.93.1
            GIT_SHALLOW TRUE
        )
        FetchContent_MakeAvailable(imgui_src)  # imgui has no CMakeLists, so this only downloads
        set(IMGUI_DIR "${imgui_src_SOURCE_DIR}")
    endif()
    add_library(imgui STATIC
        "${IMGUI_DIR}/imgui.cpp"
        "${IMGUI_DIR}/imgui_draw.cpp"
        "${IMGUI_DIR}/imgui_tables.cpp"
        "${IMGUI_DIR}/imgui_widgets.cpp"
        "${IMGUI_DIR}/backends/imgui_impl_sdl2.cpp"
        "${IMGUI_DIR}/backends/imgui_impl_sdlrenderer2.cpp"
    )
    target_include_directories(imgui SYSTEM PUBLIC
        "${IMGUI_DIR}"
        "${IMGUI_DIR}/backends"
        ${SDL2_INCLUDE_DIRS}
    )
    target_link_libraries(imgui PUBLIC ${BOSX_SDL2})

    add_executable(bosx-shell desktop/Shell/main.cpp)
    target_include_directories(bosx-shell PRIVATE frameworks/AppKit/include)
    target_link_libraries(bosx-shell PRIVATE bosx_warnings bosx_shell_core imgui)
endif()

enable_testing()
foreach(test bosx_tests test_bosx)
    add_executable(${test} tests/${test}.cpp)
    target_link_libraries(${test} PRIVATE bosx_warnings bosx_shell_core)
    target_compile_options(${test} PRIVATE -UNDEBUG)  # test_bosx checks with assert()
endforeach()
add_test(NAME bosx_core_tests COMMAND bosx_tests)
add_test(NAME bosx_unit_tests COMMAND test_bosx)
if(TARGET bosx-shell)
    add_test(NAME bosx_shell_smoke COMMAND bosx-shell --headless)
endif()

# Compiles samples/guest/guest.c to a real arm64 Mach-O and runs it, where the tools exist.
find_program(BOSX_CLANG clang)
find_program(BOSX_LD64_LLD NAMES ld64.lld ld64.lld-20 ld64.lld-19 ld64.lld-18 ld64.lld-17 ld64.lld-16)
if(BOSX_CLANG AND (APPLE OR BOSX_LD64_LLD))
    add_test(NAME bosx_guest_build
        COMMAND "${CMAKE_SOURCE_DIR}/scripts/build_guest.sh" "${CMAKE_BINARY_DIR}/guest.macho")
    add_test(NAME bosx_guest_run COMMAND bosx_tests --run-macho "${CMAKE_BINARY_DIR}/guest.macho")
    set_tests_properties(bosx_guest_build PROPERTIES FIXTURES_SETUP guest)
    set_tests_properties(bosx_guest_run PROPERTIES FIXTURES_REQUIRED guest
        PASS_REGULAR_EXPRESSION "primes below 10000: 1229.*table hash: 16719922726906995771.*fib\\(20\\): 6765.*exit status 0")
endif()
