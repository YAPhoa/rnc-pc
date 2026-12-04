# SPDX-FileCopyrightText: Copyright 2026 IFreemz
# SPDX-FileCopyrightText: Copyright 2026 the rnc-pc contributors
# SPDX-License-Identifier: MIT
#
# rnc_dlss.dll (Windows) / rnc_dlss.so (Linux): the DLSS bridge, the only code linking the NVIDIA
# DLSS SDK (github.com/NVIDIA/DLSS). Never part of the GPL runner; built on its own and only when
# DLSS_SDK_ROOT is given (DLSS_SDK_ROOT=<SDK> bash build.sh does these two steps):
#   cmake -S gpu/dlss_bridge -B out/dlss -G Ninja -DCMAKE_BUILD_TYPE=Release -DDLSS_SDK_ROOT=<SDK>
#   ninja -C out/dlss
# Its file and NVIDIA's runtime (nvngx_dlss.dll / libnvidia-ngx-dlss.so.*) go next to rnc-pc.
# Whether a release may ship them is a licensing question (NVIDIA DLSS SDK LICENSE.txt).

cmake_minimum_required(VERSION 3.20)
project(rnc_dlss LANGUAGES CXX)

set(DLSS_SDK_ROOT "" CACHE PATH "NVIDIA DLSS SDK root (contains include/ and lib/)")
if (NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR NOT (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    message(FATAL_ERROR "The DLSS bridge is Windows x64 and Linux x64 only")
endif()
if (NOT EXISTS "${DLSS_SDK_ROOT}/include/nvsdk_ngx_vk.h")
    message(FATAL_ERROR "Set DLSS_SDK_ROOT to the NVIDIA DLSS SDK (github.com/NVIDIA/DLSS)")
endif()
find_package(Vulkan REQUIRED)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_library(rnc_dlss SHARED rnc_dlss_bridge.cpp rnc_dlss_bridge.h)
target_include_directories(rnc_dlss PRIVATE "${DLSS_SDK_ROOT}/include")
target_link_libraries(rnc_dlss PRIVATE Vulkan::Headers)
set_target_properties(rnc_dlss PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden)
if (WIN32)
    # MSYS2 CLANG64 links the static NGX library built for the MSVC ABI (nvsdk_ngx_s.lib).
    target_link_libraries(rnc_dlss PRIVATE "${DLSS_SDK_ROOT}/lib/Windows_x86_64/x64/nvsdk_ngx_s.lib")
    target_compile_definitions(rnc_dlss PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    if (MINGW)
        # Its objects name MSVC's static runtime as default libraries, which MinGW lacks; the few
        # MSVC symbols they use come from rnc_msvc_crt.cpp. The bridge links its C++ runtime
        # statically, so rnc_dlss.dll needs nothing beside it but NVIDIA's runtime.
        target_sources(rnc_dlss PRIVATE rnc_msvc_crt.cpp)
        target_link_options(rnc_dlss PRIVATE -static -Wl,-Xlink=-nodefaultlib:libcmt
                            -Wl,-Xlink=-nodefaultlib:oldnames -Wl,-Xlink=-nodefaultlib:libcpmt)
    endif()
else()
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/exports.map" "{ global: RncDlssGetApi; local: *; };")
    target_link_libraries(rnc_dlss PRIVATE "${DLSS_SDK_ROOT}/lib/Linux_x86_64/libnvsdk_ngx.a" ${CMAKE_DL_LIBS})
    target_link_options(rnc_dlss PRIVATE -Wl,--no-undefined -Wl,--exclude-libs,ALL
                        "-Wl,--version-script=${CMAKE_CURRENT_BINARY_DIR}/exports.map")
endif()
