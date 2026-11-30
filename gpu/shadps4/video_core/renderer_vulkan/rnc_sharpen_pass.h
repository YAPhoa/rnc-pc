// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: the runner's standalone sharpening pass (setting sharpness; gpu/shim/rnc_sharpen.h for the page):
// AMD's RCAS (host_shaders/rnc_rcas.comp) as a compute pass, for the
// paths whose upscaler does not sharpen itself:
// - DLSS / DLAA: between the upscale and its copy into the display buffer (rnc_upscaler.cpp);
// - no upscaler: in place on the display buffer, right after the pass that writes the scene into it
//   (RncUpscale::IsScenePresent) and before the HUD is drawn over it, so the HUD stays as it is.
// FSR 3.1, the FSR 4 add-on and AMD FSR 4.1 run their own RCAS instead. Level 0 records nothing.
#pragma once

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

VK_DEFINE_HANDLE(VmaAllocation)

namespace VideoCore {
struct Image;
}

namespace Vulkan {

class Instance;
class Scheduler;
class Runtime;

class RncSharpenPass {
public:
    static RncSharpenPass& Get();

    /// Once, by the Rasterizer (GPU thread): builds the pass; on failure the standalone path is off
    /// (::RncSharpen::standalone_ready) and logged.
    void Init(const Instance& instance, Scheduler& scheduler, Runtime& runtime);
    bool Ready() const {
        return pipeline != vk::Pipeline{};
    }
    /// The level in use (settings sharpness, live), 0 when the pass cannot run.
    int Level() const;

    /// GPU thread, before recording a pass: its output image at `extent` (remade, GPU drained, when
    /// the size changes). False when it cannot be made.
    bool Prepare(vk::Extent2D extent);
    /// Records RCAS (into a command buffer, inside a scheduler record): `source` (sampled in
    /// `layout`, its writes made visible to compute by the caller) -> Output(), which it leaves in
    /// TRANSFER_SRC_OPTIMAL for a blit. `hdr`: linear HDR colour.
    struct Pass {
        vk::Pipeline pipeline;
        vk::PipelineLayout layout;
        vk::Sampler sampler;
        vk::Image output;
        vk::ImageView output_view;
        vk::Extent2D extent;
        float scale;
        u32 hdr;
        void Record(vk::CommandBuffer cmd, vk::ImageView source, vk::ImageLayout layout) const;
    };
    /// The pass for this frame at `level` (after Prepare).
    Pass For(int level, bool hdr) const;
    vk::Image Output() const {
        return output.image;
    }

    /// Without an upscaler, per draw (GPU thread, after it is recorded): notes the tone map and,
    /// when this draw wrote the scene into display buffer `target`, sharpens it in place.
    void OnDraw(u64 ps_hash, bool display, VideoCore::Image* target);

    /// Debug mode only (RNC_DEBUG=1), once per flip (vk_presenter.cpp): RNC_SHARPNESS_FILE=<file> sets
    /// the level from the number in that file when it appears (then removes it), as a settings page
    /// would: for boot checks that the level is live. Nothing outside debug mode.
    static void PollDebugFile();

private:
    bool InPlace(VideoCore::Image& image);

    const Instance* instance{};
    Scheduler* scheduler{};
    Runtime* runtime{};
    vk::DescriptorSetLayout set_layout;
    vk::PipelineLayout layout;
    vk::Pipeline pipeline;
    vk::Sampler sampler;
    struct Output {
        vk::Image image;
        VmaAllocation allocation{};
        vk::ImageView view;
        vk::Extent2D extent;
    } output;
    bool tone_mapped = false; ///< this frame's tone map drew (a scene is on its way to the display)
    u32 logged[4]{};          ///< pass hashes already logged
};

} // namespace Vulkan
