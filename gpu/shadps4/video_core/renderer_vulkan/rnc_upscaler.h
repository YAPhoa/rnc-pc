// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: temporal upscaler (settings upscaler / upscale_quality). The backends
// are loaded at run time from optional files next to the executable, so this GPL program links
// no AMD or NVIDIA runtime: FSR 3.1 (libamd_fidelityfx_vk.so / amd_fidelityfx_vk.dll, built from
// third_party/fidelityfx, or AMD's signed DLL on Windows), the FSR 4 add-on (fsr4/), AMD FSR 4.1
// (amd_fsr/, AMD FSR SDK 2.4+) and DLSS (the separately built rnc_dlss bridge, dlss_bridge/).
//
// In the frame (from captures): the tone map's LDR colour, the scene's
// reversed-Z depth and R&C's RG8 motion (refined by rnc_upscale_prepare.comp) go to the upscaler
// in place of SMAA and the game's two-pass cubic scale-up; the HUD is drawn over it afterwards.
// The scene's draws are jittered through the vertex shaders (runtime_info.h ClipJitter). With
// upscaler=off nothing here runs and no shader changes. The setting is live: Switch changes the
// backend between frames at the render size this start gave the game.

#pragma once

#include <array>
#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "common/types.h"
#include "video_core/texture_cache/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace VideoCore {
class TextureCache;
struct Image;
}

