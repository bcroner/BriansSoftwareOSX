# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (C) 2026 Brian Croner - BriansSoftwareOSX

cmake_minimum_required(VERSION 3.20)
project(BriansSoftwareOSX VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(SDL2 REQUIRED)

add_library(bosx_net STATIC
    deps/BriansSoftwareNet/src/bs_net.c
    frameworks/Foundation/src/OsxNetBridge.cpp
)
target_include_directories(bosx_net PUBLIC
    frameworks/Foundation/include
    deps/BriansSoftwareNet/include
)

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

set(IMGUI_DIR "${CMAKE_SOURCE_DIR}/ThirdParty/imgui")
add_library(imgui STATIC
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_sdl2.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_sdlrenderer2.cpp"
)
target_include_directories(imgui PUBLIC
    "${IMGUI_DIR}"
    "${IMGUI_DIR}/backends"
    ${SDL2_INCLUDE_DIRS}
)

add_executable(bosx-shell
    desktop/Shell/main.cpp
)
target_include_directories(bosx-shell PRIVATE
    frameworks/Foundation/include
    frameworks/AppKit/include
    kernel/macho
    kernel/emu
    kernel/ipc
    ${SDL2_INCLUDE_DIRS}
)
target_link_libraries(bosx-shell PRIVATE
    bosx_macho
    bosx_net
    imgui
    ${SDL2_LIBRARIES}
)

enable_testing()
add_executable(bosx_tests
    tests/bosx_tests.cpp
)
target_link_libraries(bosx_tests PRIVATE
    bosx_macho
    bosx_net
)
add_test(NAME bosx_core_tests COMMAND bosx_tests)
