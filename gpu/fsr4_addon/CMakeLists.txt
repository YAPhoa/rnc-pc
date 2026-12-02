# SPDX-FileCopyrightText: Copyright 2026 IFreemz
# SPDX-FileCopyrightText: Copyright 2026 the rnc-pc contributors
# SPDX-License-Identifier: MIT
#
# rnc: ported from shadPS4-Bloodborne-DLSS-FSR fsr4_addon. Built by gpu/CMakeLists.txt
# (RNC_BUILD_FSR4, into out/fsr4/) from third_party/fsr-vulkan-fsr4 (FireBurn's FSR-Vulkan, MIT,
# commit 69fecd7c), or on its own:
#   cmake -S gpu/fsr4_addon -B build-fsr4 [-DFSR_VULKAN_ROOT=<FSR-Vulkan tree>]
#   cmake --build build-fsr4 --config Release
# The model files (FSR 4 v07 INT8) are not in this repository: tools/fetch_fsr4_models.py puts
# them next to the library in fsr4/.
#
# rnc_fsr4.dll (Windows) / rnc_fsr4.so (Linux), the optional FSR 4 add-on. The Vulkan loader
# import library comes from the Vulkan SDK, or VULKAN_LIBRARY.

cmake_minimum_required(VERSION 3.20)
project(rnc_fsr4 LANGUAGES C CXX)

set(FSR_VULKAN_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/fsr-vulkan-fsr4" CACHE PATH
    "FireBurn/FSR-Vulkan source tree (the FSR 4 v07 files)")
set(VULKAN_HEADERS "" CACHE PATH "Vulkan-Headers include directory (default: the system's)")
set(VULKAN_LIBRARY "" CACHE FILEPATH "vulkan-1 import library (default: Vulkan SDK)")

if (NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    message(FATAL_ERROR "The FSR 4 add-on is Windows x64 and Linux x64 only")
endif()
if (NOT EXISTS "${FSR_VULKAN_ROOT}/include/ffx_vk_fsr4_v07.h")
    message(FATAL_ERROR "Set FSR_VULKAN_ROOT to FSR-Vulkan (github.com/FireBurn/UniversalScalers-Vulkan)")
endif()
if (NOT VULKAN_LIBRARY)
    find_package(Vulkan REQUIRED)
    set(VULKAN_LIBRARY Vulkan::Vulkan)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")

add_library(rnc_fsr4 SHARED
    rnc_fsr4.cpp
    rnc_fsr4.h
    "${FSR_VULKAN_ROOT}/src/ffx_vk_fsr4_v07.c"
    "${FSR_VULKAN_ROOT}/src/ffx_vk_fsr4_v07_assets.c"
    "${FSR_VULKAN_ROOT}/src/ffx_vk_fsr4_v07_provider.c"
    "${FSR_VULKAN_ROOT}/src/ffx_vk_fsr4_v07_schedule.c")
target_include_directories(rnc_fsr4 PRIVATE "${FSR_VULKAN_ROOT}/include")
if (VULKAN_HEADERS)
    target_include_directories(rnc_fsr4 PRIVATE "${VULKAN_HEADERS}")
endif()
target_link_libraries(rnc_fsr4 PRIVATE "${VULKAN_LIBRARY}")
set_target_properties(rnc_fsr4 PROPERTIES PREFIX "") # rnc_fsr4.dll / rnc_fsr4.so
target_compile_definitions(rnc_fsr4 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
                           _CRT_SECURE_NO_WARNINGS)
if (MINGW)
    # Its C++ runtime inside: the DLL needs nothing from MSYS2 next to it in fsr4/.
    target_link_options(rnc_fsr4 PRIVATE -static)
endif()
if (NOT WIN32)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/exports.map" "{ global: RncFsr4GetApi; local: *; };")
    set_target_properties(rnc_fsr4 PROPERTIES C_VISIBILITY_PRESET hidden
                          CXX_VISIBILITY_PRESET hidden)
    target_link_options(rnc_fsr4 PRIVATE -Wl,--no-undefined -Wl,--exclude-libs,ALL
                        "-Wl,--version-script=${CMAKE_CURRENT_BINARY_DIR}/exports.map")
endif()
