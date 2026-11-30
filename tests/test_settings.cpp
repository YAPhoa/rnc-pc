// SPDX-License-Identifier: GPL-2.0-or-later
// settings.ini (gpu/shim/rnc_settings.cpp): the keys are read with their ranges, an environment
// variable overrides the file, and a save folder without a settings.ini gets the default file
// (RNC_CONFIG_DEFAULT) copied as it is, without the overrides; the game never writes it otherwise.
#undef NDEBUG // the checks are asserts; release builds define NDEBUG
#include "rnc_settings.h"
#include "rnc_sharpen.h"
#include "../rnc_gpu.h"

#include <cassert>
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <string>

extern "C" const char* rnc_button_icons(void);
extern "C" int rnc_frame_rate(void);
extern "C" int rnc_render_4k(void);
extern "C" void rnc_output_size(int* width, int* height);
extern "C" int rnc_graphics_setting(int option);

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

} // namespace

int main() {
    namespace fs = std::filesystem;
    const fs::path dir = "out/settings-scratch";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const std::string path = (dir / "settings.ini").string();
    for (const char* name : {"RNC_CONFIG_DEFAULT", "RNC_FRAME_RATE", "RNC_MOUSE_SENSITIVITY", "RNC_BUTTON_ICONS",
                             "RNC_SKIP_OPENING", "RNC_ASYNC_SHADERS", "RNC_ASYNC_COMPUTE", "RNC_VIBRATION",
                             "RNC_AUDIO_CHANNELS", "RNC_ANISOTROPY", "RNC_RENDER_RESOLUTION",
                             "RNC_UPSCALER", "RNC_UPSCALE_QUALITY", "RNC_OUTPUT_RESOLUTION", "RNC_LANGUAGE",
                             "RNC_VOICE_LANGUAGE"}) {
        SetEnv(name, "");
    }
    SetEnv("RNC_CONFIG", path.c_str());
    SetEnv("RNC_VSYNC", "0"); // overrides the file's vsync=1
    Write(path, "# Ratchet & Clank\n"
                "frame_rate=60\n"
                "skip_opening=1\n"
                "async_shaders=0\n"
                "async_shaders_skip_frames=-1\n"
                "master_volume=250\n"
                "audio_channels=5.1\n"
                "mouse_look=0\n"
                "mouse_sensitivity=5\n"
                "mouse_weapon_wheel=0\n"
                "button_icons=xbox\n"
                "vibration=40\n"
                "menu_confirm_swap=1\n"
                "vsync=1\n"
                "anisotropy=8\n"
                "render_resolution=4K\n"
                "prebuild_shaders=0\n"
                "upscaler=fsr3\n"
                "upscale_quality=performance\n"
                "output_resolution=1440P\n"
                "language=pt-br\n"
                "pad_map=cross=a\n");
    const std::string original = Read(path);
    RncSettings::Load();
    auto& s = RncSettings::Get();
    assert(s.frame_rate == 60 && rnc_frame_rate() == 60);
    assert(s.skip_opening && !s.async_shaders && s.async_shaders_skip_frames == -1);
    assert(s.master_volume == RncSettings::MasterVolumeMax); // 250 is held to 200
    assert(s.audio_channels == RncSettings::Audio51);
    assert(s.mouse_look == 0 && s.mouse_sensitivity == 10); // 5 is held to 10
    assert(s.mouse_weapon_wheel == 0);
    assert(s.button_icons == RncSettings::ButtonIconsXbox && std::string(rnc_button_icons()) == "xbox");
    assert(s.vibration == 40 && s.menu_confirm_swap == 1 && !s.vsync && !s.async_compute);
    assert(s.anisotropy == 8 && s.render_resolution == RncSettings::Render4k && rnc_render_4k());
    assert(s.pad_map == "cross=a");
    assert(!s.prebuild_shaders);
    assert(s.upscaler == RncUpscale::Fsr3 && s.upscale_ratio == RncUpscale::PerformanceRatio);
    assert(s.output_resolution == RncGraphics::Output1440p);
    assert(s.language == 17); // Brazilian Portuguese
    assert(Read(path) == original); // reading never writes the file
    // RNC_PREBUILD_SHADERS overrides the file's prebuild_shaders=0.
    SetEnv("RNC_PREBUILD_SHADERS", "1");
    RncSettings::Load();
    assert(s.prebuild_shaders);
    SetEnv("RNC_PREBUILD_SHADERS", "");

    // RNC_UPSCALER / RNC_UPSCALE_QUALITY override the file; a render scale is a ratio.
    SetEnv("RNC_UPSCALER", "dlss");
    SetEnv("RNC_UPSCALE_QUALITY", "75%");
    RncSettings::Load();
    assert(s.upscaler == RncUpscale::Dlss && std::fabs(s.upscale_ratio - 1.0f / 0.75f) < 1e-5f);
    assert(std::string(RncSettings::OverriddenBy("upscaler")) == "RNC_UPSCALER"); // locks the VIDEO row
    // The upscaler is live: a page parses a choice into the running values (the renderer switches).
    RncSettings::Parse(s, "upscaler", "fsr4.1");
    assert(s.upscaler.load() == RncUpscale::AmdFsr4);
    RncSettings::Parse(s, "upscaler", "off");
    assert(s.upscaler.load() == RncUpscale::Off);
    // anti_aliasing: the game's own by default, off, unknown values the game's; RNC_ANTI_ALIASING wins.
    assert(s.anti_aliasing == RncUpscale::AaGame);
    RncSettings::Parse(s, "anti_aliasing", "off");
    assert(s.anti_aliasing == RncUpscale::AaOff);
    RncSettings::Parse(s, "anti_aliasing", "fxaa");
    assert(s.anti_aliasing == RncUpscale::AaGame);
    SetEnv("RNC_ANTI_ALIASING", "off");
    RncSettings::Load();
    assert(s.anti_aliasing == RncUpscale::AaOff && std::string(RncSettings::OverriddenBy("anti_aliasing")) == "RNC_ANTI_ALIASING");
    SetEnv("RNC_ANTI_ALIASING", "");
    RncSettings::Load();
    assert(!RncSettings::OverriddenBy("anti_aliasing"));
    RncSettings::Parse(s, "anti_aliasing", "game");
    SetEnv("RNC_UPSCALER", "");
    SetEnv("RNC_UPSCALE_QUALITY", "");

    // output_resolution: the display size until resolved is the game's; RNC_OUTPUT_RESOLUTION wins.
    int w = 0, h = 0;
    rnc_output_size(&w, &h);
    assert(w == 1920 && h == 1080);
    RncSettings::ResolveOutput(true, 0, 0);
    rnc_output_size(&w, &h);
    assert(w == 2560 && h == 1440);
    // The game's code cannot take it: 1080p.
    RncSettings::ResolveOutput(false, 2560, 1440);
    rnc_output_size(&w, &h);
    assert(w == 1920 && h == 1080);
    SetEnv("RNC_OUTPUT_RESOLUTION", "3840x2160");
    RncSettings::Load();
    assert(s.output_resolution == RncGraphics::Output4k);
    RncSettings::ResolveOutput(true, 1920, 1080); // a fixed size ignores the monitor
    assert(s.output_width == 3840 && s.output_height == 2160);
    // auto: the largest 16:9 size that fits the monitor, 1080p to 4K, multiples of 4; on a monitor
    // wider than 16:9 (21:9, 32:9) the largest size of its own shape the game takes.
    SetEnv("RNC_OUTPUT_RESOLUTION", "auto");
    RncSettings::Load();
    assert(s.output_resolution == RncGraphics::OutputAuto);
    const int monitors[][4] = {{2560, 1440, 2560, 1440}, {3840, 2160, 3840, 2160}, {3440, 1440, 3440, 1440},
                               {5120, 2880, 3840, 2160}, {2880, 1620, 2880, 1620}, {1366, 768, 1920, 1080},
                               {1680, 1050, 1920, 1080}, {2560, 1600, 2560, 1440}, {1920, 1200, 1920, 1080},
                               {0, 0, 1920, 1080}, {2560, 1080, 2560, 1080}, {5120, 1440, 5120, 1440},
                               {3840, 1600, 3840, 1600}, {3840, 1080, 3840, 1080}, {1920, 800, 2592, 1080},
                               {5120, 2160, 4432, 1868}, {6880, 2880, 4448, 1860}};
    for (const auto& m : monitors) {
        RncSettings::ResolveOutput(true, m[0], m[1]);
        rnc_output_size(&w, &h);
        assert(w == m[2] && h == m[3] && w % 4 == 0 && h % 4 == 0);
        assert(w <= RncGraphics::MaxOutputWidth && (long long)w * h <= RncGraphics::MaxOutputPixels);
    }
    // A size of its own (any shape), each side rounded down to a multiple of 4, within what the game takes.
    const struct { const char* text; int w, h; } sizes[] = {
        {"3440x1440", 3440, 1440}, {"2560X1080", 2560, 1080}, {"3442x1443", 3440, 1440}, {"5120x1440", 5120, 1440},
        {"1920x1200", 1920, 1200}, {"3200x1800", 3200, 1800}, {"5124x1440", 0, 0}, {"3840x2400", 0, 0},
        {"1600x900", 0, 0}, {"7680x4320", 0, 0}, {"x1080", 0, 0}, {"2560x", 0, 0}, {"25a0x1080", 0, 0},
        {"2560x1080x2", 0, 0}, {"-2560x1080", 0, 0}, {"", 0, 0}};
    for (const auto& c : sizes) {
        const auto [cw, ch] = RncGraphics::ParseOutputSize(c.text);
        assert(cw == c.w && ch == c.h);
    }
    SetEnv("RNC_OUTPUT_RESOLUTION", "3440x1440");
    RncSettings::Load();
    assert(s.output_resolution == RncGraphics::OutputCustom && s.output_custom_width == 3440 &&
           s.output_custom_height == 1440);
    RncSettings::ResolveOutput(true, 1920, 1080); // a size of its own ignores the monitor
    rnc_output_size(&w, &h);
    assert(w == 3440 && h == 1440);
    RncSettings::ResolveOutput(false, 1920, 1080);
    rnc_output_size(&w, &h);
    assert(w == 1920 && h == 1080);
    SetEnv("RNC_OUTPUT_RESOLUTION", "5124x1440"); // too wide: 1080p
    RncSettings::Load();
    assert(s.output_resolution == RncGraphics::Output1080p && s.output_custom_width == 0);
    for (const char* key : {"1080p", "1440p", "4k", "2160p", "1440", "2560x1440", "AUTO"}) {
        assert(RncGraphics::ParseOutputResolution(key) >= 0);
    }
    assert(RncGraphics::ParseOutputResolution("8k") < 0 && RncGraphics::ParseOutputResolution("") < 0);
    SetEnv("RNC_OUTPUT_RESOLUTION", "");

    // Out-of-range values fall back as the comments in settings.example.ini say.
    Write(path, "frame_rate=500\nbutton_icons=gamecube\nasync_shaders_skip_frames=99\nmouse_look=\n"
                "render_resolution=8k\nanisotropy=3\nupscaler=xess\nupscale_quality=sharp\n"
                "output_resolution=8k\nlanguage=klingon\n");
    RncSettings::Load();
    assert(s.frame_rate == 30);
    assert(s.button_icons == RncSettings::ButtonIconsAuto && std::string(rnc_button_icons()) == "auto");
    assert(s.async_shaders_skip_frames == 60 && s.mouse_look == 1);
    assert(s.render_resolution == RncSettings::Render1080p && s.anisotropy == 0);
    // An unknown upscaler stays off (it would change the render size); an unknown quality is quality.
    assert(s.upscaler == RncUpscale::Off && s.upscale_ratio == RncUpscale::QualityRatio);
    // An unknown output size is the game's 1080p.
    assert(s.output_resolution == RncGraphics::Output1080p);
    assert(s.language == -1); // an unknown language is auto
    Write(path, "language=20\n"); // a PS4 language id as it is
    RncSettings::Load();
    assert(s.language == 20);
    SetEnv("RNC_LANGUAGE", "fr");
    RncSettings::Load();
    assert(s.language == 2 && std::string(RncSettings::OverriddenBy("language")) == "RNC_LANGUAGE");
    // Every language the runner can offer has a key, in the game's own ids' spellings' style.
    SetEnv("RNC_LANGUAGE", "de");
    RncSettings::Load();
    assert(s.language == 4);
    SetEnv("RNC_LANGUAGE", "en-gb");
    RncSettings::Load();
    assert(s.language == 18);
    SetEnv("RNC_LANGUAGE", "zh-hans");
    RncSettings::Load();
    assert(s.language == 11);
    SetEnv("RNC_VOICE_LANGUAGE", "pt-br");
    RncSettings::Load();
    assert(s.voice_language == 18 && std::string(RncSettings::OverriddenBy("voice_language")) == "RNC_VOICE_LANGUAGE");
    SetEnv("RNC_VOICE_LANGUAGE", "es-la");
    RncSettings::Load();
    assert(s.voice_language == 17);
    SetEnv("RNC_VOICE_LANGUAGE", "klingon");
    RncSettings::Load();
    assert(s.voice_language == -1);
    SetEnv("RNC_VOICE_LANGUAGE", "");
    for (int l = 1; l < RncSettings::VoiceCount; ++l) { // one key per voice language
        for (int k = 1; k < l; ++k) assert(RncSettings::VoiceIds[l] != RncSettings::VoiceIds[k]);
    }
    // The voices: the asked ones when the copy has them, else the text's own (the game's pairing),
    // else its other variety, else English. North American voices: us fr pt mx br.
    assert(RncSettings::AvailableVoices() == RncSettings::ShippedVoices);
    assert(RncSettings::ResolveVoice(-1, 2) == 6 && RncSettings::ResolveVoice(6, 1) == 6);   // fr text; fr voices, en text
    assert(RncSettings::ResolveVoice(-1, 18) == 1 && RncSettings::ResolveVoice(-1, 9) == 1); // gb, kr: English
    assert(RncSettings::ResolveVoice(-1, 20) == 17 && RncSettings::ResolveVoice(-1, 3) == 17); // es-LA; es: mx's
    assert(RncSettings::ResolveVoice(-1, 4) == 1 && RncSettings::ResolveVoice(7, 4) == 1);     // de text, de voices: none
    assert(RncSettings::ResolveVoice(13, 9) == 13 && RncSettings::ResolveVoice(-1, 7) == 13);  // pt voices, ko text; pt
    // A copy without English voices (here German and Japanese only): its first rather than none.
    RncSettings::SetAvailableVoices(1u << 7 | 1u << 9);
    assert(RncSettings::ResolveVoice(-1, 2) == 7 && RncSettings::ResolveVoice(9, 1) == 9 && RncSettings::ResolveVoice(-1, 0) == 9);
    RncSettings::SetAvailableVoices(RncSettings::ShippedVoices);
    SetEnv("RNC_LANGUAGE", "");
    for (int l = 1; l < RncSettings::LanguageCount; ++l) { // one key per game language
        for (int k = 1; k < l; ++k)
            assert(RncSettings::GameLanguage(RncSettings::LanguageIds[l]) != RncSettings::GameLanguage(RncSettings::LanguageIds[k]));
    }
    // The computer's language as the PS4 names it.
    assert(RncSettings::LanguageFromLocale("fr_FR.UTF-8") == 2 && RncSettings::LanguageFromLocale("fr-CA") == 22);
    assert(RncSettings::LanguageFromLocale("pt_BR.UTF-8") == 17 && RncSettings::LanguageFromLocale("pt_PT") == 7);
    assert(RncSettings::LanguageFromLocale("es_ES.UTF-8") == 3 && RncSettings::LanguageFromLocale("es-MX") == 20);
    assert(RncSettings::LanguageFromLocale("de_DE.UTF-8") == 4 && RncSettings::LanguageFromLocale("C") == 1);
    assert(RncSettings::LanguageFromLocale("") == 1 && RncSettings::LanguageFromLocale("en_GB") == 18);
    assert(RncSettings::LanguageFromLocale("ja_JP.UTF-8") == 0 && RncSettings::LanguageFromLocale("nb_NO") == 15);
    assert(RncSettings::LanguageFromLocale("zh_TW") == 10 && RncSettings::LanguageFromLocale("zh_CN") == 11);
    assert(RncSettings::LanguageFromLocale("ko_KR.UTF-8") == 9 && RncSettings::LanguageFromLocale("zh-Hant-HK") == 10);
    // What the game is told: the language when this copy has it, else its other variety, else English.
    // The North American five until the detection says more (the game's own map: es-LA 21 ...).
    assert(RncSettings::AvailableLanguages() == RncSettings::ShippedLanguages);
    assert(RncSettings::GameLanguage(20) == 21 && RncSettings::GameLanguage(18) == 2 && RncSettings::GameLanguage(40) == 1);
    assert(RncSettings::ResolveLanguage(2) == 2 && RncSettings::ResolveLanguage(22) == 22 && RncSettings::ResolveLanguage(17) == 17);
    assert(RncSettings::ResolveLanguage(3) == 20 && RncSettings::ResolveLanguage(4) == 1 && RncSettings::ResolveLanguage(18) == 1);
    assert(RncSettings::ResolveLanguage(0) == 1 && RncSettings::ResolveLanguage(-1) == 1 && RncSettings::ResolveLanguage(30) == 1);
    RncSettings::SetAvailableLanguages(RncSettings::ShippedLanguages | 1u << 2 | 1u << 7); // + British English, German
    assert(RncSettings::ResolveLanguage(18) == 18 && RncSettings::ResolveLanguage(4) == 4 && RncSettings::ResolveLanguage(3) == 20);
    // + Korean and Simplified Chinese (English voices, as the North American copy has them): Traditional
    // Chinese asks get Simplified.
    RncSettings::SetAvailableLanguages(RncSettings::ShippedLanguages | 1u << 10 | 1u << 22);
    assert(RncSettings::ResolveLanguage(9) == 9 && RncSettings::ResolveLanguage(11) == 11 && RncSettings::ResolveLanguage(10) == 11);
    RncSettings::SetAvailableLanguages(1u << 1 | 1u << 15); // a copy with Spain's Spanish only: Latin American asks get it
    assert(RncSettings::ResolveLanguage(20) == 3 && RncSettings::ResolveLanguage(17) == 1);
    rnc_languages_limit(RncSettings::ShippedLanguages);
    assert(rnc_languages() == 1u << 1);
    RncSettings::SetAvailableLanguages(RncSettings::ShippedLanguages);
    // An empty value keeps the default (on).
    Write(path, "prebuild_shaders=no\n");
    RncSettings::Load();
    assert(!s.prebuild_shaders);
    Write(path, "prebuild_shaders=\n");
    RncSettings::Load();
    assert(s.prebuild_shaders);

    // A save folder without settings.ini: the default file is read and copied there as it is
    // (RNC_VSYNC=0 still wins, but stays out of the copy).
    const std::string fallback = (dir / "default.ini").string(), saved = (dir / "save" / "settings.ini").string();
    fs::create_directories(dir / "save");
    Write(fallback, "# the default\nvsync=1\nvibration=55\n");
    SetEnv("RNC_CONFIG", saved.c_str());
    SetEnv("RNC_CONFIG_DEFAULT", fallback.c_str());
    RncSettings::Load();
    assert(s.vibration == 55 && !s.vsync);
    assert(Read(saved) == "# the default\nvsync=1\nvibration=55\n");
    // Once it has one, that file is read and the default left alone.
    Write(saved, "vibration=20\n");
    RncSettings::Load();
    assert(s.vibration == 20 && Read(fallback) == "# the default\nvsync=1\nvibration=55\n");

    // rnc: the Display page's writes. Only the keys given change: their lines (each one of a key
    // given twice, as Load takes the last), comments and other keys kept, the rest appended, LF.
    using RncSettings::RewriteIni;
    assert(RewriteIni("# fps_limit=30\nvsync=1\r\nfps_limit=60\nfps_limit=30\n", {{"fps_limit", "144"}}) ==
           "# fps_limit=30\nvsync=1\nfps_limit=144\nfps_limit=144\n");
    assert(RewriteIni("vsync=1", {{"display_mode", "borderless"}, {"vsync", "0"}}) ==
           "vsync=0\ndisplay_mode=borderless\n");
    assert(RewriteIni("", {{"vsync", "0"}}) == "vsync=0\n");
    assert(RewriteIni("vsync =1\n\n", {{"vsync", "0"}}) == "vsync =1\n\nvsync=0\n"); // as Load reads "vsync "
    assert(RewriteIni("a=1\n", {}) == "a=1\n");
    // What the file says, apart from the environment (RNC_VSYNC=0 is still set).
    bool present = true;
    assert(RncSettings::FileValue("vibration", &present) == "20" && present);
    assert(RncSettings::FileValue("vsync", &present).empty() && !present);
    assert(RncSettings::OverriddenBy("vsync") && std::string(RncSettings::OverriddenBy("vsync")) == "RNC_VSYNC");
    assert(!RncSettings::OverriddenBy("vibration"));
    // SaveKeys: through a temporary file, nothing else touched.
    Write(saved, "# mine\nvibration=20\n");
    assert(RncSettings::SaveKeys({{"fps_limit", "144"}}));
    assert(Read(saved) == "# mine\nvibration=20\nfps_limit=144\n" && !fs::exists(saved + ".tmp"));
    assert(RncSettings::FileValue("fps_limit", &present) == "144" && present);
    assert(RncSettings::SaveKeys({{"fps_limit", "60"}, {"vibration", "30"}}));
    assert(Read(saved) == "# mine\nvibration=30\nfps_limit=60\n");
    RncSettings::Load();
    assert(s.vibration == 30 && s.fps_limit == 60);
    // Before the save folder has a settings.ini: the default file's text, written there.
    fs::remove(saved);
    assert(RncSettings::SaveKeys({{"vsync", "0"}}));
    assert(Read(saved) == "# the default\nvsync=0\nvibration=55\n" &&
           Read(fallback) == "# the default\nvsync=1\nvibration=55\n");
    // A folder that cannot hold it: false, nothing remembered.
    SetEnv("RNC_CONFIG", (dir / "missing" / "settings.ini").string().c_str());
    assert(!RncSettings::SaveKeys({{"vsync", "1"}}));
    assert(RncSettings::FileValue("vsync") == "0");
    SetEnv("RNC_CONFIG", saved.c_str());

    // rnc: the game's own graphics options. Defaults: the PS4 game's look.
    {
        RncSettings::Values g;
        assert(g.motion_blur && g.depth_of_field && g.film_grain && g.vignette && g.bloom && g.ambient_occlusion);
        assert(g.contrast == RncSettings::ContrastStandard && g.field_of_view == 100 &&
               g.shadow_quality == RncSettings::ShadowPs4);
        const char* switches[] = {"motion_blur", "depth_of_field", "film_grain", "vignette", "bloom", "ambient_occlusion"};
        for (const char* key : switches) {
            for (const char* off : {"0", "off", "false", "No"}) {
                RncSettings::Values v;
                RncSettings::Parse(v, key, off);
                assert(!v.motion_blur + !v.depth_of_field + !v.film_grain + !v.vignette + !v.bloom + !v.ambient_occlusion == 1);
                RncSettings::Parse(v, key, "1");
                assert(v.motion_blur && v.depth_of_field && v.film_grain && v.vignette && v.bloom && v.ambient_occlusion);
            }
            for (const char* on : {"", "on", "TRUE", "maybe"}) { // empty and unknown: on, the game's own
                RncSettings::Values v;
                RncSettings::Parse(v, key, "0");
                RncSettings::Parse(v, key, on);
                assert(v.motion_blur && v.depth_of_field && v.film_grain && v.vignette && v.bloom && v.ambient_occlusion);
            }
        }
        const std::pair<const char*, int> contrasts[] = {
            {"standard", RncSettings::ContrastStandard}, {"high", RncSettings::ContrastHigh},
            {"low", RncSettings::ContrastLow}, {"", RncSettings::ContrastStandard}, {"vivid", RncSettings::ContrastStandard}};
        for (const auto& [value, want] : contrasts) {
            RncSettings::Values v;
            RncSettings::Parse(v, "contrast", "low");
            RncSettings::Parse(v, "contrast", value);
            assert(v.contrast == want);
        }
        const std::pair<const char*, int> fovs[] = {{"100", 100}, {"120", 120}, {"120%", 120}, {"80", 80},  {"140", 140},
                                                    {"60", 80},   {"200", 140}, {"", 100},     {"wide", 100}, {"110x", 100}};
        for (const auto& [value, want] : fovs) {
            RncSettings::Values v;
            RncSettings::Parse(v, "field_of_view", "90");
            RncSettings::Parse(v, "field_of_view", value);
            assert(v.field_of_view == want);
        }
        const std::pair<const char*, int> shadows[] = {{"low", RncSettings::ShadowLow}, {"ps4", RncSettings::ShadowPs4},
                                                       {"high", RncSettings::ShadowHigh}, {"", RncSettings::ShadowPs4},
                                                       {"ultra", RncSettings::ShadowPs4}, {"4096", RncSettings::ShadowPs4}};
        for (const auto& [value, want] : shadows) {
            RncSettings::Values v;
            RncSettings::Parse(v, "shadow_quality", "low");
            RncSettings::Parse(v, "shadow_quality", value);
            assert(v.shadow_quality == want);
        }
        // rnc: camera sensitivity, both keys percentages from 25 to 300 (100 the game's own speed),
        // the loader reads them through rnc_controls_setting; RNC_* over the file.
        assert(g.camera_sensitivity == 100 && g.camera_sensitivity_vertical == 100);
        const std::pair<const char*, int> cameras[] = {{"100", 100}, {"150", 150}, {"50%", 50}, {"25", 25}, {"300", 300},
                                                       {"10", 25},   {"500", 300}, {"", 100},   {"fast", 100}};
        for (const char* key : {"camera_sensitivity", "camera_sensitivity_vertical"}) {
            for (const auto& [value, want] : cameras) {
                RncSettings::Values v;
                RncSettings::Parse(v, key, "75");
                RncSettings::Parse(v, key, value);
                const bool vertical = key[18] == '_';
                assert((vertical ? v.camera_sensitivity_vertical : v.camera_sensitivity) == want);
                assert((vertical ? v.camera_sensitivity : v.camera_sensitivity_vertical) == 100);
            }
        }
        Write(saved, "camera_sensitivity=200\ncamera_sensitivity_vertical=150\n");
        SetEnv("RNC_CAMERA_SENSITIVITY_VERTICAL", "50");
        RncSettings::Load();
        assert(s.camera_sensitivity == 200 && s.camera_sensitivity_vertical == 50);
        assert(rnc_controls_setting(RNC_CTL_CAMERA) == 200 && rnc_controls_setting(RNC_CTL_CAMERA_VERTICAL) == 50);
        assert(std::string(RncSettings::OverriddenBy("camera_sensitivity_vertical")) == "RNC_CAMERA_SENSITIVITY_VERTICAL");
        SetEnv("RNC_CAMERA_SENSITIVITY_VERTICAL", "");
        // The file, then RNC_* over it; the loader reads them through rnc_graphics_setting (shadow
        // quality as the shadow map size).
        Write(saved, "motion_blur=0\nbloom=0\ncontrast=high\nfield_of_view=125\nshadow_quality=high\n");
        SetEnv("RNC_BLOOM", "1");
        SetEnv("RNC_FIELD_OF_VIEW", "90");
        SetEnv("RNC_SHADOW_QUALITY", "low");
        RncSettings::Load();
        assert(!s.motion_blur && s.bloom && s.contrast == RncSettings::ContrastHigh && s.field_of_view == 90 &&
               s.shadow_quality == RncSettings::ShadowLow);
        assert(std::string(RncSettings::OverriddenBy("bloom")) == "RNC_BLOOM" && !RncSettings::OverriddenBy("motion_blur"));
        assert(rnc_graphics_setting(0) == 0 && rnc_graphics_setting(4) == 1 && rnc_graphics_setting(5) == 1 &&
               rnc_graphics_setting(6) == RncSettings::ContrastHigh && rnc_graphics_setting(7) == 90 &&
               rnc_graphics_setting(8) == 1024 && rnc_graphics_setting(9) == 0);
        for (const char* env : {"RNC_BLOOM", "RNC_FIELD_OF_VIEW", "RNC_SHADOW_QUALITY"}) SetEnv(env, "");
        Write(saved, "shadow_quality=ps4\n");
        RncSettings::Load();
        assert(rnc_graphics_setting(8) == 1792);
    }

    // rnc: sharpness 0 (off, the default) to 10: a number outside is held to the range, a word is off.
    {
        RncSettings::Values v;
        assert(v.sharpness == 0);
        const std::pair<const char*, int> levels[] = {{"0", 0}, {"5", 5}, {"10", 10}, {"12", 10}, {"-2", 0},
                                                      {"", 0},  {"off", 0}, {"sharp", 0}, {"0.5", 0}};
        for (const auto& [value, want] : levels) {
            RncSettings::Parse(v, "sharpness", "7");
            RncSettings::Parse(v, "sharpness", value);
            assert(v.sharpness == want);
        }
        // The file, then RNC_SHARPNESS over it; a page's live change (Parse on the running values) is
        // what the next frame reads.
        SetEnv("RNC_SHARPNESS", "");
        Write(saved, "sharpness=4\n");
        RncSettings::Load();
        assert(s.sharpness == 4 && !RncSettings::OverriddenBy("sharpness"));
        SetEnv("RNC_SHARPNESS", "9");
        RncSettings::Load();
        assert(s.sharpness == 9 && std::string(RncSettings::OverriddenBy("sharpness")) == "RNC_SHARPNESS");
        SetEnv("RNC_SHARPNESS", "");
        RncSettings::Parse(s, "sharpness", "2");
        assert(s.sharpness == 2);
        // What a settings page reads (gpu/shim/rnc_sharpen.h): the level in use, available everywhere,
        // the runner's RCAS without an upscaler or with DLSS, FSR's own with an FSR backend.
        auto status = RncSharpen::Current();
        assert(status.level == 2 && status.available && status.path == RncUpscale::SharpenPath::Standalone);
        RncSharpen::running_backend = RncUpscale::Dlss;
        assert(RncSharpen::Current().path == RncUpscale::SharpenPath::Standalone);
        RncSharpen::running_backend = RncUpscale::Fsr4;
        RncSharpen::standalone_ready = false; // a GPU the runner's pass cannot run on: FSR still sharpens
        status = RncSharpen::Current();
        assert(status.available && status.path == RncUpscale::SharpenPath::Backend && status.note);
        RncSharpen::running_backend = RncUpscale::Off;
        assert(!RncSharpen::Current().available);
        RncSharpen::standalone_ready = true;
    }

    fs::remove_all(dir);
    std::puts("settings: ok");
    return 0;
}