namespace Vulkan {

class Instance;
class Scheduler;

namespace RncLibrary {
/// The folder of the running executable.
std::filesystem::path ExecutableDirectory();
/// dlopen / LoadLibraryExW (the library's own folder searched for its dependencies); null on failure.
void* Load(const std::filesystem::path& path);
void* Find(void* library, const char* name);
void Free(void* library);
template <typename T>
T Find(void* library, const char* name) {
    return reinterpret_cast<T>(Find(library, name));
}
} // namespace RncLibrary

/// An image an upscaler reads (SHADER_READ_ONLY_OPTIMAL) or writes (GENERAL).
struct UpscaleImage {
    vk::Image image;
    vk::ImageView view;
    vk::Format format;
    vk::Extent2D extent;
    vk::ImageLayout layout = vk::ImageLayout::eShaderReadOnlyOptimal;
};

/// One frame's inputs besides the images, in the FSR/DLSS conventions: jitter in render pixels,
/// motion vectors in render pixels from the current to the previous frame (scaled by
/// motion_scale), camera planes in view units, vertical field of view in radians.
struct UpscaleFrame {
    float jitter_x, jitter_y;
    float motion_scale_x = 1.0f, motion_scale_y = 1.0f;
    float frame_ms;
    float near_plane, far_plane, fov_y;
    bool reset;
    /// rnc: setting sharpness as the FidelityFX amount (RncUpscale::SharpnessAmount, 0..1): 0 leaves the
    /// backend's RCAS off, as before; a backend that Sharpens() runs it with this amount.
    float sharpness = 0.0f;
};

/// What a context is made for.
struct UpscaleContextDesc {
    vk::Extent2D render, output;
    bool hdr;            ///< linear HDR colour (else non-linear LDR)
    bool depth_inverted; ///< 1 = near
    bool operator==(const UpscaleContextDesc&) const = default;
};

class UpscalerBackend {
public:
    virtual ~UpscalerBackend() = default;
    /// The backend and the runtime's version, for the log.
    virtual std::string Name() const = 0;
    /// The caller has drained the GPU when a context exists.
    virtual bool CreateContext(const UpscaleContextDesc& desc) = 0;
    virtual void DestroyContext() = 0;
    /// The frame hook's scheduler (backends that retire per-frame resources by GPU tick).
    virtual void Attach(Scheduler&) {}
    /// True when Evaluate must run on the GPU thread (direct recording, not the recording thread).
    virtual bool Direct() const {
        return false;
    }
    /// rnc: true when the backend sharpens with UpscaleFrame::sharpness itself (FSR's RCAS); else the
    /// runner's RCAS pass (rnc_sharpen_pass.h) runs on its output.
    virtual bool Sharpens() const {
        return false;
    }
    /// rnc: before the backend is listed as available (RncUpscaler::Init): a context of `desc`'s ratio at a
    /// small size and one upscale of the backend's own images, submitted and waited for, so that a
    /// runtime that makes its passes on the first dispatch (AMD FSR 4.1's model) fails here. true: it ran.
    virtual bool Probe(const UpscaleContextDesc&) {
        return true;
    }
    /// rnc: true once the backend cannot upscale again this run (an Evaluate failed for good: AMD FSR
    /// 4.1 whose shaders could not be made); the runner then falls back from it at the next frame
    /// boundary (RncUpscaler::Fallback). A frame's failure alone (Evaluate false) skips that frame.
    virtual bool Broken() const {
        return false;
    }
    /// Records the upscale into `command`. false: it failed (logged).
    virtual bool Evaluate(vk::CommandBuffer command, const UpscaleImage& color,
                          const UpscaleImage& depth, const UpscaleImage& motion,
                          const UpscaleImage& output, const UpscaleFrame& frame) = 0;
};

/// Null when the runtime is missing, cannot load or does not run on this GPU (each logs why).
std::unique_ptr<UpscalerBackend> CreateFsr3Backend(const Instance& instance);
std::unique_ptr<UpscalerBackend> CreateFsr4AddonBackend(const Instance& instance);
std::unique_ptr<UpscalerBackend> CreateAmdFsr4Backend(const Instance& instance);
std::unique_ptr<UpscalerBackend> CreateDlssBackend(const Instance& instance);
/// Before the device is created: whether the setting may pick the FSR 4 add-on and it is
/// installed (fsr4/ next to the executable, with its model files), or picks AMD FSR 4.1 and
/// amd_fsr/ holds it, so the device enables the features FSR 4's passes need (compute shader
/// derivatives) when the GPU has them.
bool RncUpscalerWantsFsr4();
/// rnc: before the device is created: whether the setting may pick AMD FSR 4.1 and amd_fsr/ holds it,
/// so the device enables FP8 cooperative matrices (its FP8 network) when the GPU has them.
bool RncUpscalerWantsAmdFsr4();
/// rnc: whether backend (RncUpscale::Backend) can start here: its files next to the executable and,
/// for DLSS and AMD FSR 4.1, a GPU of the vendor (PCI id) they need. Off and auto always can. For the
/// Display page's choices (gpu/shim/rnc_display_page.cpp).
bool RncUpscalerInstalled(int backend, uint32_t vendor_id);
/// rnc: whether backend (RncUpscale::Backend) runs on this PC: installed, the device features its
/// passes need, its runtime's own support query and (AMD FSR 4.1) a probe upscale, checked once at
/// start (RncUpscaler::Init); false from then on for one that failed while running. Off and auto
/// always. For the Display page's choices (vk_presenter.cpp) and the start's candidates.
bool RncUpscalerAvailable(int backend);
/// rnc: whether DLSS runs on this GPU: an NVIDIA one NGX reports DLSS support for (an RTX GPU
/// with a recent enough driver), with the device extensions NGX needs. Asks NGX once, without
/// starting it, when this start did not already (the setting not auto or dlss). For the Display page.
bool RncDlssSupported(vk::Instance instance, vk::PhysicalDevice physical);
/// Runs `fn` with the free address space up to the PS4 user range's end held (Linux;
/// runtime_memory_hold_low), so NVIDIA's driver, which reserves 4 GiB first-fit from 0x200000000
/// for a device with NGX's extensions, puts it in [0xfc00000000, 1 TiB), away from guest memory.
void RncHoldLowAddressSpace(const std::function<void()>& fn);
/// DLSS (the rnc_dlss bridge next to the executable, loaded when the setting may pick it): the
/// instance extensions NGX needs, added to `extensions` when the instance has them all.
void RncDlssInstanceExtensions(std::vector<const char*>& extensions);
/// The device extensions NGX needs on an NVIDIA GPU, empty when DLSS cannot run on it (some
/// missing from `available`); the names stay valid for the process.
std::vector<const char*> RncDlssDeviceExtensions(vk::Instance instance, vk::PhysicalDevice physical,
                                                 const std::vector<std::string>& available);

class Scheduler;
class Runtime;

class RncUpscaler {
public:
    static RncUpscaler& Get();

