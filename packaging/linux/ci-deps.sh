#!/usr/bin/env bash
# Linux build dependencies on Ubuntu 24.04 (.github/workflows/build.yml). Its glibc (2.39) is the
# oldest one players can have: SteamOS, Bazzite/Fedora, Debian 13 and Ubuntu 24.04 or newer.
# What 24.04 lacks or ships too old is built into /usr/local: Vulkan-Headers, VMA, SDL3,
# SPIRV-Headers and SPIRV-Tools.
set -euo pipefail
sudo=$([[ $(id -u) == 0 ]] || echo sudo)
export DEBIAN_FRONTEND=noninteractive
$sudo apt-get update
$sudo apt-get install -y --no-install-recommends \
    clang-18 lld-18 llvm-18 libstdc++-14-dev cmake ninja-build pkg-config git curl ca-certificates file patchelf \
    libvulkan-dev glslang-tools spirv-headers libboost-dev libfmt-dev libxxhash-dev libzydis-dev robin-map-dev \
    libavcodec-dev libavformat-dev libavutil-dev libswscale-dev libswresample-dev \
    libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxtst-dev libxfixes-dev \
    libxinerama-dev libxkbcommon-dev libwayland-dev wayland-protocols libdecor-0-dev libdrm-dev libgbm-dev \
    libegl-dev libasound2-dev libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev libibus-1.0-dev \
    python3 make
# No cc on a fresh install (the CI image has one): what is built below uses clang-18 too, and
# build.sh then needs CC=clang-18 CXX=clang++-18.
export CC=${CC:-clang-18} CXX=${CXX:-clang++-18}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
# Vulkan-Headers (and Vulkan-Hpp): 24.04 has 1.3.275, the renderer needs 1.4 types.
VULKAN_HEADERS=${VULKAN_HEADERS:-vulkan-sdk-1.4.357.0}
git clone -q --depth 1 -b "$VULKAN_HEADERS" https://github.com/KhronosGroup/Vulkan-Headers "$work/vulkan-headers"
cmake -S "$work/vulkan-headers" -B "$work/vulkan-headers/build" -G Ninja -DCMAKE_INSTALL_PREFIX=/usr/local >/dev/null
$sudo cmake --install "$work/vulkan-headers/build" >/dev/null
# Vulkan Memory Allocator: header only, not packaged in 24.04.
VMA=${VMA:-v3.1.0}
$sudo curl -fsSL -o /usr/local/include/vk_mem_alloc.h \
    "https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator/$VMA/include/vk_mem_alloc.h"
# SDL3: not packaged in 24.04. The release tarball, else the same tag's source archive (GitHub's
# release downloads can fail for a while with 504 while the archive service still answers).
SDL=${SDL:-3.4.16}
if ! curl -fsSL --retry 3 "https://github.com/libsdl-org/SDL/releases/download/release-$SDL/SDL3-$SDL.tar.gz" | tar xz -C "$work"; then
    rm -rf "$work/SDL3-$SDL" && mkdir -p "$work/SDL3-$SDL"
    curl -fsSL --retry 3 "https://github.com/libsdl-org/SDL/archive/refs/tags/release-$SDL.tar.gz" |
        tar xz --strip-components=1 -C "$work/SDL3-$SDL"
fi
cmake -S "$work/SDL3-$SDL" -B "$work/sdl" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr/local \
    -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF >/dev/null
ninja -C "$work/sdl" >/dev/null
$sudo ninja -C "$work/sdl" install >/dev/null
# SPIRV-Headers and SPIRV-Tools (static, for ffx-vk-linux: upscaler=amdfsr4): 24.04's SPIRV-Tools
# (2023) predates SPV_EXT_float8 (v2025.3), and ffx-vk-linux, which parses AMD's shaders with it,
# rejects FSR 4's on RX 9000 GPUs (capability 4213, Float8CooperativeMatrixEXT).
SPIRV=${SPIRV:-vulkan-sdk-1.4.357.0}
git clone -q --depth 1 -b "$SPIRV" https://github.com/KhronosGroup/SPIRV-Headers "$work/spirv-headers"
git clone -q --depth 1 -b "$SPIRV" https://github.com/KhronosGroup/SPIRV-Tools "$work/spirv-tools"
cmake -S "$work/spirv-headers" -B "$work/spirv-headers/build" -G Ninja -DCMAKE_INSTALL_PREFIX=/usr/local \
    -DSPIRV_HEADERS_ENABLE_TESTS=OFF >/dev/null
$sudo cmake --install "$work/spirv-headers/build" >/dev/null
cmake -S "$work/spirv-tools" -B "$work/spirv-tools/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr/local -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DBUILD_SHARED_LIBS=OFF \
    -DSPIRV-Headers_SOURCE_DIR="$work/spirv-headers" -DSPIRV_SKIP_TESTS=ON -DSPIRV_SKIP_EXECUTABLES=ON \
    -DSPIRV_WERROR=OFF -DSPIRV_TOOLS_BUILD_STATIC=ON >/dev/null
ninja -C "$work/spirv-tools/build" >/dev/null
$sudo ninja -C "$work/spirv-tools/build" install >/dev/null
$sudo ldconfig
