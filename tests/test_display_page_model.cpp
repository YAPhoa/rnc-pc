// SPDX-License-Identifier: GPL-2.0-or-later
// The VIDEO and GRAPHICS pages' rows, and the runner's rows on the game's CONTROL and GAME OPTIONS
// pages (gpu/shim/rnc_display_page.cpp): each shows what settings.ini
// says, a change is written to it at once (that key only) and applies at once on a live row (the
// game's own graphics options through the loader's rnc_graphics_apply), at the next start on the
// others (the upscaler switches live; its render size, upscale_quality, waits for the next start);
// a key an environment variable sets is locked; only the upscalers that can start are
// listed, besides the file's own; a graphics option this game build lacks, or sharpening without
// its pass, is not shown.
#undef NDEBUG // the checks are asserts; release builds define NDEBUG
#include "rnc_display_page.h"
#include "rnc_settings.h"
#include "rnc_sharpen.h"
#include "rnc_upscaler_state.h"
#include "../rnc_gpu.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <filesystem>
#include <string>

// The loader's side (src/runtime_graphics.c): every option runs and applies at once; shadow quality
// at the next start when this build's atlas reset could not be hooked (shadow_live 0).
static int applied, unavailable = -1, shadow_live = 1;
extern "C" void rnc_graphics_apply(void) { ++applied; }
extern "C" int rnc_graphics_available(int option) { return option != unavailable; }
extern "C" int rnc_graphics_live(int option) { return option != RNC_GFX_SHADOW_QUALITY || shadow_live; }
// The loader's camera sensitivity (src/runtime_controls.c): available, live.
static int controls_applied;
extern "C" void rnc_controls_apply(void) { ++controls_applied; }
extern "C" int rnc_controls_available(int) { return 1; }