    /// Once, first in the Rasterizer's constructor (before any shader is built): reads the
    /// settings, fixes the game's render size for the run, loads the backend, switches the vertex
    /// shader jitter on.
    void Init(const Instance& instance);
    /// Once, by the Rasterizer: what the frame hook records into and reads images from.
    void Attach(Scheduler& scheduler, Runtime& runtime, VideoCore::TextureCache& texture_cache);
    /// A backend runs (any thread: the hooks below are called only while it does).
    bool Running() const {
        return running.load(std::memory_order_relaxed);
    }
    /// The upscaler setting changed since the GPU thread last acted on it (the VIDEO page sets
    /// RncSettings' upscaler live): the next frame boundary switches (OnFrame, Advance).
    bool SwitchWanted() const;
    /// Stage 2: the upscaled image replaces the game's own scale-up this frame (passes found,
    /// RNC_UPSCALER_APPLY not 0). Texture-set memos are off while it does.
    bool Applying() const {
        return apply_frame;
    }
    vk::Extent2D RenderSize() const {
        return render;
    }
    vk::Extent2D OutputSize() const {
        return output;
    }

    struct Draw {
        u64 vs_hash, ps_hash;
        vk::Extent2D color, depth; ///< first colour target and depth target (0 if none)
        vk::Format color_format;
        VideoCore::ImageId color_id, depth_id;
        bool depth_test;
        bool swap_rb;         ///< the first target is written with red and blue swapped
        bool display;         ///< the first target is a display buffer
        float xscale, yscale; ///< viewport 0's signed scales (half size in pixels)
    };
    struct DrawResult {
        std::array<float, 2> clip_offset{}; ///< NDC, for a jittered vertex shader
        bool skip = false;                  ///< leave the draw out (the upscaler replaced it)
    };
    /// GPU thread, per draw after its images are bound (OnBound) and before its render pass
    /// begins: notes the passes and their images, replaces the game's scale-up while applying
    /// (the horizontal pass is left out; the upscale is written to the display buffer in place
    /// of the vertical one) and gives the jitter.
    DrawResult OnDraw(const Draw& draw);
    void OnDispatch(u64 cs_hash, u32 x, u32 y, u32 z);
    /// GPU thread, after a dispatch's resources are bound: true to leave it out (SMAA while the
    /// upscaler applies: it anti-aliases instead).
    bool SkipDispatch(u64 cs_hash);
    /// GPU thread, without a backend running: true to leave out a dispatch of the game's own
    /// anti-aliasing that setting anti_aliasing=off turns off (RncUpscale::SkipGameAa: 1.00's SMAA
    /// at the output size). Live: the setting is read per dispatch.
    bool SkipGameAa(u64 cs_hash);
    /// GPU or bind-helper thread, per image a draw or dispatch binds (before its OnDraw).
    /// `view_format` and `view_size`: the binding's own (the cached image may be another format or larger).
    void OnBound(VideoCore::ImageId id, bool storage, u64 stage_hash, vk::Format view_format = vk::Format::eUndefined,
                 vk::Extent2D view_size = {});
    /// GPU thread: a display pass starts (a draw into a display buffer: scale-up, then HUD).
    void OnFrame();
    /// GPU thread: constant buffer `slot` of a recognised pass's shader (guest memory, `size`
    /// bytes): the camera velocity pass's constants give the reprojection and the camera.
    void OnConstants(u64 stage_hash, u32 slot, const void* data, u64 size);
    /// A cut (video, loading): the next upscale starts without history.
    void Reset() {
        reset_next = true;
    }

private:
    struct OwnImage {
        vk::Image image;
        vk::DeviceMemory memory;
        vk::ImageView view;
        vk::Extent2D extent;
        vk::Format format;
        vk::ImageLayout layout = vk::ImageLayout::eUndefined;
    };
    bool MakeImage(OwnImage& image, vk::Extent2D extent, vk::Format format, vk::ImageUsageFlags usage);
    bool MakePrepare();
    /// A sampled view of a texture cache image's current backing, owned by the image (the texture
    /// cache frees it with the image, so a freed image's handle reused later never gets a stale view).
    vk::ImageView View(VideoCore::Image& image);
    /// The inputs for this frame are known and the substitution was decided.
    bool Ready() const;
    /// Prepare + upscale + copy into `target` (the display buffer the vertical pass writes).
    bool RecordUpscale(VideoCore::ImageId target, bool swap_rb);
    void Dump();
    /// The frame's images are done with: dumps, the next frame's decision, a new jitter.
    void Advance();
    std::string Where(VideoCore::ImageId id) const;

