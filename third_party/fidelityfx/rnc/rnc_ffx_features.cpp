// SPDX-License-Identifier: MIT
// rnc: ffx-api hands the backend only the device, so the SDK's portable Vulkan backend would treat
// every optional feature as off (and pick its slow FP32 shaders). The host says which features it
// enabled at device creation before it creates a context: rncFfxSetEnabledFeatures, exported next
// to the five ffx-api entry points. Called by backends.cpp (patched) for each new context.

#include <FidelityFX/host/backends/vk/ffx_vk.h>

namespace {
VkBool32 float16, subgroup_size_control, compute_full_subgroups, synchronization2;
}

#ifdef _WIN32
#define RNC_FFX_EXPORT __declspec(dllexport)
#else
#define RNC_FFX_EXPORT __attribute__((visibility("default")))
#endif

extern "C" RNC_FFX_EXPORT void rncFfxSetEnabledFeatures(
    VkBool32 shader_float16, VkBool32 subgroup_size, VkBool32 full_subgroups, VkBool32 sync2) {
    float16 = shader_float16;
    subgroup_size_control = subgroup_size;
    compute_full_subgroups = full_subgroups;
    synchronization2 = sync2;
}

void rncFfxEnabledFeatures(VkDeviceContext* context) {
    context->shaderFloat16Enabled = float16;
    context->subgroupSizeControlEnabled = subgroup_size_control;
    context->computeFullSubgroupsEnabled = compute_full_subgroups;
    context->synchronization2Enabled = synchronization2;
}
