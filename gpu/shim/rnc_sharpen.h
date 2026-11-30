// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: output sharpening (key sharpness, 0 off to 10), what a settings
// page needs: the level, whether it can sharpen here and which pass does. The level is live: a
// page sets it with RncSettings::Parse(RncSettings::Get(), "sharpness", value) (after SaveKeys) and
// the next frame uses it. The renderer fills in the rest once it has started
// (video_core/renderer_vulkan/rnc_sharpen.cpp, rnc_upscaler.cpp).
#pragma once

#include <atomic>

#include "rnc_settings.h"
#include "rnc_upscaler_math.h"

namespace RncSharpen {

/// The upscaler backend that started (RncUpscale::Backend; Off when none did): set by RncUpscaler::Init.
inline std::atomic<int> running_backend{RncUpscale::Off};
/// False once the runner's RCAS pass could not be built on this GPU (push descriptors, a blit into the
/// display format): then only an FSR backend sharpens.
inline std::atomic<bool> standalone_ready{true};

struct Status {
    int level;                ///< 0 (off) to 10, the value in use
    bool available;           ///< sharpening works in this configuration
    RncUpscale::SharpenPath path; ///< which pass applies it
    const char* note;         ///< a few words on that pass, for the page's description
};

inline Status Current() {
    const auto path = RncUpscale::SharpenPathFor(running_backend.load(std::memory_order_relaxed));
    return {RncSettings::Get().sharpness.load(std::memory_order_relaxed),
            path == RncUpscale::SharpenPath::Backend || standalone_ready.load(std::memory_order_relaxed), path,
            RncUpscale::SharpenNote(path)};
}

} // namespace RncSharpen