    /// GPU thread, at a frame boundary: drains the GPU, ends the running backend's context and
    /// starts the one the setting asks for now (the candidates and fallbacks Init uses); none
    /// leaves the game's own passes (Running false).
    void Switch();
    /// The first of `setting`'s candidates that creates a context for the game's render size;
    /// backends are made once and kept (their runtimes stay loaded), one that failed is skipped. false: none.
    bool Start(int setting);
    /// Once, in Init: which backends run here (available), each logging why not.
    void CheckAvailable();
public:
    /// RncUpscalerAvailable.
    bool Available(int b) const;
private:
    /// GPU thread, at a frame boundary after the running backend's Evaluate failed (AMD FSR 4.1 when
    /// AMD's shaders cannot be made): it is not used again this run, and the setting's next candidate
    /// starts as for a switch.
    void Fallback();
    /// The upscaler's own images and passes, made at the first start.
    bool MakeResources();
    /// Forgets the frame's images and decisions: a backend starts with no history.
    void ClearFrame();

    UpscalerBackend* backend{};
    std::array<std::unique_ptr<UpscalerBackend>, 6> made; ///< by RncUpscale::Backend, kept for the run
    std::array<bool, 6> tried{};
    std::array<bool, 6> failed{};             ///< backends whose Evaluate failed: not started again
    std::array<std::atomic<bool>, 6> available{}; ///< CheckAvailable, then false for a failed one
    std::atomic<bool> evaluate_failed{false}; ///< set by the recording thread (RecordUpscale), read by Advance
    std::atomic<bool> running{false};
    int handled = 0;            ///< the upscaler setting Init or Switch last acted on
    int current = 0;            ///< the backend running (RncUpscale::Backend), Off for none
    bool jitter_built = false;  ///< 1.00: vertex shaders were built with the jitter (an upscaler started)
    bool resources = false, resources_ok = false;
    const Instance* instance{};
    Scheduler* scheduler{};
    Runtime* runtime{};
    VideoCore::TextureCache* texture_cache{};
    vk::Extent2D render{}, output{};
    int phases = 1;
    u64 frame = 0;
    bool jitter_test = false, trace = false, apply_enabled = true, apply_allowed = true;
    bool trace_every = false; ///< RNC_UPSCALER_TRACE=2: per-frame lines as well
    int dump_frames = 0;
    bool dump_armed = false;
    std::array<float, 2> jitter{}; ///< this frame's, render pixels
    u32 seen = 0, logged = 0;      ///< bit per RncUpscale::Pass, this frame / last logged
    std::string seen_detail;

