// SPDX-FileCopyrightText: Copyright 2026 IFreemz
// SPDX-FileCopyrightText: Copyright 2026 the rnc-pc contributors
// SPDX-License-Identifier: MIT
//
// C interface between rnc-pc and rnc_dlss.dll / rnc_dlss.so, the only code that uses the NVIDIA
// DLSS (NGX) SDK (after shadPS4-Bloodborne-DLSS-FSR's shadps4_dlss_bridge.h, upscaling only). The
// runner contains no NVIDIA code: it loads the bridge at run time when the file is next to it
// (video_core/renderer_vulkan/rnc_upscaler.cpp) and renders as before when it is absent.

#pragma once

#include <stdint.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RNC_DLSS_BRIDGE_ABI 1

typedef void (*RncDlssLogFn)(int warning, const char* message);

typedef struct RncDlssImage {
    VkImage image;
    VkImageView view;
    VkImageSubresourceRange range;
    VkFormat format;
    uint32_t width;
    uint32_t height;
} RncDlssImage;

typedef struct RncDlssFeature {
    uint32_t input_width;
    uint32_t input_height;
    uint32_t output_width;
    uint32_t output_height;
    int32_t quality;        // 0 DLAA, 1 Quality, 2 Balanced, 3 Performance, 4 Ultra Performance
    int32_t depth_inverted; // 1 = near
    uint32_t preset;        // NVSDK_NGX_DLSS_Hint_Render_Preset value, 0 = driver default
    int32_t hdr;            // 1: linear HDR colour with automatic exposure, 0: LDR
} RncDlssFeature;

typedef struct RncDlssEvaluate {
    RncDlssImage color;  // sampled
    RncDlssImage depth;  // sampled, hardware depth
    RncDlssImage motion; // sampled, render pixels, current to previous
    RncDlssImage output; // storage, general layout
    float jitter_x;      // render pixels
    float jitter_y;
    float motion_scale_x;
    float motion_scale_y;
    int32_t reset;
    float frame_ms;
} RncDlssEvaluate;

typedef struct RncDlssApi {
    uint32_t abi;
    // UTF-16 paths: where nvngx_dlss lives, and a writable data directory.
    int32_t (*Configure)(const wchar_t* dll_directory, const wchar_t* data_directory, RncDlssLogFn log);
    // The extensions NGX needs, enabled by the runner when it creates the instance and device
    // (vk_platform.cpp, vk_instance.cpp). The arrays stay valid until Shutdown.
    int32_t (*InstanceExtensions)(uint32_t* count, const VkExtensionProperties** extensions);
    int32_t (*DeviceExtensions)(VkInstance instance, VkPhysicalDevice physical, uint32_t* count,
                                const VkExtensionProperties** extensions);
    int32_t (*Initialize)(VkInstance instance, VkPhysicalDevice physical, VkDevice device,
                          PFN_vkGetInstanceProcAddr get_instance_proc,
                          PFN_vkGetDeviceProcAddr get_device_proc);
    int32_t (*CreateFeature)(VkCommandBuffer command, const RncDlssFeature* feature);
    int32_t (*Evaluate)(VkCommandBuffer command, const RncDlssEvaluate* evaluate);
    // The caller must have drained the GPU.
    void (*ReleaseFeature)(void);
    void (*Shutdown)(void);
} RncDlssApi;

typedef const RncDlssApi* (*RncDlssGetApiFn)(void);

#ifdef __cplusplus
}
#endif
