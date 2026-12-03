// SPDX-License-Identifier: GPL-2.0-or-later
// The upscaler's pure parts (gpu/shim/rnc_upscaler_math.h): setting names, the backend a setting
// runs with the runtimes found (automatic: DLSS, the FSR 4 add-on, FSR 3.1; unavailable ones fall
// back to FSR 3.1), render sizes of the quality modes and render scales, AMD's jitter sequence and
// its clip-space offset, and the R&C pass table.
#undef NDEBUG // the checks are asserts; release builds define NDEBUG
#include "rnc_upscaler_math.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <set>
#include <utility>

using namespace RncUpscale;

static bool Near(float a, float b) {
    return std::fabs(a - b) < 1e-5f;
}

int main() {
    // Names.
    assert(ParseBackend("off") == Off && ParseBackend("") == Off && ParseBackend("Auto") == Auto);
    assert(ParseBackend("fsr3") == Fsr3 && ParseBackend("FSR3.1") == Fsr3 && ParseBackend("fsr4") == Fsr4);
    assert(ParseBackend("amdfsr4") == AmdFsr4 && ParseBackend("fsr4.1") == AmdFsr4 && ParseBackend("dlss") == Dlss);
    assert(ParseBackend("xess") == -1 && ParseBackend("1") == Auto);

    // Choice and fallback; Candidates tries the same order Choose describes.
    const Available none{}, fsr3{true}, all{true, true, true, true};
    assert(Choose(Auto, all) == Dlss && Choose(Auto, {true, true, false, false}) == Fsr4 && Choose(Auto, fsr3) == Fsr3);
    assert(Choose(Auto, {true, false, true, false}) == Fsr3); // AMD FSR 4.1 only when asked for
    assert(Choose(AmdFsr4, all) == AmdFsr4 && Choose(AmdFsr4, fsr3) == Fsr3);
    assert(Choose(AmdFsr4, {true, true, false, false}) == Fsr4); // the FSR 4 add-on before FSR 3.1
    assert(Choose(Dlss, fsr3) == Fsr3 && Choose(Fsr4, fsr3) == Fsr3 && Choose(Fsr3, none) == Off);
    assert(Choose(Off, all) == Off && Choose(Dlss, none) == Off);
    for (int requested = 0; requested < BackendCount; ++requested) {
        for (int mask = 0; mask < 16; ++mask) {
            const Available a{bool(mask & 1), bool(mask & 2), bool(mask & 4), bool(mask & 8)};
            int first = Off;
            for (const int c : Candidates(requested)) {
                const bool up = c == Fsr3 ? a.fsr3 : c == Fsr4 ? a.fsr4 : c == AmdFsr4 ? a.amd_fsr4 : c == Dlss && a.dlss;
                if (up) {
                    first = c;
                    break;
                }
            }
            assert(first == Choose(requested, a));
        }
    }

    // Quality modes and render scales.
    assert(ParseQuality("quality") == QualityRatio && ParseQuality("") == QualityRatio);
    assert(ParseQuality("Balanced") == BalancedRatio && ParseQuality("performance") == PerformanceRatio);
    assert(ParseQuality("ultra_performance") == UltraPerformanceRatio && ParseQuality("native AA") == NativeRatio);
    assert(ParseQuality("native") == NativeRatio && ParseQuality("dlaa") == NativeRatio);
    assert(Near(ParseQuality("0.5"), 2.0f) && Near(ParseQuality("50%"), 2.0f) && Near(ParseQuality("50"), 2.0f));
    assert(Near(ParseQuality("1"), 1.0f) && Near(ParseQuality("0.1"), 1.0f / MinScale));
    assert(ParseQuality("sharp") == 0.0f && ParseQuality("0") == 0.0f && ParseQuality("-1") == 0.0f);

    // Render sizes: multiples of 4 (the game's RenderBuffers alignment), never above the output.
    const Size out{1920, 1080};
    assert((RenderSize(out, QualityRatio) == Size{1280, 720}));
    assert((RenderSize(out, BalancedRatio) == Size{1128, 632}));
    assert((RenderSize(out, PerformanceRatio) == Size{960, 540}));
    assert((RenderSize(out, UltraPerformanceRatio) == Size{640, 360}));
    assert((RenderSize(out, NativeRatio) == out) && (RenderSize(out, 0.5f) == out));
    assert((RenderSize({6, 6}, 3.0f) == Size{4, 4}));
    for (float r = 1.0f; r <= 3.0f; r += 0.05f) {
        const Size s = RenderSize(out, r);
        assert(s.width % 4 == 0 && s.height % 4 == 0 && s.width <= 1920 && s.height <= 1080);
    }
    // The size a start gives the game's buffers: the output's without an upscaler, whatever the quality.
    const Size out1440{2560, 1440};
    assert((StartRenderSize(out1440, Off, QualityRatio) == out1440));
    assert((StartRenderSize(out1440, Dlss, NativeRatio) == out1440));
    assert((StartRenderSize(out1440, Dlss, QualityRatio) == Size{1704, 960}));
    assert((StartRenderSize(out, Fsr3, PerformanceRatio) == RenderSize(out, PerformanceRatio)));
    // anti_aliasing: the game's own or off; off leaves out 1.00's four SMAA passes at the output size
    // only, and nothing on 1.09 (its temporal AA comes with the game's jitter).
    assert(ParseAntiAliasing("game") == AaGame && ParseAntiAliasing("SMAA") == AaGame && ParseAntiAliasing("taa") == AaGame);
    assert(ParseAntiAliasing("") == AaGame && ParseAntiAliasing("off") == AaOff && ParseAntiAliasing("0") == AaOff);
    assert(ParseAntiAliasing("fxaa") == -1 && AaKeys[AaOff] == "off");
    assert(AaCanTurnOff(0) && !AaCanTurnOff(1));
    build = 0;
    for (const uint32_t smaa : {0x3a698f17u, 0x96956125u, 0x5473bb5fu, 0x81f6d75cu}) {
        assert(SkipGameAa(smaa, 0, true) && !SkipGameAa(smaa, 0, false) && !SkipGameAa(smaa, 1, true));
    }
    assert(!SkipGameAa(0x4395b66b, 0, true) && !SkipGameAa(0xd25c6621, 0, true)); // tone map, SMAA's 1x1x1 setup
    build = 1;
    assert(!SkipGameAa(0xbd954975, 1, true) && !SkipGameAa(0x4595ddd5, 1, true)); // 1.09: SMAA unused, its TAA kept
    build = 0;
    // Live switches: off always; on with 1.09's own jitter, on 1.00 only with jittered vertex shaders.
    for (int to = 0; to < BackendCount; ++to) {
        assert(CanSwitchTo(to, 1, false) && CanSwitchTo(to, 0, true));
        assert(CanSwitchTo(to, 0, false) == (to == Off));
    }

    // Jitter: AMD's phase count and Halton(2, 3) offsets in [-0.5, 0.5), all distinct in a cycle.
    assert(JitterPhases(1920, 1920) == 8 && JitterPhases(1280, 1920) == 18 && JitterPhases(960, 1920) == 32);
    // DLSS modes from the sizes, whatever the output (1080p or a 4K display).
    assert(DlssQuality(1920, 1920) == 0 && DlssQuality(3840, 3840) == 0);
    assert(DlssQuality(1280, 1920) == 1 && DlssQuality(2560, 3840) == 1);
    assert(DlssQuality(RenderSize({3840, 2160}, BalancedRatio).width, 3840) == 2);
    assert(DlssQuality(960, 1920) == 3 && DlssQuality(1920, 3840) == 3);
    assert(DlssQuality(1280, 3840) == 4 && DlssQuality(0, 1920) == 0);
    assert(Near(Halton(1, 2), 0.5f) && Near(Halton(2, 2), 0.25f) && Near(Halton(1, 3), 1.0f / 3.0f));
    const Jitter j0 = JitterOffset(0, 8);
    assert(Near(j0.x, 0.0f) && Near(j0.y, 1.0f / 3.0f - 0.5f));
    std::set<std::pair<float, float>> cycle;
    for (uint64_t f = 0; f < 18; ++f) {
        const Jitter j = JitterOffset(f, 18);
        assert(j.x >= -0.5f && j.x < 0.5f && j.y >= -0.5f && j.y < 0.5f);
        cycle.insert({j.x, j.y});
    }
    assert(cycle.size() == 18);
    const Jitter again = JitterOffset(18, 18);
    assert(Near(again.x, j0.x) && Near(again.y, j0.y));
    // Clip offset: (x / xscale, y / yscale) moves the image by (x, y) window pixels; a flipped
    // viewport (negative scale) flips the NDC offset with it; no viewport, no jitter.
    const Jitter c = ClipOffset({0.25f, -0.5f}, 640.0f, -360.0f);
    assert(Near(c.x, 0.25f / 640.0f) && Near(c.y, 0.5f / 360.0f));
    assert(Near(c.x * 640.0f, 0.25f) && Near(c.y * -360.0f, -0.5f));
    const Jitter z = ClipOffset({0.25f, 0.25f}, 0.0f, 360.0f);
    assert(z.x == 0.0f && z.y == 0.0f);

    // Pass table, per build: every hash maps to one pass with a name; others are none, and no hash
    // of one build is a pass of the other.
    build = 0;
    for (const auto& p : PassHashes) {
        assert(Classify(p.hash) == p.pass && Classify(0xffffffff00000000ull | p.hash) == p.pass);
        assert(std::string_view(Name(p.pass)) != "none");
    }
    assert(Classify(0x29761aff) == Pass::PackVelocity && Classify(0x3a698f17) == Pass::SmaaEdges);
    // bloom=0 with grain and the grade: PS_ToneMapColorCorrectionFilmGrain (DLAA never engaged
    // in 1.00 gameplay without it), and the other variants.
    for (const uint32_t h : {0x1bc1df66u, 0x00db5367u, 0xffaf4efbu, 0xa116e075u, 0x4c984394u, 0x8cbcfe5du, 0x0c010347u,
                             0x4395b66bu, 0x6b4764c8u, 0x92ee0eb2u, 0xe01319e6u, 0x0e348de9u, 0x03bbaad1u, 0x86af1a73u,
                             0xb9f75470u, 0xe249b346u})
        assert(Classify(h) == Pass::ToneMap);
    assert(Classify(0x12345678) == Pass::None && Classify(ObjectVelocityVs()) == Pass::None);
    assert(Classify(0x3effce92) == Pass::CameraVelocity && Classify(0xd05a7f7d) == Pass::ScaleHorizontal &&
           Classify(0x22a450de) == Pass::ScaleVertical && Classify(FullscreenVs()) == Pass::None);
    assert(FullscreenVs() == 0x279a09f0 && ObjectVelocityVs() == 0x08feac9c);
    // Screen-space quads are never jittered: VS_2dPosTex0, and VS_2dPosTex0Misc, depth-tested in the
    // menus' backdrop scene (jittered, it turned that scene grey); a model's VS is not one.
    assert(ScreenSpaceVs(0x279a09f0) && ScreenSpaceVs(0x18c6460f) && !ScreenSpaceVs(0x08feac9c) && !ScreenSpaceVs(0));
    for (const auto& p : PassHashes109) assert(Classify(p.hash) == Pass::None);
    build = 1;
    for (const auto& p : PassHashes109) {
        assert(Classify(p.hash) == p.pass && std::string_view(Name(p.pass)) != "none");
    }
    for (const auto& p : PassHashes) assert(Classify(p.hash) == Pass::None);
    // Every tone map variant (bloom, film grain, vignette off pick others): 1.09's sixteen.
    for (const uint32_t h : {0x44fc97b4u, 0x9ec33533u, 0x485298c6u, 0x74ad731bu, 0xd93693e1u, 0xacd36a2eu, 0xc0a80c5eu,
                             0xf71f0962u, 0xed8b7694u, 0xbb008980u, 0x845f0b84u, 0x7b8b69c8u, 0x157d473au, 0x8f19b95eu,
                             0x57ac1dfcu, 0x9c537d07u})
        assert(Classify(h) == Pass::ToneMap);
    assert(Classify(0xb01a7971) == Pass::None); // PS_ToneMapCaptureRadiance
    assert(Classify(0x44fc97b4) == Pass::ToneMap && Classify(0xbd954975) == Pass::SmaaEdges &&
           Classify(0xcb00bcc5) == Pass::ScaleHorizontal && Classify(0x282474e9) == Pass::TemporalAa);
    assert(FullscreenVs() == 0x12314b67 && ObjectVelocityVs() == 0x617e00e6 && Classify(FullscreenVs()) == Pass::None);
    assert(Classify(0x17f7e64a) == Pass::TaaResolve && IsCameraPass(0x2a0823d9) && !IsCameraPass(0x3effce92));
    assert(IsTaaUpsample(0x282474e9) && !IsTaaUpsample(0x4595ddd5));
    assert(IsTaaApply(0x4595ddd5) && !IsTaaApply(0x282474e9) && !IsTaaApply(0x17f7e64a));
    // Native AA on the HDR scene: 1.09 at the output size only, unless RNC_UPSCALER_NATIVE_HDR=0.
    assert(NativeHdr(1, {2560, 1440}, {2560, 1440}, true) && NativeHdr(1, {1920, 1080}, {1920, 1080}, true));
    assert(!NativeHdr(1, {2560, 1440}, {2560, 1440}, false) && !NativeHdr(0, {2560, 1440}, {2560, 1440}, true));
    assert(!NativeHdr(1, {1704, 960}, {2560, 1440}, true) && !NativeHdr(1, {2560, 1440}, {3840, 2160}, true));
    build = 0;
    assert(!IsTaaApply(0x4595ddd5));
    assert(IsCameraPass(0x3effce92) && !IsCameraPass(0x2a0823d9) && !IsCameraPass(0x29761aff));
    assert(!IsTaaUpsample(0x282474e9));

    // R&C's RG8 motion: 2 steps per pixel around 127 (camera pass PS 3effce92).
    assert(DecodeMotion(127.0f) == 0.0f && DecodeMotion(255.0f) == 64.0f && DecodeMotion(0.0f) == -63.5f);
    // The camera from the captured constants: reversed Z, near 0.1, far 1000, ViewToScreen.y 1.13977.
    const Camera cam = CameraFrom(-0.00010001f, -0.10001f, 1.13977f);
    // The picture path: scaled up (1280x720 -> 1920x720 -> display) and native AA (SMAA blend
    // 1920x1080 -> copy into the display buffer).
    const Size r720{1280, 720}, r1080{1920, 1080}, r1440{2560, 1440};
    assert(ClassifyScale(true, false, false, {1920, 720}, r720, r1080, true) == ScaleRole::First);
    assert(ClassifyScale(false, true, true, r1080, r720, r1080, false) == ScaleRole::Final);
    assert(ClassifyScale(true, false, false, r1080, r1080, r1080, true) == ScaleRole::First);
    assert(ClassifyScale(false, true, true, r1080, r1080, r1080, false) == ScaleRole::Final);
    assert(ClassifyScale(true, false, true, r1080, r1080, r1080, false) == ScaleRole::Final); // one-pass copy
    assert(ClassifyScale(true, false, false, {640, 360}, r720, r1080, true) == ScaleRole::None); // a half-size post pass
    assert(ClassifyScale(false, false, true, r1080, r720, r1080, false) == ScaleRole::None);       // the HUD
    assert(ClassifyScale(false, true, true, {256, 256}, r720, r1080, false) == ScaleRole::None);
    // The ship boost copies the tone map's output into the render-size refraction copy (PS 4f41681a)
    // for its radial blur: not the picture path, at native size or scaled up (taken for the scale's
    // first pass, it was left out and the blur drew the stale HDR copy: a dark, smeared picture).
    assert(ClassifyScale(true, false, false, r1440, r1440, r1440, IsPicturePass(0x4f41681a)) == ScaleRole::None);
    assert(ClassifyScale(true, false, false, r720, r720, r1080, IsPicturePass(0x4f41681a)) == ScaleRole::None);
    assert(IsPicturePass(0xd05a7f7d) && IsPicturePass(0xaebeab00) && !IsPicturePass(0x74909567));
    assert(!IsPicturePass(0x4f41681a) && !IsPicturePass(0x0b43d1db) && !IsPicturePass(0xcb00bcc5));
    build = 1;
    assert(IsPicturePass(0xcb00bcc5) && IsPicturePass(0x408e4a6d) && !IsPicturePass(0xd05a7f7d));
    build = 0;
    // Camera cuts: the captured pan frame is not one; a half turn or a 10-unit jump is.
    const float pan[16] = {0.999425f, 0.00177474f, -0.0338641f, 0, -0.00177474f, 0.999998f, 3.00538e-05f, 0,
                           0.0338641f, 3.00584e-05f, 0.999426f, 0, -0.157715f, -0.000141144f, 0.00265503f, 1};
    assert(!IsCameraCut(pan));
    float turned[16] = {-1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 0, 0, 0, 0, 1};
    assert(IsCameraCut(turned));
    float moved[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 10, 0, 0, 1};
    assert(IsCameraCut(moved));
    moved[12] = NAN;
    assert(IsCameraCut(moved));
    assert(Near(cam.near_plane, 0.1f) && std::fabs(cam.far_plane - 1000.0f) < 0.01f && std::fabs(cam.fov_y - 0.8268f) < 1e-3f);

    // rnc: sharpness. Levels 0-10 (held to the range, "off" = 0, other words rejected).
    assert(ParseSharpness("0") == 0 && ParseSharpness("10") == 10 && ParseSharpness("5") == 5);
    assert(ParseSharpness("") == SharpnessDefault && ParseSharpness("OFF") == 0 && SharpnessDefault == 0);
    assert(ParseSharpness("12") == 10 && ParseSharpness("-3") == 0 && ParseSharpness("99999999999") == 10);
    assert(ParseSharpness("sharp") == -1 && ParseSharpness("5x") == -1 && ParseSharpness("0.5") == -1);
    // The FidelityFX amount is level / 10; RCAS stops as FSR maps that amount (2 - 2 * amount), so the
    // runner's pass and FSR's own give the same strength: 1 stop (0.5) at 5, RCAS's strongest at 10.
    assert(SharpnessAmount(0) == 0.0f && Near(SharpnessAmount(5), 0.5f) && SharpnessAmount(10) == 1.0f);
    assert(SharpnessAmount(11) == 1.0f && SharpnessAmount(-1) == 0.0f);
    assert(Near(RcasStops(10), 0.0f) && Near(RcasStops(5), 1.0f) && Near(RcasStops(1), 1.8f) && Near(RcasStops(0), 2.0f));
    assert(Near(RcasScale(10), 1.0f) && Near(RcasScale(5), 0.5f) && Near(RcasScale(1), std::exp2(-1.8f)));
    for (int level = 1; level <= SharpnessMax; ++level) assert(RcasScale(level) > RcasScale(level - 1));
    // Which pass sharpens: FSR's own RCAS for the FSR backends; the runner's for DLSS/DLAA and no upscaler.
    assert(SharpenPathFor(Fsr3) == SharpenPath::Backend && SharpenPathFor(Fsr4) == SharpenPath::Backend);
    assert(SharpenPathFor(AmdFsr4) == SharpenPath::Backend);
    assert(SharpenPathFor(Dlss) == SharpenPath::Standalone && SharpenPathFor(Off) == SharpenPath::Standalone);
    // Without an upscaler, the passes that write the scene into the display buffer, per build.
    build = 0;
    assert(IsScenePresent(0x74909567) && IsScenePresent(0x22a450de)); // PS_CopyBuffer, PS_CubicFilterVert
    assert(!IsScenePresent(0x4395b66b) && !IsScenePresent(0xd779f7cb) && !IsScenePresent(0));
    build = 1;
    assert(IsScenePresent(0xd779f7cb) && IsScenePresent(0x44fc97b4)); // display pass, a tone map writing it
    assert(!IsScenePresent(0x74909567) && !IsScenePresent(0x2a0823d9));
    build = 0;
    std::puts("upscaler: ok");
    return 0;
}