    // The frame's images (texture cache ids), by pass.
    VideoCore::ImageId scene_depth, last_scene_depth; ///< most depth-tested render-size draws
    std::vector<std::pair<VideoCore::ImageId, u32>> depth_votes;
    VideoCore::ImageId velocity;  ///< RG8 render-size motion (camera + object passes; 1.09: RG16F pixels)
    VideoCore::ImageId color;     ///< the tone map's LDR output (SMAA runs on it in place)
    bool color_swap = false;      ///< the tone map wrote it with red and blue swapped
    VideoCore::ImageId scale_mid; ///< the horizontal scale's output (kept across frames)
    bool packed = false;       ///< pack velocity drew this frame (later draws are post passes)
    bool horz_seen = false;    ///< this frame's horizontal scale (samples the colour, wider)
    bool vert_seen = false;    ///< this frame's vertical scale (samples scale_mid, output size)
    bool apply_frame = false;  ///< the previous frame had all inputs: substitute this frame
    bool upscaled = false;     ///< this frame's upscale is recorded
    bool skipping = false;     ///< this frame's horizontal scale was left out
    bool reset_next = true;
    bool display_seen = false; ///< a display pass began; the next scene starts a new frame
    /// rnc: a scene draw (depth-tested into the render-size depth, VelocityGen, PackVelocity) since the
    /// last display pass began; without one the frame before is over at the next display pass
    /// (menus after gameplay: else its state stayed, applying, and the game's copy into the
    /// display buffer was left out with nothing in its place: 1.00's grey pause menus).
    bool scene_since_display = false;
    /// rnc: OnFrame closed the frame before at this display pass: the scene after it in the same
    /// display buffer is this frame's, not a new one.
    bool opened_at_display = false;
    bool native_pending = false; ///< 1.09 at the output size: the tone map wrote the display buffer
    std::array<float, 2> game_jitter{}; ///< 1.09 jitters its own projection: render pixels, y down
    // 1.09 below a 4K display: the temporal AA scales the HDR scene up (IsTaaUpsample); the
    // upscale takes its place, from the render-size scene into its output-size target, in HDR.
    VideoCore::ImageId hdr_color, hdr_target;
    bool upsample_seen = false; ///< this frame's temporal AA scales up
    // 1.09 at the output size (RncUpscale::NativeHdr): the upscale takes the temporal AA's place
    // (4595ddd5), from the HDR scene into its output; its sharpen (17f7e64a) runs as before and
    // writes the result back into the scene, before the bloom and tone map.
    bool native_hdr_allowed = true; ///< not RNC_UPSCALER_NATIVE_HDR=0
    bool native_hdr_used = false;   ///< it applied once: frames without its inputs keep the game's AA
    bool native_upscaled = false;   ///< this frame's upscale took the temporal AA's place
    VideoCore::ImageId taa_scene;   ///< the HDR scene: where 17f7e64a wrote last (kept across frames)
    VideoCore::ImageId taa_out;     ///< this frame's temporal AA output (output size, the scene's format)
    bool taa_scene_bound = false;   ///< this frame's temporal AA samples taa_scene
    bool sharpen_reads_out = false; ///< this frame's sharpen samples taa_out (the trace checks it)
    /// rnc: the temporal AA's other output-size storage images, by its binding's B10G11R11 view: the
    /// texture cache can hold one under another 32-bit format or a larger size (a cutscene's target
    /// reused after a level change), which taa_out's own check misses. The upscale is copied into
    /// each, so the sharpen reads it whichever one it samples.
    std::array<VideoCore::ImageId, 4> taa_extra{};
    u32 taa_extra_count = 0;
    u32 extra_copies = 0;  ///< frames the upscale was copied into taa_extra (logged)
    std::string taa_binds; ///< RNC_UPSCALER_TRACE=2: this frame's temporal AA and sharpen bindings
    void AddTaaExtra(VideoCore::ImageId id);
    void CopyToTaaExtras();
    int native_said = -1;           ///< the native path's last logged state (-1: none since a switch)
    u32 native_lines = 0;           ///< its logged changes, capped
    void SayNative();
    bool NativeHdr() const;
    UpscaleContextDesc context{}; ///< what the backend's context was made for
    /// The backend's context for `hdr` colour (recreated, GPU drained, when it differs).
    bool UseContext(bool hdr);
    /// The scene's draws are done (1.00: pack velocity; 1.09: the temporal AA): picks its depth.
    void EndScene();
    u64 last_upscale_frame = 0;
    // The camera velocity pass's constants: slot 1 floats 0-27, slot 0 floats 108-109.
    std::array<float, 28> camera{};
    std::array<float, 2> linear{};
    u32 camera_slots = 0; ///< bit per slot seen this frame
    float near_plane = 0.1f, far_plane = 1000.0f, fov_y = 0.83f;
    OwnImage depth_copy, motion, out_image;
    vk::DescriptorSetLayout prepare_set_layout;
    vk::PipelineLayout prepare_layout;
    vk::Pipeline prepare_pipeline, swap_pipeline;
    vk::Sampler nearest;
    vk::Buffer dump_buffer;
    vk::DeviceMemory dump_memory;
    u64 dump_size = 0;
};

} // namespace Vulkan