namespace {

void SetEnv(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    if (value[0]) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

std::string Read(const std::string& path) {
    std::string text;
    if (FILE* file = std::fopen(path.c_str(), "rb")) {
        char buffer[4096];
        for (size_t n; (n = std::fread(buffer, 1, sizeof(buffer), file)) > 0;) text.append(buffer, n);
        std::fclose(file);
    }
    return text;
}

void Write(const std::string& path, const std::string& text) {
    FILE* file = std::fopen(path.c_str(), "wb");
    assert(file);
    std::fwrite(text.data(), 1, text.size(), file);
    std::fclose(file);
}

// The game's texts for its keys (French), none for the others.
std::string French(const char* key) {
    if (!std::strcmp(key, "UI_OPTIONS_ON")) return "OUI";
    if (!std::strcmp(key, "UI_OPTIONS_OFF")) return "NON";
    if (!std::strcmp(key, "UI_OPTIONS_BRIGHTNESS")) return "LUMINOSITE";
    if (!std::strcmp(key, "UI_OPTIONS_SPEAKER_AUTOMATIC")) return "AUTOMATIQUE";
    if (!std::strcmp(key, "UI_EXTRAS_BOLTSTYLE_0")) return "STANDARD";
    if (!std::strcmp(key, "UI_TITLE_SETTINGS_VIDEO")) return "OPTIONS VIDEO";
    if (!std::strcmp(key, "UI_TITLE_SETTINGS_GAME")) return "OPTIONS DE JEU";
    return "";
}
const char* FrenchC(const char* key, void*) {
    static std::string text;
    text = French(key);
    return text.empty() ? nullptr : text.c_str();
}

int Index(const RncDisplayPage::View& v, const std::string& choice) {
    for (size_t i = 0; i < v.choices.size(); ++i) {
        if (v.choices[i] == choice) return int(i);
    }
    return -1;
}

} // namespace

int main() {
    namespace fs = std::filesystem;
    using namespace RncDisplayPage;
    const fs::path dir = "out/display-page-scratch";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string path = (dir / "settings.ini").string();
    for (const char* name : {"RNC_CONFIG_DEFAULT", "RNC_FRAME_RATE", "RNC_VSYNC", "RNC_DISPLAY_MODE", "RNC_UPSCALER",
                             "RNC_UPSCALE_QUALITY", "RNC_PREBUILD_SHADERS", "RNC_FPS_LIMIT", "RNC_LANGUAGE",
                             "RNC_SHARPNESS", "RNC_ANISOTROPY", "RNC_SHADOW_QUALITY", "RNC_AMBIENT_OCCLUSION",
                             "RNC_FIELD_OF_VIEW", "RNC_MOTION_BLUR", "RNC_DEPTH_OF_FIELD", "RNC_BLOOM",
                             "RNC_FILM_GRAIN", "RNC_CONTRAST", "RNC_VOICE_LANGUAGE"}) {
        SetEnv(name, "");
    }
    SetEnv("RNC_CONFIG", path.c_str());
    SetEnv("RNC_OUTPUT_RESOLUTION", "4k");
    SetEnv("RNC_VIGNETTE", "0");
    Write(path, "# mine\nframe_rate=60\nfps_limit=144\nvsync=0\nupscaler=dlss\nupscale_quality=native\n");
    RncSettings::Load();
    auto& s = RncSettings::Get();
    SetBackendCheck([](int backend) { return backend == RncUpscale::Fsr3; }); // no DLSS here
    SetLanguage(1); // English texts, whatever this computer's language
    Reset();

    // What the file says, with the game's own words for its keys.
    View v = Show(FrameRate, French);
    assert(v.kind == 'e' && v.id == FirstId + FrameRate && v.label == "FRAME RATE" && !v.locked);
    assert(v.choices.size() == 5 && v.choices[v.selected] == "60 FPS");
    assert(v.info.find("Applies at the next start.") != std::string::npos);
    v = Show(Vsync, French);
    assert(v.choices.size() == 2 && v.choices[0] == "NON" && v.choices[1] == "OUI" && v.selected == 0);
    assert(v.info.find("next start") == std::string::npos); // live
    assert(Show(Vsync, nullptr).choices[1] == "ON"); // without the game's text: English
    v = Show(FpsLimit, French);
    assert(v.choices.front() == "DISPLAY REFRESH" && v.choices.back() == "NONE" && v.choices[v.selected] == "144 FPS");
    // Only the upscalers that can start: the file's DLSS, which this PC cannot run, is not listed,
    // and the row shows FSR 3.1, what runs instead.
    v = Show(Upscaler, French);
    assert(v.choices.size() == 3 && v.choices[0] == "NON" && v.choices[1] == "AUTOMATIQUE" && v.choices[2] == "FSR 3.1");
    assert(v.selected == 2);
    v = Show(UpscaleQuality, French);
    assert(v.choices[v.selected] == "NATIVE AA"); // not DLAA: DLSS does not run here
    // On a GPU that runs DLSS it is listed, and native is DLAA.
    SetBackendCheck([](int backend) { return backend == RncUpscale::Fsr3 || backend == RncUpscale::Dlss; });
    Reset();
    v = Show(Upscaler, French);
    assert(v.choices.size() == 4 && v.choices[3] == "DLSS" && v.selected == 3);
    v = Show(UpscaleQuality, French);
    assert(v.choices[v.selected] == "DLAA");
    // The label follows the upscaler at once (the page refreshes its rows after each change), same values.
    assert(Choose(Upscaler, 2) == 1 && Show(UpscaleQuality, French).choices[4] == "NATIVE AA");
    assert(Choose(Upscaler, 3) == 1 && Show(UpscaleQuality, French).choices[4] == "DLAA");
    assert(Show(UpscaleQuality, French).choices.size() == 5 && Show(UpscaleQuality, French).selected == 4);
    SetBackendCheck([](int backend) { return backend == RncUpscale::Fsr3; });
    Reset();
    // An environment variable's key: locked to the value in effect, saying which.
    v = Show(OutputResolution, French);
    assert(v.locked && v.choices.size() == 1 && v.choices[0] == "4K" && v.selected == 0);
    assert(v.info.find("RNC_OUTPUT_RESOLUTION") != std::string::npos);
    assert(Choose(OutputResolution, 0) == -1 && Read(path).find("output_resolution") == std::string::npos);
    // The brightness: the game's own option and text.
    v = Show(Brightness, French);
    assert(v.kind == 's' && v.id == BrightnessId && v.label == "LUMINOSITE" && v.info.find("save data") != std::string::npos);
    assert(Choose(Brightness, 0) == -1 && Choose(RowCount, 0) == -1 && Choose(-1, 0) == -1);

    // A live row: saved and applied at once; the rest of the file as it was.
    assert(PendingRestart() == 0);
    v = Show(FpsLimit, French);
    assert(Choose(FpsLimit, Index(v, "60 FPS")) == 1 && s.fps_limit == 60);
    assert(Read(path) == "# mine\nframe_rate=60\nfps_limit=60\nvsync=0\nupscaler=dlss\nupscale_quality=native\n");
    assert(Choose(FpsLimit, Index(v, "60 FPS")) == 0); // already so
    assert(Choose(FpsLimit, 99) == -1);
    assert(Choose(Vsync, 1) == 1 && s.vsync && Show(Vsync, French).selected == 1);
    assert(Choose(WindowMode, Index(Show(WindowMode, French), "WINDOWED")) == 1 && s.display_mode == RncGraphics::Windowed);
    // A restart-only row: saved, the running value kept until the next start.
    v = Show(FrameRate, French);
    assert(Choose(FrameRate, Index(v, "120 FPS")) == 1 && s.frame_rate == 60 && PendingRestart() == 1);
    assert(Show(FrameRate, French).choices[Show(FrameRate, French).selected] == "120 FPS");
    assert(Read(path).find("frame_rate=120\n") != std::string::npos);
    // The leave alert names it (in the page's language, English here); a live row (VSYNC, changed above) is not named.
    assert(AlertText().rfind("FRAME RATE. ", 0) == 0 && AlertText().find("VSYNC") == std::string::npos);
    assert(Choose(FrameRate, Index(v, "60 FPS")) == 1 && PendingRestart() == 0);
    assert(AlertText().find("FRAME RATE") == std::string::npos); // back to the running value
    // Choosing an upscaler this PC runs: live (the renderer switches at the next frame); the file's
    // unavailable one stays listed for this run.
    assert(Choose(Upscaler, 2) == 1 && Read(path).find("upscaler=fsr3\n") != std::string::npos);
    assert(s.upscaler == RncUpscale::Fsr3 && PendingRestart() == 0);
    assert(Show(Upscaler, French).choices.size() == 3);
    // A key the file lacks is appended (the built-in default shown until then).
    assert(Show(Prebuild, French).selected == 1);
    assert(Choose(Prebuild, 0) == 1 && Read(path).find("\nprebuild_shaders=0\n") != std::string::npos);
    // After a restart the file's values are the running ones.
    RncSettings::Load();
    Reset();
    assert(PendingRestart() == 0 && s.upscaler == RncUpscale::Fsr3 && !s.prebuild_shaders);
    assert(Show(Upscaler, French).choices.size() == 3 && Show(Upscaler, French).selected == 2);

    // The upscaler switches live at the render size this start gave the game (native here).
    RncUpscale::State::game_width = 1920;
    RncUpscale::State::game_height = 1080;
    v = Show(Upscaler, French);
    assert(v.info.find("next start") == std::string::npos && v.info.find("Off: the game's own") != std::string::npos);
    assert(Choose(Upscaler, 0) == 1 && s.upscaler == RncUpscale::Off && PendingRestart() == 0); // the same buffers
    // upscale_quality waits for the next start (the game sizes its buffers once), so it alerts.
    v = Show(UpscaleQuality, French);
    assert(v.info.find("Applies at the next start.") != std::string::npos);
    assert(Choose(UpscaleQuality, Index(v, "QUALITY")) == 1 && s.upscale_ratio == RncUpscale::NativeRatio);
    assert(PendingRestart() == 0); // the upscaler is off: the next start renders at the output size too
    assert(Choose(Upscaler, 2) == 1 && s.upscaler == RncUpscale::Fsr3 && PendingRestart() == 1); // 1280x720 then
    // A start that gave the game 1280x720: off switches live, the output size comes back at the restart.
    RncUpscale::State::game_width = 1280;
    RncUpscale::State::game_height = 720;
    assert(PendingRestart() == 0);
    assert(Choose(Upscaler, 0) == 1 && s.upscaler == RncUpscale::Off && PendingRestart() == 1);
    assert(Choose(Upscaler, 2) == 1 && s.upscaler == RncUpscale::Fsr3 && PendingRestart() == 0);
    // 1.00 started without an upscaler (no jittered vertex shaders): turning one on waits for a
    // restart, off still switches at once.
    RncUpscale::State::can_turn_on = false;
    RncUpscale::State::game_width = 1920;
    RncUpscale::State::game_height = 1080;
    assert(Choose(Upscaler, 0) == 1 && s.upscaler == RncUpscale::Off); // off: live
    assert(Choose(UpscaleQuality, Index(v, "NATIVE AA")) == 1 && PendingRestart() == 0);
    v = Show(Upscaler, French);
    assert(v.info.find("Applies at the next start.") != std::string::npos);
    assert(Choose(Upscaler, 2) == 1 && s.upscaler == RncUpscale::Off && PendingRestart() == 1); // saved only
    assert(Read(path).find("upscaler=fsr3\n") != std::string::npos);
    assert(Choose(Upscaler, 0) == 1 && s.upscaler == RncUpscale::Off && PendingRestart() == 0);
    RncUpscale::State::can_turn_on = true;
    assert(Choose(Upscaler, 2) == 1 && s.upscaler == RncUpscale::Fsr3 && PendingRestart() == 0);

    // ANTI-ALIASING: the game's own (1.00 SMAA) or off, live; locked to the upscaler while one does it.
    v = Show(AntiAliasing, French);
    assert(v.locked && v.choices.size() == 1 && v.choices[0] == "FSR 3.1" && v.info.find("FSR 3.1 does") == 0);
    // Once the renderer has acted on the setting, the one running names the row (a fallback too).
    RncUpscale::State::handled = RncUpscale::Fsr3;
    RncSharpen::running_backend = RncUpscale::Dlss;
    assert(Show(AntiAliasing, French).choices[0] == "DLSS");
    // Just chosen (the renderer switches at the next frame): the choice names the row at once.
    RncUpscale::State::handled = RncUpscale::Dlss;
    assert(Show(AntiAliasing, French).choices[0] == "FSR 3.1");
    // The renderer acted and none could start: the game's own anti-aliasing, so the row unlocks.
    RncUpscale::State::handled = RncUpscale::Fsr3;
    RncSharpen::running_backend = RncUpscale::Off;
    assert(!Show(AntiAliasing, French).locked);
    RncSharpen::running_backend = RncUpscale::Fsr3;
    assert(Show(AntiAliasing, French).locked);
    // Off: the row unlocks at once, before the renderer has switched (next frame).
    assert(Choose(Upscaler, 0) == 1 && s.upscaler == RncUpscale::Off && !Show(AntiAliasing, French).locked);
    RncSharpen::running_backend = RncUpscale::Off;
    RncUpscale::State::handled = -1;
    v = Show(AntiAliasing, French);
    assert(!v.locked && v.label == "ANTI-ALIASING" && v.choices.size() == 2 && v.choices[0] == "SMAA");
    assert(v.choices[1] == "NON" && v.selected == 0 && v.info.find("SMAA") != std::string::npos);
    assert(v.info.find("next start") == std::string::npos);
    assert(Choose(AntiAliasing, 1) == 1 && s.anti_aliasing == RncUpscale::AaOff && PendingRestart() == 0);
    assert(Read(path).find("\nanti_aliasing=off\n") != std::string::npos && Show(AntiAliasing, French).selected == 1);
    // A page built before the upscaler went on still saves it: it applies once the upscaler is off.
    assert(Choose(Upscaler, 2) == 1 && Show(AntiAliasing, French).locked);
    assert(Choose(AntiAliasing, 0) == 1 && s.anti_aliasing == RncUpscale::AaGame);
    // 1.09: its temporal AA only (the game jitters its projection for it); the file's off shows TAA.
    assert(Choose(Upscaler, 0) == 1 && Choose(AntiAliasing, 1) == 1);
    RncUpscale::build = 1;
    Reset();
    v = Show(AntiAliasing, French);
    assert(v.choices.size() == 1 && v.choices[0] == "TAA" && v.selected == 0 && v.info.find("(TAA)") != std::string::npos);
    RncUpscale::build = 0;
    Reset();
    assert(Choose(AntiAliasing, 0) == 1 && Choose(Upscaler, 2) == 1 && PendingRestart() == 0);

    // The pages' rows in the menu's order: VIDEO's (sharpness after the upscaler quality, brightness
    // last), then GRAPHICS' by section: texture, light and shadow, camera effects; then the rows on
    // the game's pages: the camera's on CONTROL, the text and voice languages on GAME OPTIONS.
    const std::vector<int> all = Visible();
    const std::vector<int> order = {FrameRate, FpsLimit, Vsync, WindowMode, Upscaler, UpscaleQuality, AntiAliasing, Sharpness,
                                    OutputResolution, Prebuild, Brightness, Anisotropy, ShadowQuality,
                                    AmbientOcclusion, FieldOfView, MotionBlur, DepthOfField, Bloom, FilmGrain,
                                    Vignette, Contrast, CameraSensitivity, CameraVertical, Language, VoiceLanguage};
    assert(all == order && int(all.size()) == RowCount);
    for (const int row : all)
        assert(PageOf(row) == (row == AntiAliasing         ? VideoPage
                               : row == Language || row == VoiceLanguage ? GameplayPage
                               : row >= CameraSensitivity ? ControlsPage
                               : row >= Anisotropy        ? GraphicsPage
                                                          : VideoPage));
    assert(PageTitle(ControlsPage, nullptr) == "CONTROLS"); // the game's own CONTROL page (its title there)
    assert(PageTitle(GameplayPage, nullptr) == "GAME OPTIONS" && PageTitle(GameplayPage, French) == "OPTIONS DE JEU");
    assert(PageTitle(GraphicsPage, French) == "GRAPHICS OPTIONS" && PageTitle(VideoPage, French) == "OPTIONS VIDEO");
    assert(PageTitle(VideoPage, nullptr) == "VIDEO OPTIONS");

    // The C side the game's hook calls: rows as "kind\tid\tlabel\tselected\tchoices\tcategory\ttitle".
    char out[512];
    assert(rnc_display_rows() == RowCount);
    rnc_display_row(0, out, sizeof(out), FrenchC, nullptr);
    assert(!std::strcmp(out, "e\t200\tFRAME RATE\t1\t30 FPS|60 FPS|120 FPS|144 FPS|240 FPS\tvideo\tOPTIONS VIDEO"));
    rnc_display_row(10, out, sizeof(out), FrenchC, nullptr);
    assert(!std::strcmp(out, "s\t8\tLUMINOSITE\t0.5\t\tvideo\tOPTIONS VIDEO"));
    rnc_display_row(12, out, sizeof(out), FrenchC, nullptr);
    assert(!std::strcmp(out, "e\t212\tSHADOW QUALITY\t1\tLOW|MEDIUM|HIGH\tgraphics\tGRAPHICS OPTIONS"));
    assert(rnc_display_row(RowCount, out, sizeof(out), FrenchC, nullptr) == 0);
    assert(rnc_display_row(-1, out, sizeof(out), FrenchC, nullptr) == 0);
    assert(rnc_display_row(0, out, 8, FrenchC, nullptr) == 7 && !std::strcmp(out, "e\t200\tF"));
    rnc_display_title(FirstId + Bloom, out, sizeof(out), FrenchC, nullptr);
    assert(!std::strcmp(out, "GRAPHICS OPTIONS"));
    rnc_display_title(BrightnessId, out, sizeof(out), FrenchC, nullptr);
    assert(!std::strcmp(out, "OPTIONS VIDEO"));
    assert(rnc_display_title(5, out, sizeof(out), FrenchC, nullptr) == 0 && !out[0]); // the game's own
    rnc_display_info(FirstId + Vsync, out, sizeof(out), FrenchC, nullptr);
    assert(std::strstr(out, "VSync") == nullptr && std::strstr(out, "tearing"));
    rnc_display_info(BrightnessId, out, sizeof(out), FrenchC, nullptr);
    assert(std::strstr(out, "save data"));
    rnc_display_info(5, out, sizeof(out), FrenchC, nullptr); // a game option: no text of ours
    assert(!out[0]);
    assert(rnc_display_choose(FirstId + Vsync, 0) == 1 && !s.vsync && rnc_display_pending_restart() == 0);

    // Sharpness on VIDEO: off then 1 to 10, live (the renderer reads it each frame).
    v = Show(Sharpness, French);
    assert(v.label == "SHARPNESS" && v.choices.size() == 11 && v.choices[0] == "NON" && v.choices[10] == "10");
    assert(v.selected == 0 && v.info.find("next start") == std::string::npos && v.info.find("upscaler") != std::string::npos);
    assert(Choose(Sharpness, 5) == 1 && s.sharpness == 5 && Read(path).find("\nsharpness=5\n") != std::string::npos);
    assert(Show(Sharpness, French).selected == 5 && applied == 0); // not one of the game's options
    // GRAPHICS: the game's own options apply at once through the loader.
    v = Show(Bloom, French);
    assert(v.label == "BLOOM" && v.choices.size() == 2 && v.choices[1] == "OUI" && v.selected == 1);
    assert(Choose(Bloom, 0) == 1 && !s.bloom && applied == 1 && Read(path).find("\nbloom=0\n") != std::string::npos);
    assert(Show(Bloom, French).selected == 0 && PendingRestart() == 0);
    v = Show(FieldOfView, French);
    assert(v.choices.size() == 13 && v.choices.front() == "80%" && v.choices.back() == "140%" && v.choices[v.selected] == "100%");
    assert(Choose(FieldOfView, Index(v, "120%")) == 1 && s.field_of_view == 120 && applied == 2);
    v = Show(Contrast, French);
    assert(v.choices.size() == 3 && v.choices[0] == "STANDARD" && v.choices[1] == "HIGH" && v.choices[2] == "LOW");
    assert(Choose(Contrast, 2) == 1 && s.contrast == RncSettings::ContrastLow && applied == 3);
    assert(Show(Contrast, nullptr).choices[0] == "DEFAULT"); // the game's word, English without its text
    // The camera rows on the game's CONTROL page: 25% to 300%, live through the loader.
    v = Show(CameraSensitivity, French);
    assert(v.label == "CAMERA SENSITIVITY" && v.id == FirstId + CameraSensitivity && v.choices.size() == 12);
    assert(v.choices.front() == "25%" && v.choices.back() == "300%" && v.choices[v.selected] == "100%");
    assert(v.info.find("next start") == std::string::npos);
    assert(Choose(CameraSensitivity, Index(v, "150%")) == 1 && s.camera_sensitivity == 150 && controls_applied == 1);
    assert(Read(path).find("\ncamera_sensitivity=150\n") != std::string::npos && applied == 3);
    v = Show(CameraVertical, French);
    assert(v.label == "VERTICAL CAMERA SENSITIVITY" && v.choices[v.selected] == "100%");
    assert(Choose(CameraVertical, Index(v, "50%")) == 1 && s.camera_sensitivity_vertical == 50 && controls_applied == 2);
    rnc_display_row(RowCount - 3, out, sizeof(out), FrenchC, nullptr);
    assert(std::strstr(out, "e\t222\tVERTICAL CAMERA SENSITIVITY\t1\t25%|50%|") == out);
    assert(std::strstr(out, "|300%\tcontrols\tCONTROLS"));
    assert(Choose(CameraSensitivity, Index(Show(CameraSensitivity, French), "100%")) == 1 && s.camera_sensitivity == 100);
    assert(Choose(CameraVertical, Index(Show(CameraVertical, French), "100%")) == 1 && controls_applied == 4);
    // Shadow quality: live through the loader (the atlas takes the size at the next frame).
    v = Show(ShadowQuality, French);
    assert(v.selected == 1 && v.info.find("next start") == std::string::npos);
    assert(Choose(ShadowQuality, 2) == 1 && s.shadow_quality == RncSettings::ShadowHigh && applied == 4);
    assert(Read(path).find("\nshadow_quality=high\n") != std::string::npos && PendingRestart() == 0);
    assert(Choose(ShadowQuality, 0) == 1 && s.shadow_quality == RncSettings::ShadowLow && applied == 5);
    assert(Choose(ShadowQuality, 1) == 1 && s.shadow_quality == RncSettings::ShadowPs4 && applied == 6);
    // ... at the next start when the loader could not hook this build's atlas, as texture filtering.
    shadow_live = 0;
    v = Show(ShadowQuality, French);
    assert(v.selected == 1 && v.info.find("Applies at the next start.") != std::string::npos);
    assert(Choose(ShadowQuality, 2) == 1 && s.shadow_quality == RncSettings::ShadowPs4 && applied == 6);
    assert(Read(path).find("\nshadow_quality=high\n") != std::string::npos && PendingRestart() == 1);
    v = Show(Anisotropy, French);
    assert(v.choices.size() == 5 && v.choices[0] == "STANDARD" && v.choices[4] == "16X ANISOTROPIC" && v.selected == 0);
    assert(v.info.find("next start") != std::string::npos);
    assert(Choose(Anisotropy, 4) == 1 && s.anisotropy == 0 && PendingRestart() == 2);
    assert(Read(path).find("\nanisotropy=16\n") != std::string::npos);
    assert(Choose(ShadowQuality, 1) == 1 && Choose(Anisotropy, 0) == 1 && PendingRestart() == 0);
    shadow_live = 1;
    // An environment variable's option: locked, saying which.
    v = Show(Vignette, French);
    assert(v.locked && v.choices.size() == 1 && v.choices[0] == "NON" && v.info.find("RNC_VIGNETTE") != std::string::npos);
    assert(Choose(Vignette, 1) == -1 && Read(path).find("vignette") == std::string::npos && applied == 6);
    // The user's own lines are still there, as they were.
    assert(Read(path).rfind("# mine\nframe_rate=60\nfps_limit=60\nvsync=0\n", 0) == 0);
    // A graphics option this build's code lacks, and sharpening without its pass, are not shown.
    unavailable = RNC_GFX_DEPTH_OF_FIELD;
    SetAvailable(nullptr, [](int) { return false; });
    Reset();
    const std::vector<int> fewer = Visible();
    assert(fewer.size() == size_t(RowCount) - 2 && rnc_display_rows() == RowCount - 2);
    assert(std::find(fewer.begin(), fewer.end(), DepthOfField) == fewer.end());
    assert(std::find(fewer.begin(), fewer.end(), Sharpness) == fewer.end());
    SetAvailable(nullptr, nullptr);
    unavailable = -1;
    Reset();
    assert(rnc_display_rows() == RowCount);

    // The language row, on the game's GAME OPTIONS page (after its DIFFICULTY): each language in its
    // own words, saved as settings.ini spells it, at the next start; the alert names GAME OPTIONS.
    v = Show(Language, French);
    assert(v.label == "TEXT LANGUAGE" && v.choices.size() == 6 && v.choices[0] == "AUTOMATIQUE" && v.selected == 0);
    assert(v.id == FirstId + Language && v.kind == 'e' && PageOf(Language) == GameplayPage);
    assert(v.choices[2] == "FRANÇAIS" && v.info.find("next start") != std::string::npos);
    rnc_display_row(RowCount - 2, out, sizeof(out), FrenchC, nullptr);
    assert(!std::strcmp(out, "e\t208\tTEXT LANGUAGE\t0\tAUTOMATIQUE|ENGLISH|FRANÇAIS|PORTUGUÊS|PORTUGUÊS (BRASIL)|"
                             "ESPAÑOL (LATINOAMÉRICA)\tgameplay\tOPTIONS DE JEU"));
    assert(rnc_display_choose(FirstId + Language, 2) == 1 && Read(path).find("\nlanguage=fr\n") != std::string::npos);
    assert(PendingRestart() == 1 && Show(Language, French).selected == 2);
    rnc_display_title(FirstId + Language, out, sizeof(out), FrenchC, nullptr);
    assert(!std::strcmp(out, "OPTIONS DE JEU"));
    rnc_display_title(FirstId + Language, out, sizeof(out), nullptr, nullptr);
    assert(!std::strcmp(out, "GAME OPTIONS"));
    // RNC_LANGUAGE locks it: one choice, the language in effect, the variable named; nothing saved.
    SetEnv("RNC_LANGUAGE", "pt");
    RncSettings::Load();
    Reset();
    v = Show(Language, French);
    assert(v.locked && v.choices.size() == 1 && v.choices[0] == "PORTUGUÊS" && v.info.find("RNC_LANGUAGE") != std::string::npos);
    assert(Choose(Language, 1) == -1 && Read(path).find("\nlanguage=fr\n") != std::string::npos && PendingRestart() == 0);
    SetEnv("RNC_LANGUAGE", "");
    RncSettings::Load();
    Reset();
    assert(!Show(Language, French).locked && PendingRestart() == 0); // the file's fr is this start's now
    // The voice row after it: automatic, then the voices this copy has (North American: us fr pt br mx),
    // saved as voice_language, at the next start.
    v = Show(VoiceLanguage, French);
    assert(v.label == "VOICE LANGUAGE" && v.id == FirstId + VoiceLanguage && PageOf(VoiceLanguage) == GameplayPage);
    assert(v.choices.size() == 6 && v.choices[0] == "AUTOMATIQUE" && v.selected == 0);
    rnc_display_row(RowCount - 1, out, sizeof(out), FrenchC, nullptr);
    assert(!std::strcmp(out, "e\t224\tVOICE LANGUAGE\t0\tAUTOMATIQUE|ENGLISH|FRANÇAIS|PORTUGUÊS|PORTUGUÊS (BRASIL)|"
                             "ESPAÑOL (LATINOAMÉRICA)\tgameplay\tOPTIONS DE JEU"));
    assert(Choose(VoiceLanguage, 2) == 1 && Read(path).find("\nvoice_language=fr\n") != std::string::npos);
    assert(PendingRestart() == 1 && Show(VoiceLanguage, French).selected == 2);
    assert(Choose(VoiceLanguage, 0) == 1 && Read(path).find("\nvoice_language=auto\n") != std::string::npos);
    assert(PendingRestart() == 0);
    // A copy with the German voices: they join the row.
    RncSettings::SetAvailableVoices(RncSettings::ShippedVoices | 1u << 7);
    Reset();
    v = Show(VoiceLanguage, French);
    assert(v.choices.size() == 7 && v.choices[6] == "DEUTSCH");
    RncSettings::SetAvailableVoices(RncSettings::ShippedVoices);
    Reset();
    // A copy with British English and German as well (gpu/shim/rnc_languages.cpp found their text and
    // voices): they join the row in the page's order, named in their own words; the others stay out.
    RncSettings::SetAvailableLanguages(RncSettings::ShippedLanguages | 1u << 2 | 1u << 7);
    Reset();
    v = Show(Language, French);
    assert(v.choices.size() == 8 && v.choices[1] == "ENGLISH" && v.choices[2] == "ENGLISH (UK)");
    assert(v.choices[3] == "FRANÇAIS" && v.selected == 3 && v.choices[7] == "DEUTSCH");
    assert(Choose(Language, 2) == 1 && Read(path).find("\nlanguage=en-gb\n") != std::string::npos);
    assert(Choose(Language, 3) == 1 && PendingRestart() == 0);
    // Korean and both Chinese (the North American copy's text, English voices): named in English,
    // after the Latin ones.
    RncSettings::SetAvailableLanguages(RncSettings::ShippedLanguages | 1u << 2 | 1u << 10 | 1u << 22 | 1u << 23);
    Reset();
    v = Show(Language, French);
    assert(v.choices.size() == 10 && v.choices[7] == "KOREAN" && v.choices[8] == "CHINESE (SIMPLIFIED)");
    assert(v.choices[9] == "CHINESE (TRADITIONAL)");
    assert(Choose(Language, 8) == 1 && Read(path).find("\nlanguage=zh-hans\n") != std::string::npos);
    assert(Choose(Language, 3) == 1 && PendingRestart() == 0);
    RncSettings::SetAvailableLanguages(RncSettings::ShippedLanguages);
    Reset();
    assert(Show(Language, French).choices.size() == 6);
    // The page's own texts in the game's language (French here); the game's words stay its own.
    SetLanguage(2);
    Reset();
    v = Show(WindowMode, French);
    assert(v.label == "MODE D'AFFICHAGE" && v.choices[0] == "FENÊTRÉ" && v.info.find("Sans bordure") == 0);
    v = Show(FrameRate, French);
    assert(v.info.find("S'applique au prochain lancement.") != std::string::npos);
    assert(Show(Vsync, French).choices[1] == "OUI" && Show(Brightness, French).label == "LUMINOSITE");
    assert(AlertText().find("prochain lancement") != std::string::npos);
    v = Show(OutputResolution, French);
    assert(v.locked && v.info.find("variable d'environnement RNC_OUTPUT_RESOLUTION") != std::string::npos);
    SetLanguage(17); // Brazilian Portuguese
    Reset();
    assert(Show(WindowMode, French).choices[2] == "TELA CHEIA");
    SetLanguage(9); // Japanese: not in this edition, so English like the game
    Reset();
    assert(Show(WindowMode, French).label == "WINDOW MODE");
    // Every description fits the page's two lines above the rows (about 85 characters each).
    // Also with the restart note the upscaler row gets on 1.00 started without one.
    int too_long = 0;
    // The anti-aliasing row: both builds' texts, and locked to an upscaler (the longest name).
    for (const bool can_turn_on : {true, false})
    for (const int build : {0, 1})
    for (const int language : {1, 2, 7, 17, 20}) {
        RncUpscale::State::can_turn_on = can_turn_on;
        RncUpscale::build = build;
        // the anti-aliasing row unlocked, or locked by the one running (the longest name)
        s.upscaler = can_turn_on ? RncUpscale::Off : RncUpscale::Auto;
        RncSharpen::running_backend = can_turn_on ? RncUpscale::Off : RncUpscale::AmdFsr4;
        SetLanguage(language);
        Reset();
        for (int row = 0; row < RowCount; ++row) { // both pages
            const View shown = Show(row, French);
            const std::string& info = shown.info;
            size_t chars = 0;
            for (const char c : info) chars += (static_cast<unsigned char>(c) & 0xc0) != 0x80;
            if ((!shown.locked || row == AntiAliasing) && chars > 150) { // a locked row's text is for an env user
                std::printf("too long (%zu, language %d, row %d): %s\n", chars, language, row, info.c_str());
                ++too_long;
            }
        }
    }
    assert(!too_long);
    RncUpscale::State::can_turn_on = true;
    RncUpscale::build = 0;
    RncSharpen::running_backend = RncUpscale::Off;
    s.upscaler = RncUpscale::Fsr3;

    // The GRAPHICS page's own words in each language.
    SetLanguage(2);
    Reset();
    assert(PageTitle(GraphicsPage, French) == "OPTIONS GRAPHIQUES" && Show(ShadowQuality, French).choices[2] == "HAUTE");
    assert(Show(Anisotropy, French).choices[1] == "ANISOTROPE 2X" && Show(FieldOfView, French).label == "CHAMP DE VISION");
    SetLanguage(20);
    Reset();
    assert(PageTitle(GraphicsPage, French) == "OPCIONES GRÁFICAS" && Show(Contrast, French).choices[2] == "BAJO");
    SetLanguage(-1);
    Reset();

    // rnc: a size of its own in the file (an ultrawide one): listed after the others as the file spells it.
    SetEnv("RNC_OUTPUT_RESOLUTION", "");
    Write(path, "output_resolution=3440x1440\n");
    RncSettings::Load();
    Reset();
    v = Show(OutputResolution, French);
    assert(!v.locked && v.choices.size() == 5 && v.choices[4] == "3440x1440" && v.selected == 4);
    assert(Choose(OutputResolution, Index(v, "1440p")) != -1 && Read(path) == "output_resolution=1440p\n");

    // rnc: AMD FSR 4.1 in the file on a PC where it does not run (its start check failed): not listed,
    // and the row shows what runs instead, the FSR 4 add-on before FSR 3.1 (RncUpscale::Choose).
    Write(path, "upscaler=amdfsr4\n");
    RncSettings::Load();
    SetBackendCheck([](int backend) { return backend == RncUpscale::Fsr3 || backend == RncUpscale::Fsr4; });
    Reset();
    v = Show(Upscaler, nullptr);
    assert(v.choices.size() == 4 && v.choices[2] == "FSR 3.1" && v.choices[3] == "FSR 4 (add-on)" && v.selected == 3);
    SetBackendCheck([](int backend) { return backend == RncUpscale::Fsr3; });
    Reset();
    v = Show(Upscaler, nullptr);
    assert(v.choices.size() == 3 && v.choices[v.selected] == "FSR 3.1");
    // Where it runs it is listed; once it fails while running (UpscalersChanged) the next Show drops it,
    // and the row shows the fallback. Until then the page's indices keep their meaning.
    bool amd_runs = true;
    SetBackendCheck([&](int backend) { return backend == RncUpscale::Fsr3 || (backend == RncUpscale::AmdFsr4 && amd_runs); });
    Reset();
    v = Show(Upscaler, nullptr);
    assert(v.choices.size() == 4 && v.choices[3] == "AMD FSR 4.1" && v.selected == 3);
    amd_runs = false;
    UpscalersChanged();
    assert(Choose(Upscaler, 2) == 1 && Read(path) == "upscaler=fsr3\n"); // the index Show gave: FSR 3.1
    assert(Choose(Upscaler, 3) == 1 && Read(path) == "upscaler=amdfsr4\n");
    v = Show(Upscaler, nullptr);
    assert(v.choices.size() == 3 && v.choices[v.selected] == "FSR 3.1");
    assert(Choose(Upscaler, 3) == -1); // not listed any more
    SetBackendCheck([](int backend) { return backend == RncUpscale::Fsr3; });
    s.upscaler = RncUpscale::Fsr3;

    SetEnv("RNC_VIGNETTE", "");
    fs::remove_all(dir);
    std::puts("display page model: ok");
    return 0;
}
