// SPDX-License-Identifier: MIT
// rnc: forced into every source of the FSR 3.1 library (after eFMann's fsr3_linux/linux_compat.h):
// what AMD's MSVC-only sources expect, and FSR-Vulkan's portability helpers on non-Windows.
#pragma once
#ifdef __cplusplus
#include <memory>
#include <new>
#include "../portability/ffx_1_1_4_portability.hpp"
#endif
#ifndef _WIN32
#define __declspec(x) __attribute__((visibility("default")))
#endif
