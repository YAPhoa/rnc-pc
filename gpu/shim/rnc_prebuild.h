// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: what the shader prebuild (shadps4/video_core/renderer_vulkan/rnc_prebuild.cpp) needs from
// the runner: the dump it reads the listed shaders from.
#pragma once

#include <string>

namespace RncPrebuild {

/// rnc_gpu_init: the dump folder (RncGpuConfig::game_dir); null leaves RNC_GAME_DIR. `update`:
/// the game update over it (RncGpuConfig::update_dir); null leaves RNC_UPDATE_DIR.
void SetGameDir(const char* dir, const char* update = nullptr);
/// The dump folder, empty when unknown.
const std::string& GameDir();
/// The game update over it, empty when none.
const std::string& UpdateDir();

} // namespace RncPrebuild
