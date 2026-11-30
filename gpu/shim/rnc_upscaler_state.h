// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: what the running upscaler tells the VIDEO page (gpu/shim/rnc_display_page.cpp): whether the
// upscaler key can switch live in this run, and the size this start gave the game's render buffers.
// Set by RncUpscaler::Init (video_core/renderer_vulkan/rnc_upscaler.cpp) before the game runs; handled
// also by each live switch.
#pragma once

#include <atomic>
#include <cstdint>

namespace RncUpscale::State {

/// RncUpscale::CanSwitchTo for an upscaler other than off: false on 1.00 when no upscaler started
/// with the game (its vertex shaders were built without the jitter). Then only off switches live.
inline std::atomic<bool> can_turn_on{true};
/// The game's RenderBuffers size for this run (StartRenderSize of the start's settings); 0 until the
/// renderer has started.
inline std::atomic<uint32_t> game_width{0}, game_height{0};
/// The upscaler setting the renderer last acted on (RncUpscaler::Init, then each Switch), stored once
/// RncSharpen::running_backend holds the outcome; -1 before the renderer starts.
inline std::atomic<int> handled{-1};

} // namespace RncUpscale::State
