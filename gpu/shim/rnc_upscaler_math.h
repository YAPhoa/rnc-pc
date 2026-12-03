// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: the upscaler's pure parts, without Vulkan (tests/test_upscaler.cpp): the settings keys
// (upscaler, upscale_quality), the backend the automatic choice picks, the render size of a
// quality mode, the sub-pixel jitter sequence and the R&C passes the renderer looks for
// (video_core/renderer_vulkan/rnc_upscaler.cpp).
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

namespace RncUpscale {

/// Key upscaler (RNC_UPSCALER). Auto: DLSS, then the FSR 4 add-on, then FSR 3.1 (as eFMann's
/// fork; AMD FSR 4.1 only when asked for: its runtime decides per GPU, see Choose).
enum Backend : int { Off = 0, Auto, Fsr3, Fsr4, AmdFsr4, Dlss, BackendCount };
inline constexpr std::string_view BackendKeys[BackendCount] = {"off", "auto", "fsr3", "fsr4", "amdfsr4", "dlss"};
inline constexpr std::string_view BackendNames[BackendCount] = {"off", "automatic", "FSR 3.1", "FSR 4 (add-on)",
                                                                "AMD FSR 4.1", "DLSS"};

inline std::string Lower(std::string_view value) {
    std::string lower;
    for (const char c : value) lower += char(std::tolower(static_cast<unsigned char>(c)));
    return lower;
}

/// A backend key (also "fsr3.1", "fsr", "fsr4.1", "amdfsr", "0"/"1"); -1 when unknown.
inline int ParseBackend(std::string_view value) {
    const std::string v = Lower(value);
    for (int b = 0; b < BackendCount; ++b) {
        if (v == BackendKeys[b]) return b;
    }
    if (v.empty() || v == "0" || v == "none" || v == "false") return Off;
    if (v == "1" || v == "on" || v == "true") return Auto;
    if (v == "fsr" || v == "fsr3.1" || v == "fsr31") return Fsr3;
    if (v == "fsr4.1" || v == "fsr41" || v == "amdfsr" || v == "amd") return AmdFsr4;
    return -1;
}

/// Which backends could start on this machine (their runtime found and the GPU able to run it).
struct Available {
    bool fsr3 = false, fsr4 = false, amd_fsr4 = false, dlss = false;
};
/// The backend that runs for a setting: the one asked for when available, else FSR 3.1 (the
/// baseline, on every GPU), else Off; AMD FSR 4.1 falls back to the FSR 4 add-on first. Auto never
/// picks AMD FSR 4.1.
inline int Choose(int requested, const Available& a) {
    switch (requested) {
    case Auto:
        return a.dlss ? Dlss : a.fsr4 ? Fsr4 : a.fsr3 ? Fsr3 : Off;
    case Fsr4:
        return a.fsr4 ? Fsr4 : a.fsr3 ? Fsr3 : Off;
    case AmdFsr4:
        return a.amd_fsr4 ? AmdFsr4 : a.fsr4 ? Fsr4 : a.fsr3 ? Fsr3 : Off;
    case Dlss:
        return a.dlss ? Dlss : a.fsr3 ? Fsr3 : Off;
    case Fsr3:
        return a.fsr3 ? Fsr3 : Off;
    default:
        return Off;
    }
}

/// The backends tried for a setting, in order (the first that starts runs): Choose's order.
struct CandidateList {
    int items[3];
    int count;
    const int* begin() const { return items; }
    const int* end() const { return items + count; }
};
inline CandidateList Candidates(int requested) {
    switch (requested) {
    case Auto: return {{Dlss, Fsr4, Fsr3}, 3};
    case Fsr4: return {{Fsr4, Fsr3, Off}, 2};
    case AmdFsr4: return {{AmdFsr4, Fsr4, Fsr3}, 3};
    case Dlss: return {{Dlss, Fsr3, Off}, 2};
    case Fsr3: return {{Fsr3, Off, Off}, 1};
    default: return {{Off, Off, Off}, 0};
    }
}

/// Key upscale_quality (RNC_UPSCALE_QUALITY): output size over render size per axis. The modes
/// are AMD's and NVIDIA's ratios; a number is a render scale (0.5, 67%), held to 0.33-1.
inline constexpr float QualityRatio = 1.5f, BalancedRatio = 1.7f, PerformanceRatio = 2.0f,
                       UltraPerformanceRatio = 3.0f, NativeRatio = 1.0f;
inline constexpr float MinScale = 0.33f;
/// The ratio of a quality setting, 0 when the value is not one.
inline float ParseQuality(std::string_view value) {
    std::string v = Lower(value);
    // "native AA", "ultra_performance", "ultra-performance": separators out (a leading '-' of a
    // number stays, so "-1" is rejected).
    const bool word = std::any_of(v.begin(), v.end(), [](char c) { return c >= 'a' && c <= 'z'; });
    v.erase(std::remove_if(v.begin(), v.end(), [&](char c) { return c == ' ' || c == '_' || (word && c == '-'); }),
            v.end());
    if (v.empty() || v == "quality") return QualityRatio;
    if (v == "balanced") return BalancedRatio;
    if (v == "performance") return PerformanceRatio;
    if (v == "ultraperformance") return UltraPerformanceRatio;
    if (v == "native" || v == "nativeaa" || v == "aa" || v == "dlaa") return NativeRatio;
    const bool percent = v.back() == '%';
    if (percent) v.pop_back();
    char* end = nullptr;
    float scale = std::strtof(v.c_str(), &end);
    if (end == v.c_str() || *end) return 0.0f;
    if (percent || scale > 1.0f) scale /= 100.0f; // "67%" or "67"
    if (!(scale > 0.0f)) return 0.0f;
    return 1.0f / std::clamp(scale, MinScale, 1.0f);
}

/// Render size for an output size and ratio: rounded down to a multiple of 4, at least 4x4. The
/// game rounds its render buffers up to 4 (RenderBuffers::Init 0x177cac0): this way they are
/// exactly the render size.
struct Size {
    uint32_t width, height;
    bool operator==(const Size&) const = default;
};
inline Size RenderSize(Size output, float ratio) {
    if (!(ratio >= 1.0f)) ratio = 1.0f;
    const auto scale = [&](uint32_t v) {
        const auto r = uint32_t(std::floor(double(v) / double(ratio) + 1e-4)) & ~3u;
        return std::max<uint32_t>(r, 4);
    };
    return {scale(output.width), scale(output.height)};
}

/// rnc: the size a start gives the game's RenderBuffers (src/runtime_render_size.c): the output size
/// without an upscaler, else RenderSize. Only a start sets it: the game sizes its render targets once,
/// so upscale_quality waits for the next start.
inline Size StartRenderSize(Size output, int upscaler, float ratio) {
    return upscaler == Off ? output : RenderSize(output, ratio);
}

/// rnc: whether the running game can switch the upscaler to `to` without a restart. Off always can
/// (the game's own passes come back). Turning one on needs the scene's jitter: 1.09 (build 1)
/// jitters its own projection, 1.00 only through the vertex shaders this start built with the
/// jitter (`jitter_built`: an upscaler started with the game).
inline bool CanSwitchTo(int to, int game_build, bool jitter_built) {
    return to == Off || game_build == 1 || jitter_built;
}

/// Jitter phases for a ratio: AMD's ffxFsr3GetJitterPhaseCount, 8 x ratio^2 (8 at native).
inline int JitterPhases(uint32_t render_width, uint32_t output_width) {
    const double ratio = render_width ? double(output_width) / double(render_width) : 1.0;
    return std::max(1, int(std::ceil(8.0 * ratio * ratio)));
}
/// The DLSS quality mode for a render and output width (the bridge's RncDlssFeature.quality):
/// 0 DLAA at the output size, else the mode whose ratio is nearest from below (1 Quality 1.5x,
/// 2 Balanced 1.7x, 3 Performance 2x, 4 Ultra Performance 3x), as the fork's QualityForScale.
inline int DlssQuality(uint32_t render_width, uint32_t output_width) {
    const double ratio = render_width ? double(output_width) / double(render_width) : 1.0;
    return ratio >= 2.9 ? 4 : ratio >= 1.95 ? 3 : ratio >= 1.65 ? 2 : ratio > 1.01 ? 1 : 0;
}
/// Halton sequence (base 2 for x, 3 for y), index from 1; in [0, 1).
inline float Halton(int index, int base) {
    float f = 1.0f, r = 0.0f;
    for (int i = index; i > 0; i /= base) {
        f /= float(base);
        r += f * float(i % base);
    }
    return r;
}
/// Sub-pixel jitter of a frame, in render pixels within [-0.5, 0.5): AMD's ffxFsr3GetJitterOffset.
struct Jitter {
    float x, y;
};
inline Jitter JitterOffset(uint64_t frame, int phases) {
    const int index = int(frame % uint64_t(std::max(phases, 1))) + 1;
    return {Halton(index, 2) - 0.5f, Halton(index, 3) - 0.5f};
}
/// The jitter as a clip-space offset (added to clip x/y times w) for a draw whose viewport maps
/// NDC to window pixels with the signed scales `scale_x`/`scale_y` (PA_CL_VPORT_XSCALE/YSCALE):
/// the image then moves by (x, y) window pixels, y down, whichever way the viewport is flipped.
/// That is the shift FSR's and DLSS's jitterOffset describe (their projection translation
/// (2x/w, -2y/h) in y-up clip space).
inline Jitter ClipOffset(Jitter pixels, float scale_x, float scale_y) {
    if (scale_x == 0.0f || scale_y == 0.0f) return {0.0f, 0.0f};
    return {pixels.x / scale_x, pixels.y / scale_y};
}

/// R&C passes the upscaler looks for, by pixel/compute shader hash (the OrbShdr footer hash the
/// recompiler keys on). UNVERIFIED in a live frame: from the eboot's shader names and the
/// pipeline cache's formats (reversing.md "Upscaler"); the frame capture step confirms them.
enum class Pass : uint8_t {
    None,
    ObjectVelocity,   ///< PS_MotionBlurObjectVelocity(AlphaTest): RG8 UNORM + Z32F depth
    PackVelocity,     ///< PS_MotionBlurPackVelocity: RG16F full screen, the motion vectors
    DownsampleVelocity, ///< PS_MotionBlurDownsampleVelocity (RG8)
    MotionBlurGather, ///< PS_MotionBlurGather7
    MotionBlurApply,  ///< writes the R11G11B10F HDR scene
    ToneMap,          ///< PS_ToneMap* variants: HDR scene -> 2_10_10_10 UNORM
    SmaaEdges,        ///< CS_SmaaFindEdges
    SmaaWeights,      ///< CS_SmaaComputeWeights
    SmaaPrepare,      ///< SMAA prepare (compute)
    SmaaApply,        ///< SMAA apply (compute)
    SmaaResolveReproj, ///< PS_SmaaResolveReproj: not seen in normal play (not in the cache)
    SmaaApplyBlend,   ///< PS_SmaaApplyBlend: not seen in normal play
    CameraVelocity,   ///< full screen: linear depth R32F + camera motion RG8 (the reprojection)
    ScaleHorizontal,  ///< PS_CubicFilterHorz with SMAA blending: 2_10_10_10 render -> display width x render
    ScaleVertical,    ///< PS_CubicFilterVert: -> the display buffer (1920x1080 as shipped)
    VelocityGen,      ///< 1.09 PS_VelocityGen: camera motion, full screen (CameraVelocity's successor)
    VelocityComposite, ///< 1.09 PS_VelocityGenDepthComposite: object motion + depth
    TemporalAa,       ///< 1.09 CS_TemporalAaApply / CS_TemporalAaApplyUpsample (SMAA's resolve successor)
    TaaResolve,       ///< 1.09 CS_TemporalAaSharpen 17f7e64a: the temporal AA's output, sharpened, back into the HDR scene
    Count
};
struct PassHash {
    uint32_t hash;
    Pass pass;
};
/// 1.00's passes (and the builds before 1.09).
inline constexpr PassHash PassHashes[] = {
    {0x41f11493, Pass::ObjectVelocity},   {0x63c16ed0, Pass::ObjectVelocity},
    {0x29761aff, Pass::PackVelocity},     {0x3be43b6f, Pass::DownsampleVelocity},
    {0xa4379f4c, Pass::MotionBlurGather}, {0x90947c3c, Pass::MotionBlurApply},
    // PS_ToneMap{Bloom}{ColorCorrection}{FilmGrain}{Vignette}: all 16, as the game picks one per
    // frame from the effects in use (bloom, film grain or vignette off: another variant). In that
    // order: -, B, C, BC, F, BF, CF, BCF, V, BV, CV, BCV, FV, BFV, CFV, BCFV (each blob's footer hash,
    // its name after its code in the eboot).
    {0x1bc1df66, Pass::ToneMap}, {0x00db5367, Pass::ToneMap}, {0xffaf4efb, Pass::ToneMap}, {0xa116e075, Pass::ToneMap},
    {0x4c984394, Pass::ToneMap}, {0x8cbcfe5d, Pass::ToneMap}, {0x0c010347, Pass::ToneMap}, {0x4395b66b, Pass::ToneMap},
    {0x6b4764c8, Pass::ToneMap}, {0x92ee0eb2, Pass::ToneMap}, {0xe01319e6, Pass::ToneMap}, {0x0e348de9, Pass::ToneMap},
    {0x03bbaad1, Pass::ToneMap}, {0x86af1a73, Pass::ToneMap}, {0xb9f75470, Pass::ToneMap}, {0xe249b346, Pass::ToneMap},
    {0x3a698f17, Pass::SmaaEdges},        {0x96956125, Pass::SmaaWeights},
    {0x5473bb5f, Pass::SmaaPrepare},      {0x81f6d75c, Pass::SmaaApply},
    {0x7196ebee, Pass::SmaaResolveReproj}, {0xaebeab00, Pass::SmaaApplyBlend},
    {0x3effce92, Pass::CameraVelocity},   {0xd05a7f7d, Pass::ScaleHorizontal},
    {0x22a450de, Pass::ScaleVertical},
};
/// 1.09's (and later builds'): every shader was rebuilt, so each hash differs. The same shader by
/// its entry name and resources; motion blur went to compute and the
/// velocity and SMAA's reprojection were replaced by VelocityGen and a temporal AA. UNVERIFIED in a
/// live frame.
inline constexpr PassHash PassHashes109[] = {
    // The 16 PS_ToneMap variants, in 1.00's order (not PS_ToneMapCaptureRadiance b01a7971).
    {0x44fc97b4, Pass::ToneMap}, {0x9ec33533, Pass::ToneMap}, {0x485298c6, Pass::ToneMap}, {0x74ad731b, Pass::ToneMap},
    {0xd93693e1, Pass::ToneMap}, {0xacd36a2e, Pass::ToneMap}, {0xc0a80c5e, Pass::ToneMap}, {0xf71f0962, Pass::ToneMap},
    {0xed8b7694, Pass::ToneMap}, {0xbb008980, Pass::ToneMap}, {0x845f0b84, Pass::ToneMap}, {0x7b8b69c8, Pass::ToneMap},
    {0x157d473a, Pass::ToneMap}, {0x8f19b95e, Pass::ToneMap}, {0x57ac1dfc, Pass::ToneMap}, {0x9c537d07, Pass::ToneMap},
    {0xbd954975, Pass::SmaaEdges},        {0x1ad3135f, Pass::SmaaWeights},
    {0x296d4182, Pass::SmaaPrepare},      {0xfbb36de1, Pass::SmaaApply},
    {0x408e4a6d, Pass::SmaaApplyBlend},   {0xcb00bcc5, Pass::ScaleHorizontal},
    {0x98ff53bd, Pass::ScaleVertical},    {0x2a0823d9, Pass::VelocityGen},
    {0x10d1c6ab, Pass::VelocityComposite}, {0x4595ddd5, Pass::TemporalAa},
    {0x282474e9, Pass::TemporalAa},       {0x17f7e64a, Pass::TaaResolve},
};
/// Whose passes Classify looks for: 0 1.00 (RNC_BUILD_100), 1 1.09 (RNC_BUILD_109); set once by
/// rnc_gpu_init (RncGpuConfig::build).
inline int build = 0;
/// The full-screen quad's vertex shader (post passes, VS_2dPosTex0): never jittered.
inline constexpr uint32_t FullscreenVs100 = 0x279a09f0, FullscreenVs109 = 0x12314b67;
/// VS_ModelMotionBlurVelocity (1.09: VS_ModelVelocityGen): the object velocity pass's vertex shader.
inline constexpr uint32_t ObjectVelocityVs100 = 0x08feac9c, ObjectVelocityVs109 = 0x617e00e6;
inline uint32_t FullscreenVs() { return build == 1 ? FullscreenVs109 : FullscreenVs100; }
/// 1.00's VS_2dPosTex0Misc: also a screen-space quad, but depth-tested into the scene depth (the
/// pause and Options menus' backdrop scene draws one), so it looks like scene geometry. Jittered,
/// it turned the whole menu scene flat grey (its exposure, presumably). Never jittered.
inline constexpr uint32_t ScreenVsMisc100 = 0x18c6460f;
/// A screen-space vertex shader: its draws are post or composite passes, never jittered.
inline bool ScreenSpaceVs(uint64_t vs_hash) {
    const uint32_t h = uint32_t(vs_hash);
    return h == FullscreenVs() || (build != 1 && h == ScreenVsMisc100);
}
inline uint32_t ObjectVelocityVs() { return build == 1 ? ObjectVelocityVs109 : ObjectVelocityVs100; }
inline Pass Classify(uint64_t hash) {
    if (build == 1) {
        for (const auto& p : PassHashes109) {
            if (p.hash == uint32_t(hash)) return p.pass;
        }
        return Pass::None;
    }
    for (const auto& p : PassHashes) {
        if (p.hash == uint32_t(hash)) return p.pass;
    }
    return Pass::None;
}
/// The pass whose constants hold the camera: 1.00's camera velocity, 1.09's VelocityGen.
inline bool IsCameraPass(uint64_t hash) {
    const Pass p = Classify(hash);
    return p == Pass::CameraVelocity || p == Pass::VelocityGen;
}
/// 1.09's temporal AA that also scales up (CS_TemporalAaApplyUpsample: render-size HDR scene in,
/// output-size HDR scene out; the game picks it when it renders below a 4K display buffer).
inline bool IsTaaUpsample(uint64_t hash) {
    return build == 1 && uint32_t(hash) == 0x282474e9;
}
/// Native AA on 1.09 (render = output): the upscale runs where the game's temporal AA does
/// (CS_TemporalAaApply 4595ddd5), on the HDR scene, into the temporal AA's output, which its sharpen
/// (17f7e64a) then writes back into the scene. The bright pass, bloom, lens flare, tone map and film
/// grain come after it, as after the game's own temporal AA: they see an anti-aliased, steady scene
/// (fed the tone map's output instead, the bloom's 4:1 bright pass saw the jittered scene and small
/// lights flashed every few frames). `allowed`: not RNC_UPSCALER_NATIVE_HDR=0 (the tone map's LDR
/// output, as before). Below the output size 1.09 has its own HDR path (IsTaaUpsample).
inline bool NativeHdr(int game_build, Size render, Size output, bool allowed) {
    return allowed && game_build == 1 && render.width >= output.width && render.height >= output.height;
}
/// Whether a temporal AA dispatch is the output-size one the native HDR path replaces.
inline bool IsTaaApply(uint64_t hash) {
    return Classify(hash) == Pass::TemporalAa && !IsTaaUpsample(hash);
}
inline const char* Name(Pass pass) {
    static constexpr const char* names[] = {"none", "object velocity", "pack velocity", "downsample velocity",
                                            "motion blur gather", "motion blur apply", "tone map", "SMAA edges",
                                            "SMAA weights", "SMAA prepare", "SMAA apply", "SMAA resolve reproj",
                                            "SMAA apply blend", "camera velocity", "horizontal scale",
                                            "vertical scale", "velocity gen", "velocity composite",
                                            "temporal AA", "temporal AA resolve"};
    static_assert(sizeof(names) / sizeof(names[0]) == size_t(Pass::Count));
    return names[size_t(pass)];
}

/// R&C's RG8 motion texel (0-255 per axis) in pixels, current minus previous position (camera
/// pass PS 3effce92: unorm = d * 2/255 + 127/255).
inline float DecodeMotion(float stored) {
    return (stored - 127.0f) * 0.5f;
}
/// The camera from the camera velocity pass's constants: linear depth = lin_b / (lin_a - z) on
/// reversed Z (z 1 = near, 0 = far); `proj_y` maps view y/z to UV (ViewToScreen.y).
struct Camera {
    float near_plane, far_plane, fov_y;
};
inline Camera CameraFrom(float lin_a, float lin_b, float proj_y) {
    const float y = proj_y < 0 ? -proj_y : proj_y;
    return {lin_b / (lin_a - 1.0f), lin_b / lin_a, y > 0 ? 2.0f * std::atan(0.5f / y) : 1.0f};
}

/// The game's picture path as the upscaler replaces it. Scaled up (render < output): the
/// horizontal cubic pass (SMAA blend) samples the tone-mapped colour into a display width x render target,
/// then the vertical pass writes the display buffer. Native AA (render = output): the SMAA blend
/// writes an output-size target, then a copy writes the display buffer. So: First = the game's
/// scale or SMAA blend pass (`aa_pass`, IsPicturePass) sampling the colour into a target at least
/// the render size that is not a display buffer (left out while applying); Final = a draw into an
/// output-size display buffer sampling the colour or First's target (replaced by the upscale).
/// Other draws sample the colour too: the ship boost copies the tone map's output into the
/// refraction copy (PS 4f41681a, render size) for its radial blur, and that copy must run.
enum class ScaleRole : uint8_t { None, First, Final };
inline ScaleRole ClassifyScale(bool samples_color, bool samples_mid, bool display, Size target, Size render,
                               Size output, bool aa_pass) {
    if (display && target.width == output.width && target.height == output.height && (samples_color || samples_mid))
        return ScaleRole::Final;
    if (!display && aa_pass && samples_color && target.width >= render.width && target.height >= render.height)
        return ScaleRole::First;
    return ScaleRole::None;
}
/// The game's own draws on the picture path between the tone map and the display copy: the
/// horizontal scale (SMAA blend + cubic) and the SMAA blend.
inline bool IsPicturePass(uint64_t ps_hash) {
    const Pass pass = Classify(ps_hash);
    return pass == Pass::ScaleHorizontal || pass == Pass::SmaaApplyBlend;
}

/// A camera cut between two frames, from the camera velocity pass's reprojection (current view
/// -> previous view: rotation columns m[0..2], m[4..6], m[8..10], translation m[12..14], view
/// units): a turn of more than `max_angle` radians or a move of more than `max_move` in one frame.
/// The upscaler then drops its history (a pan or a run stays well below both).
inline bool IsCameraCut(const float* m, float max_angle = 0.35f, float max_move = 2.0f) {
    const float trace = m[0] + m[5] + m[10];
    const float cos_angle = (trace - 1.0f) * 0.5f;
    const float move2 = m[12] * m[12] + m[13] * m[13] + m[14] * m[14];
    return !(cos_angle >= std::cos(max_angle)) || !(move2 <= max_move * max_move);
}

/// rnc: key sharpness (RNC_SHARPNESS): output sharpening 0 (off, the default: the picture as
/// before) to 10 (strongest), live. Every level runs AMD's RCAS: the FSR backends' own pass, or the
/// runner's standalone one (rnc_rcas.comp) with DLSS/DLAA and without an upscaler.
inline constexpr int SharpnessMin = 0, SharpnessMax = 10, SharpnessDefault = 0;
/// A level ("0".."10", "off" = 0; a number outside is held to the range); -1 when not a number.
inline int ParseSharpness(std::string_view value) {
    const std::string v = Lower(value);
    if (v.empty() || v == "off") return SharpnessDefault;
    char* end = nullptr;
    const long n = std::strtol(v.c_str(), &end, 10);
    if (end == v.c_str() || *end) return -1;
    return int(std::clamp<long>(n, SharpnessMin, SharpnessMax));
}
/// The FidelityFX dispatch's `sharpness` (0..1, 1 the strongest) for a level: level / 10. FSR 3.1,
/// the FSR 4 add-on and AMD FSR 4.1 turn it into RCAS stops as RcasStops does.
inline float SharpnessAmount(int level) {
    return float(std::clamp(level, SharpnessMin, SharpnessMax)) / float(SharpnessMax);
}
/// RCAS's attenuation in stops for a level, as FSR maps its amount (ffx_fsr3upscaler.cpp:
/// 2 - 2 * amount): 1.8 at level 1, 1 at 5, 0 (RCAS's strongest) at 10.
inline float RcasStops(int level) {
    return 2.0f - 2.0f * SharpnessAmount(level);
}
/// RCAS's constant (FsrRcasCon: 2^-stops), what the standalone pass multiplies its lobe by.
inline float RcasScale(int level) {
    return std::exp2(-RcasStops(level));
}
/// Which pass sharpens: the upscaler's own RCAS (FSR 3.1, FSR 4 add-on, AMD FSR 4.1: enableSharpening
/// with SharpnessAmount) or the runner's standalone RCAS (DLSS and DLAA, which have no sharpening in
/// SDK 310, and no upscaler running).
enum class SharpenPath : uint8_t { Backend, Standalone };
inline SharpenPath SharpenPathFor(int running_backend) {
    return running_backend == Fsr3 || running_backend == Fsr4 || running_backend == AmdFsr4 ? SharpenPath::Backend
                                                                                             : SharpenPath::Standalone;
}
inline const char* SharpenNote(SharpenPath path) {
    return path == SharpenPath::Backend ? "the upscaler's own RCAS" : "the runner's RCAS pass (before the HUD)";
}
/// rnc: key anti_aliasing (RNC_ANTI_ALIASING): the game's own
/// (1.00: SMAA 1x, spatial, its T2x reprojection shaders never used; 1.09: its temporal AA, SMAA
/// never built in play) or off. Only without an upscaler: one running replaces the game's passes.
enum AntiAliasing : int { AaGame = 0, AaOff, AaCount };
inline constexpr std::string_view AaKeys[AaCount] = {"game", "off"};
/// An anti_aliasing value ("game", "smaa", "taa", "on", "1"; "off", "0", "none"); -1 when unknown.
inline int ParseAntiAliasing(std::string_view value) {
    const std::string v = Lower(value);
    if (v.empty() || v == "game" || v == "smaa" || v == "taa" || v == "on" || v == "1") return AaGame;
    if (v == "off" || v == "0" || v == "none") return AaOff;
    return -1;
}
/// Whether the game build's anti-aliasing can be turned off: 1.00's SMAA (one image in, one out).
/// 1.09's temporal AA comes with the jitter the game puts into its projection every frame, which
/// would stay without it (a shaking picture), so it stays on.
inline bool AaCanTurnOff(int game_build) {
    return game_build == 0;
}
/// Whether anti_aliasing=off leaves out compute dispatch `cs_hash` (no upscaler running): 1.00's
/// four SMAA passes, which work in place on the tone map's output, while the game renders at the
/// output size (`at_output`). Below it SMAA's blending is part of the scale-up draw, which needs the
/// passes' weights, so it stays until the next start brings the output size back.
inline bool SkipGameAa(uint64_t cs_hash, int game_build, bool at_output) {
    if (!AaCanTurnOff(game_build) || !at_output) return false;
    const Pass pass = Classify(cs_hash);
    return pass == Pass::SmaaEdges || pass == Pass::SmaaWeights || pass == Pass::SmaaPrepare || pass == Pass::SmaaApply;
}

/// Without an upscaler: the pass that writes the scene into the display buffer, after which the
/// standalone RCAS runs in place (the HUD is drawn over it later). 1.00: PS_CopyBuffer at the output
/// size, PS_CubicFilterVert scaled up; 1.09: the tone map itself at the output size, the display pass
/// d779f7cb (or its vertical scale) scaled up. Only after this frame's tone map drew
/// (rnc_sharpen.cpp), so videos and menus without a scene are left as they are.
inline bool IsScenePresent(uint64_t ps_hash) {
    const uint32_t h = uint32_t(ps_hash);
    if (build == 1) return h == 0xd779f7cb || h == 0x98ff53bd || Classify(ps_hash) == Pass::ToneMap;
    return h == 0x74909567 || h == 0x22a450de;
}

} // namespace RncUpscale
