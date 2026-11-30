// SPDX-FileCopyrightText: Copyright 2026 IFreemz
// SPDX-License-Identifier: MIT
//
// C interface between rnc-pc and the optional FSR 4 add-on
// (fsr4/rnc_fsr4.dll, fsr4/rnc_fsr4.so). The add-on runs the FSR 4 v07 INT8 model through
// FireBurn's FSR-Vulkan; its model files sit next to the DLL. rnc-pc loads it
// at runtime when present.

#pragma once

#include <stdint.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RNC_FSR4_ABI 4

typedef void (*RncFsr4LogFn)(int warning, const char* message);

typedef struct RncFsr4Image {
    VkImage image;
    VkImageView view;
    VkImageLayout layout; // current layout, restored after the dispatch
    uint32_t width;
    uint32_t height;
    uint32_t ffx_format; // FFX surface format of the view
} RncFsr4Image;

typedef struct RncFsr4Context {
    uint32_t render_width;
    uint32_t render_height;
    uint32_t output_width;
    uint32_t output_height;
} RncFsr4Context;

typedef struct RncFsr4Evaluate {
    RncFsr4Image color;  // sampled
    RncFsr4Image depth;  // sampled, hardware depth
    RncFsr4Image motion; // sampled, current to previous, times motion_scale = render pixels
    RncFsr4Image output; // storage, general layout
    float jitter_x, jitter_y;
    float motion_scale_x, motion_scale_y;
    float frame_ms;
    float camera_near, camera_far, fov_y;
    int32_t reset;
    int32_t hdr; // 0: LDR, 1: linear HDR with automatic exposure, 2: linear HDR, exposure 1
    float sharpness; // RCAS amount 0..1 (FidelityFX's sharpness); 0 = no sharpening (ABI 4)
} RncFsr4Evaluate;

enum {
    RNC_FSR4_FAILED = 0,   // nothing recorded; the frame id was not used
    RNC_FSR4_OK = 1,       // recorded; retire the frame id once the GPU finished it
    RNC_FSR4_BUSY = 2,     // no free frame slot: retire finished frames and try again
    RNC_FSR4_ABANDONED = 3 // begun but not recorded; still retire the frame id
};

typedef struct RncFsr4Api {
    uint32_t abi;
    // directory holds the model files (UTF-16).
    int32_t (*Configure)(const wchar_t* directory, RncFsr4LogFn log);
    int32_t (*Initialize)(VkPhysicalDevice physical, VkDevice device);
    int32_t (*HasContext)(const RncFsr4Context* context);
    // The caller must have drained the GPU if a context exists.
    int32_t (*CreateContext)(const RncFsr4Context* context);
    int32_t (*Evaluate)(VkCommandBuffer command, const RncFsr4Evaluate* evaluate,
                        uint64_t frame_id);
    void (*Retire)(uint64_t completed_frame_id);
    // The caller must have drained the GPU.
    void (*ReleaseContext)(void);
    const char* (*Problem)(void);
} RncFsr4Api;

typedef const RncFsr4Api* (*RncFsr4GetApiFn)(void);

#ifdef __cplusplus
}
#endif
