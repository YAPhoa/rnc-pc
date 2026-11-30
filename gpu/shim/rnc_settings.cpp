// SPDX-License-Identifier: GPL-2.0-or-later
#include "rnc_settings.h"
#include "rnc_graphics.h"
#include "../rnc_gpu.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>
#ifdef _WIN32
#include <windows.h>
#endif

namespace RncSettings {

namespace {

const char* Path() {
    const char* env = std::getenv("RNC_CONFIG");
    return env && env[0] ? env : "settings.ini";
}

// The file read: Path() when it exists, else RNC_CONFIG_DEFAULT (the launcher's: the one the
// setup wrote next to the exe, while Path() is the save folder's; CopyToSaveFolder fills it).
const char* ReadPath() {
    if (FILE* file = std::fopen(Path(), "r")) {
        std::fclose(file);
        return Path();
    }
    const char* fallback = std::getenv("RNC_CONFIG_DEFAULT");
    return fallback && fallback[0] ? fallback : Path();
}

bool Truthy(std::string_view value) {
    std::string lower;
    for (const char c : value) lower += char(std::tolower(static_cast<unsigned char>(c)));
    return lower == "1" || lower == "true" || lower == "yes" || lower == "on";
}

// rnc: an on/off graphics option: 1 (true, yes, on) or 0 (false, no, off); empty is on, the game's
// own, and so is anything else, with a message.
bool Switch(const std::string& key, const std::string& value) {
    std::string lower;
    for (const char c : value) lower += char(std::tolower(static_cast<unsigned char>(c)));
    if (lower == "0" || lower == "false" || lower == "no" || lower == "off") return false;
    if (!lower.empty() && !Truthy(lower)) std::printf("Settings: %s=%s is not 1 or 0; using 1\n", key.c_str(), value.c_str());
    return true;
}

// rnc: the on/off graphics options (Values' members).
constexpr std::pair<const char*, std::atomic<bool> Values::*> GraphicsSwitches[] = {
    {"motion_blur", &Values::motion_blur}, {"depth_of_field", &Values::depth_of_field},
    {"film_grain", &Values::film_grain},   {"vignette", &Values::vignette},
    {"bloom", &Values::bloom},             {"ambient_occlusion", &Values::ambient_occlusion},
};

// rnc: a percentage ("150" or "150%") from `lo` to `hi`; 100 when empty or not a number, with a
// message when it is not one or out of range.
int PercentIn(const std::string& key, const std::string& value, int lo, int hi) {
    char* end = nullptr;
    const long percent = std::strtol(value.c_str(), &end, 10);
    const bool number = !value.empty() && end != value.c_str() && (*end == 0 || (*end == '%' && end[1] == 0));
    const int out = number ? int(std::clamp<long>(percent, lo, hi)) : 100;
    if (!value.empty() && (!number || percent != out)) {
        std::printf("Settings: %s=%s is not %d to %d; using %d\n", key.c_str(), value.c_str(), lo, hi, out);
    }
    return out;
}

// rnc: key `key` of the game's graphics options into `v`; false when it is none of them.
bool SetGraphics(Values& v, const std::string& key, const std::string& value) {
    for (const auto& [name, member] : GraphicsSwitches) {
        if (key == name) {
            (v.*member) = Switch(key, value);
            return true;
        }
    }
    if (key == "contrast") {
        const auto* found = std::find(std::begin(ContrastKeys), std::end(ContrastKeys), value);
        v.contrast = found == std::end(ContrastKeys) ? ContrastStandard : int(found - std::begin(ContrastKeys));
        if (found == std::end(ContrastKeys) && !value.empty()) {
            std::printf("Settings: contrast=%s is not standard, high or low; using standard\n", value.c_str());
        }
    } else if (key == "shadow_quality") {
        const auto* found = std::find(std::begin(ShadowQualityKeys), std::end(ShadowQualityKeys), value);
        v.shadow_quality = found == std::end(ShadowQualityKeys) ? ShadowPs4 : int(found - std::begin(ShadowQualityKeys));
        if (found == std::end(ShadowQualityKeys) && !value.empty()) {
            std::printf("Settings: shadow_quality=%s is not low, ps4 or high; using ps4\n", value.c_str());
        }
    } else if (key == "field_of_view") {
        // A percentage of the game's own ("120" or "120%"), 80 to 140.
        char* end = nullptr;
        const long percent = std::strtol(value.c_str(), &end, 10);
        const bool number = !value.empty() && end != value.c_str() && (*end == 0 || (*end == '%' && end[1] == 0));
        v.field_of_view = number ? int(std::clamp<long>(percent, FieldOfViewMin, FieldOfViewMax)) : FieldOfViewDefault;
        if (!value.empty() && (!number || percent != v.field_of_view)) {
            std::printf("Settings: field_of_view=%s is not 80 to 140; using %d\n", value.c_str(), v.field_of_view.load());
        }
    } else {
        return false;
    }
    return true;
}

void Set(Values& v, const std::string& key, const std::string& value) {
    const int i = std::atoi(value.c_str());
    if (key == "display_mode") {
        v.display_mode = RncGraphics::ParseDisplayMode(value);
    } else if (key == "vsync") {
        v.vsync = Truthy(value);
    } else if (key == "tearing") {
        v.tearing = Truthy(value);
    } else if (key == "monitor") {
        v.monitor = RncGraphics::ParseMonitor(value);
    } else if (key == "window") {
        const auto [w, h] = RncGraphics::ParseWindowSize(value);
        v.window_width = w;
        v.window_height = h;
    } else if (key == "fps_limit") {
        v.fps_limit = value == "unlimited" ? RncGraphics::FpsUnlimited : RncGraphics::ParseFpsLimit(i);
    } else if (key == "async_shaders") {
        v.async_shaders = Truthy(value);
    } else if (key == "async_shaders_skip_frames") {
        v.async_shaders_skip_frames = value.empty() ? 1 : std::clamp(i, -1, 60);
    } else if (key == "async_compute") {
        v.async_compute = Truthy(value);
    } else if (key == "prebuild_shaders") {
        v.prebuild_shaders = value.empty() || Truthy(value);
    } else if (key == "frames_queued") {
        v.frames_queued = RncGraphics::ParseFramesQueued(value.empty() ? -1 : i);
    } else if (key == "anisotropy") {
        v.anisotropy = RncGraphics::ParseAnisotropy(i);
    } else if (key == "vibration") {
        v.vibration = value.empty() ? 50 : std::clamp(i, 0, 100);
    } else if (key == "mouse_look") {
        v.mouse_look = value.empty() || Truthy(value) ? 1 : 0;
    } else if (key == "mouse_weapon_wheel") {
        v.mouse_weapon_wheel = value.empty() || Truthy(value) ? 1 : 0;
    } else if (key == "mouse_sensitivity") {
        v.mouse_sensitivity = value.empty() ? 100 : std::clamp(i, 10, 1000);
    } else if (key == "camera_sensitivity") {
        v.camera_sensitivity = PercentIn(key, value, CameraSensitivityMin, CameraSensitivityMax);
    } else if (key == "camera_sensitivity_vertical") {
        v.camera_sensitivity_vertical = PercentIn(key, value, CameraSensitivityMin, CameraSensitivityMax);
    } else if (key == "pad_map") {
        v.pad_map = value;
    } else if (key == "key_map") {
        v.key_map = value;
    } else if (key == "menu_confirm_swap") {
        v.menu_confirm_swap = Truthy(value) || value == "circle" ? 1 : 0;
    } else if (key == "skip_opening") {
        v.skip_opening = Truthy(value);
    } else if (key == "frame_rate") {
        // rnc: 30 is the game's own cap; anything else outside 30-240 keeps it.
        v.frame_rate = i >= 30 && i <= 240 ? i : 30;
        if (!value.empty() && v.frame_rate != i) {
            std::printf("Settings: frame_rate=%s is not 30 to 240; using 30\n", value.c_str());
        }
    } else if (key == "master_volume") {
        v.master_volume = value.empty() ? MasterVolumeDefault : std::clamp(i, MasterVolumeMin, MasterVolumeMax);
    } else if (key == "audio_channels") {
        v.audio_channels = ParseAudioChannels(value);
    } else if (key == "button_icons") {
        const auto* found = std::find(std::begin(ButtonIconKeys), std::end(ButtonIconKeys), value);
        v.button_icons = found == std::end(ButtonIconKeys) ? ButtonIconsAuto : int(found - std::begin(ButtonIconKeys));
        if (found == std::end(ButtonIconKeys) && !value.empty()) {
            std::printf("Settings: button_icons=%s is not auto, ps4, xbox or keyboard; using auto\n", value.c_str());
        }
    } else if (key == "language") {
        const auto* found = std::find(std::begin(LanguageKeys), std::end(LanguageKeys), value);
        const bool number = !value.empty() && std::all_of(value.begin(), value.end(), [](char c) { return c >= '0' && c <= '9'; });
        if (found != std::end(LanguageKeys)) {
            v.language = LanguageIds[found - std::begin(LanguageKeys)];
        } else if (number && i <= 22) {
            v.language = i;
        } else {
            v.language = -1;
            if (!value.empty()) {
                std::printf("Settings: language=%s is not auto, en, en-gb, fr, pt, pt-br, es-la, da, de, es, fi, it, nl, "
                            "no, pl, sv, tr, ru, ja, ko, zh-hans, zh-hant, ar or 0-22; using auto\n", value.c_str());
            }
        }
    } else if (key == "voice_language") {
        const auto* found = std::find(std::begin(VoiceKeys), std::end(VoiceKeys), value);
        v.voice_language = found == std::end(VoiceKeys) ? -1 : VoiceIds[found - std::begin(VoiceKeys)];
        if (found == std::end(VoiceKeys) && !value.empty()) {
            std::printf("Settings: voice_language=%s is not auto, en, fr, pt, pt-br, es-la, da, de, es, fi, it, nl, no, "
                        "pl, sv, tr, ru, ja or ar; using auto\n", value.c_str());
        }
    } else if (key == "render_resolution") {
        std::string lower;
        for (const char c : value) lower += char(std::tolower(static_cast<unsigned char>(c)));
        v.render_resolution = lower == "4k" || lower == "2160p" ? Render4k : Render1080p;
        if (!lower.empty() && lower != "1080p" && lower != "4k" && lower != "2160p") {
            std::printf("Settings: render_resolution=%s is not 1080p or 4k; using 1080p\n", value.c_str());
        }
    } else if (SetGraphics(v, key, value)) { // rnc: the game's own graphics options
    } else if (key == "output_resolution") {
        int output = RncGraphics::ParseOutputResolution(value);
        const auto [custom_w, custom_h] = RncGraphics::ParseOutputSize(value);
        if (output < 0 && custom_w) output = RncGraphics::OutputCustom;
        v.output_resolution = output < 0 ? RncGraphics::Output1080p : output;
        v.output_custom_width = output == RncGraphics::OutputCustom ? custom_w : 0;
        v.output_custom_height = output == RncGraphics::OutputCustom ? custom_h : 0;
        if (output < 0 && !value.empty()) {
            std::printf("Settings: output_resolution=%s is not 1080p, 1440p, 4k, auto or a size from 1920x1080 to "
                        "3840x2160's pixels (5120 wide at most); using 1080p\n",
                        value.c_str());
        }
    } else if (key == "upscaler") {
        // rnc: unknown names keep it off (the upscaler changes the render size).
        const int backend = RncUpscale::ParseBackend(value);
        v.upscaler = backend < 0 ? RncUpscale::Off : backend;
        if (backend < 0) {
            std::printf("Settings: upscaler=%s is not off, auto, fsr3, fsr4, amdfsr4 or dlss; using off\n", value.c_str());
        }
    } else if (key == "upscale_quality") {
        const float ratio = RncUpscale::ParseQuality(value);
        v.upscale_ratio = ratio > 0.0f ? ratio : RncUpscale::QualityRatio;
        if (ratio == 0.0f) {
            std::printf("Settings: upscale_quality=%s is not quality, balanced, performance, ultra_performance, "
                        "native or a render scale; using quality\n", value.c_str());
        }
    } else if (key == "anti_aliasing") {
        // rnc: the game's own (SMAA on 1.00, its temporal AA on 1.09) or off; anything else the game's.
        const int aa = RncUpscale::ParseAntiAliasing(value);
        v.anti_aliasing = aa < 0 ? RncUpscale::AaGame : aa;
        if (aa < 0) std::printf("Settings: anti_aliasing=%s is not game or off; using game\n", value.c_str());
    } else if (key == "sharpness") {
        // rnc: 0 (off) to 10; a number outside is held to that range, anything else is off.
        const int level = RncUpscale::ParseSharpness(value);
        v.sharpness = level < 0 ? RncUpscale::SharpnessDefault : level;
        if (level < 0 || (level != i && !value.empty() && value != "off")) {
            std::printf("Settings: sharpness=%s is not 0 to 10; using %d\n", value.c_str(), v.sharpness.load());
        }
    } else {
        std::printf("Settings: unknown key %s\n", key.c_str());
    }
}

bool Exists(const char* path) {
    FILE* file = std::fopen(path, "r");
    if (file) std::fclose(file);
    return file != nullptr;
}

// Gives the save folder its own settings.ini at start: the default file copied as it is (the
// environment overrides stay out of it). Nothing when there is no default file.
void CopyToSaveFolder() {
    const char* env = std::getenv("RNC_CONFIG"); /* the launcher's or run.py's save folder */
    if (!env || !env[0] || Exists(Path())) return;
    const char* source = ReadPath();
    if (std::string_view(source) == Path()) return;
    FILE* in = std::fopen(source, "rb");
    if (!in) return;
    std::string data;
    char buffer[4096];
    for (size_t n; (n = std::fread(buffer, 1, sizeof(buffer), in)) > 0;) data.append(buffer, n);
    std::fclose(in);
    FILE* out = std::fopen(Path(), "wb");
    if (!out) {
        std::printf("Settings: cannot write %s\n", Path());
        return;
    }
    const bool ok = std::fwrite(data.data(), 1, data.size(), out) == data.size();
    if (std::fclose(out) != 0 || !ok) {
        std::printf("Settings: cannot write %s\n", Path());
        std::remove(Path());
        return;
    }
    std::printf("Settings: copied %s to %s\n", source, Path());
}

// rnc: what settings.ini holds (read at start, then each SaveKeys) and the keys an environment
// variable set at this start; file_mutex guards both and the file's writes.
std::mutex file_mutex;
std::map<std::string, std::string> file_values;
std::map<std::string, const char*> overrides;

// The whole of `path`, or false when it cannot be read.
bool ReadAll(const char* path, std::string& text) {
    FILE* file = std::fopen(path, "rb");
    if (!file) return false;
    char buffer[4096];
    for (size_t n; (n = std::fread(buffer, 1, sizeof(buffer), file)) > 0;) text.append(buffer, n);
    std::fclose(file);
    return true;
}

} // namespace

int LanguageFromLocale(std::string_view locale) {
    std::string l;
    for (const char c : locale) {
        if (c == '.' || c == '@') break;
        l += c == '_' ? '-' : char(std::tolower(static_cast<unsigned char>(c)));
    }
    const std::string_view lang = std::string_view(l).substr(0, l.find('-'));
    if (l == "fr-ca") return 22;
    if (l == "pt-br") return 17;
    if (l == "en-gb" || l == "en-ie" || l == "en-au" || l == "en-nz") return 18; // British spelling
    if (lang == "es") return l == "es" || l == "es-es" ? 3 : 20; // the Americas: Latin American
    if (l == "zh-tw" || l == "zh-hk" || l == "zh-mo" || l.starts_with("zh-hant")) return 10;
    // SCE_SYSTEM_PARAM_LANG_*: ja 0, fr 2, de 4, it 5, nl 6, pt 7, ru 8, ko 9, zh 11, fi 12, sv 13,
    // da 14, no 15, pl 16, tr 19, ar 21.
    static constexpr std::pair<std::string_view, int> ids[] = {
        {"ja", 0}, {"fr", 2}, {"de", 4}, {"it", 5}, {"nl", 6}, {"pt", 7}, {"ru", 8}, {"ko", 9}, {"zh", 11},
        {"fi", 12}, {"sv", 13}, {"da", 14}, {"nb", 15}, {"nn", 15}, {"no", 15}, {"pl", 16}, {"tr", 19}, {"ar", 21}};
    for (const auto& [name, id] : ids) {
        if (lang == name) return id;
    }
    return 1;
}

int GameLanguage(int ps4) {
    // The game's table (1.00 0x2c8ec40, 1.09 0x29a2ab0): ja 9, en 1, fr 6, es 15, de 7, it 8, nl 4,
    // pt 13, ru 14, ko 10, zh-TW 23, zh-CN 22, fi 5, sv 16, da 3, no 11, pl 12, pt-BR 18, en-GB 2,
    // tr 20, es-LA 21, ar 19, fr-CA 6; any other id English.
    static constexpr int game[23] = {9, 1, 6, 15, 7, 8, 4, 13, 14, 10, 23, 22, 5, 16, 3, 11, 12, 18, 2, 20, 21, 19, 6};
    return ps4 >= 0 && ps4 < 23 ? game[ps4] : 1;
}

namespace {
std::atomic<unsigned> available_languages{ShippedLanguages};
std::atomic<bool> language_told{false};
} // namespace

void SetAvailableLanguages(unsigned game_languages) {
    if (language_told) std::printf("Settings: the languages changed after the game was told one\n");
    available_languages = game_languages;
}

unsigned AvailableLanguages() {
    return available_languages;
}

int ResolveLanguage(int ps4) {
    const unsigned have = available_languages;
    const auto ok = [have](int id) { return id >= 0 && id <= 22 && (have >> GameLanguage(id) & 1); };
    if (ok(ps4)) return ps4;
    // Spain's / Latin American Spanish, Portugal's / Brazilian Portuguese, British / American English,
    // Traditional / Simplified Chinese; Arabic's text is British English's (rnc_languages.h).
    static constexpr std::pair<int, int> other[] = {{3, 20}, {20, 3}, {7, 17}, {17, 7}, {18, 1}, {10, 11}, {11, 10},
                                                    {21, 18}};
    for (const auto& [from, to] : other) {
        if (from == ps4 && ok(to)) return to;
    }
    return 1;
}

int SystemLanguage() {
    static const int id = [] {
        language_told = true;
        if (Get().language >= 0) {
            const int told = ResolveLanguage(Get().language);
            if (told != Get().language)
                std::printf("Settings: PS4 language %d's text is not in this copy; PS4 language %d\n",
                            Get().language, told);
            return told;
        }
#ifdef _WIN32
        wchar_t name[LOCALE_NAME_MAX_LENGTH] = {};
        std::string locale;
        if (GetUserDefaultLocaleName(name, LOCALE_NAME_MAX_LENGTH) > 0) {
            for (const wchar_t* w = name; *w; ++w) locale += char(*w < 128 ? *w : '?');
        }
#else
        std::string locale;
        for (const char* env : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
            if (const char* value = std::getenv(env); value && value[0]) {
                locale = value;
                break;
            }
        }
#endif
        const int found = ResolveLanguage(LanguageFromLocale(locale));
        std::printf("Settings: language auto: %s -> PS4 language %d\n", locale.empty() ? "(none)" : locale.c_str(), found);
        return found;
    }();
    return id;
}

int GameVoice(int game) {
    // The game's table (1.00 0x2c8a9f0, 1.09 0x2899610), by language id - 1.
    static constexpr int voice[21] = {1, 1, 3, 4, 5, 6, 7, 8, 9, 1, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 17};
    return game >= 1 && game <= 21 ? voice[game - 1] : 1;
}

namespace {
std::atomic<unsigned> available_voices{ShippedVoices};
std::atomic<bool> voices_fixed{false}, voice_told{false};
} // namespace

void SetAvailableVoices(unsigned voices) {
    if (voice_told) std::printf("Settings: the voices changed after the game was told them\n");
    available_voices = voices;
}

unsigned AvailableVoices() {
    return voices_fixed ? 0 : available_voices.load();
}

void FixVoices() {
    if (voice_told) std::printf("Settings: the voices were fixed after the game was told them\n");
    voices_fixed = true;
}

int ResolveVoice(int asked, int ps4) {
    const int paired = GameVoice(GameLanguage(ps4));
    if (voices_fixed) return paired;
    const unsigned have = available_voices;
    const auto ok = [have](int v) { return v >= 1 && v <= 23 && (have >> v & 1); };
    if (ok(asked)) return asked;
    if (ok(paired)) return paired;
    // Spain's / Latin American Spanish (mx's voices), Portugal's / Brazilian Portuguese.
    static constexpr std::pair<int, int> other[] = {{15, 17}, {17, 15}, {13, 18}, {18, 13}};
    for (const auto& [from, to] : other) {
        if (from == paired && ok(to)) return to;
    }
    // English, else (a copy without English voices) the first it has, rather than none.
    const unsigned voiced = have & 0xfffffeu;
    return ok(1) || !voiced ? 1 : std::countr_zero(voiced);
}

int VoiceLanguage() {
    static const int id = [] {
        voice_told = true;
        const int asked = Get().voice_language, voice = ResolveVoice(asked, SystemLanguage());
        if (asked >= 0 && voice != asked)
            std::printf("Settings: voice language %d is not in this copy; voice language %d\n", asked, voice);
        return voice;
    }();
    return id;
}

int VoiceOverride() {
    const int voice = VoiceLanguage();
    const int paired = GameVoice(GameLanguage(SystemLanguage()));
    if (voice != paired) {
        static std::once_flag told;
        std::call_once(told, [&] { std::printf("Settings: voices %d instead of the game's %d\n", voice, paired); });
    }
    return voice != paired ? voice : 0;
}

void Parse(Values& v, const std::string& key, const std::string& value) {
    Set(v, key, value);
}

std::string RewriteIni(std::string_view text, const std::vector<std::pair<std::string, std::string>>& keys) {
    std::vector<bool> done(keys.size());
    std::string out;
    while (!text.empty()) {
        const size_t end = text.find('\n');
        std::string line{text.substr(0, end)};
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (!line.empty() && line[0] != '#' && eq != std::string::npos) {
            const std::string key = line.substr(0, eq); // as Load splits it
            for (size_t i = 0; i < keys.size(); ++i) {
                if (keys[i].first == key) {
                    line = keys[i].first + "=" + keys[i].second;
                    done[i] = true;
                    break;
                }
            }
        }
        out += line;
        out += '\n';
    }
    for (size_t i = 0; i < keys.size(); ++i) {
        if (!done[i]) out += keys[i].first + "=" + keys[i].second + "\n";
    }
    return out;
}

bool SaveKeys(const std::vector<std::pair<std::string, std::string>>& keys) {
    namespace fs = std::filesystem;
    std::scoped_lock lock{file_mutex};
    std::string text;
    ReadAll(ReadPath(), text); // the default file's text until the save folder has its own
    const std::string out = RewriteIni(text, keys);
    const fs::path path{Path()};
    fs::path temp = path;
    temp += ".tmp";
    FILE* file = std::fopen(temp.string().c_str(), "wb");
    bool ok = file && std::fwrite(out.data(), 1, out.size(), file) == out.size();
    if (file && std::fclose(file) != 0) ok = false;
    std::error_code ec;
    if (ok) fs::rename(temp, path, ec); // replaces the old file, on Windows as well
    if (!ok || ec) {
        std::printf("Settings: cannot write %s\n", Path());
        fs::remove(temp, ec);
        return false;
    }
    for (const auto& [key, value] : keys) file_values[key] = value;
    std::string names;
    for (const auto& [key, value] : keys) names += " " + key + "=" + value;
    std::printf("Settings: saved%s to %s\n", names.c_str(), Path());
    return true;
}

std::string FileValue(const std::string& key, bool* present) {
    std::scoped_lock lock{file_mutex};
    const auto found = file_values.find(key);
    if (present) *present = found != file_values.end();
    return found == file_values.end() ? std::string() : found->second;
}

const char* OverriddenBy(const std::string& key) {
    std::scoped_lock lock{file_mutex};
    const auto found = overrides.find(key);
    return found == overrides.end() ? nullptr : found->second;
}

Values& Get() {
    static Values values;
    return values;
}

void Load() {
    auto& v = Get();
    const char* path = ReadPath();
    std::map<std::string, std::string> read;
    if (FILE* file = std::fopen(path, "r")) {
        char line[1024];
        while (std::fgets(line, sizeof(line), file)) {
            std::string text{line};
            text.erase(text.find_last_not_of(" \t\r\n") + 1);
            const auto eq = text.find('=');
            if (text.empty() || text[0] == '#' || eq == std::string::npos) {
                continue;
            }
            Set(v, text.substr(0, eq), text.substr(eq + 1));
            read[text.substr(0, eq)] = text.substr(eq + 1); // the last line of a key wins, as for Set
        }
        std::fclose(file);
        std::printf("Settings: %s\n", path);
    }
    std::map<std::string, const char*> set_by;
    const std::pair<const char*, const char*> env_keys[] = {
        {"RNC_DISPLAY_MODE", "display_mode"}, {"RNC_VSYNC", "vsync"},
        {"RNC_TEARING", "tearing"},
        {"RNC_MONITOR", "monitor"},           {"RNC_WINDOW", "window"},
        {"RNC_ASYNC_SHADERS", "async_shaders"}, {"RNC_FRAMES_AHEAD", "frames_queued"},
        {"RNC_ASYNC_SHADERS_SKIP_FRAMES", "async_shaders_skip_frames"},
        {"RNC_ASYNC_COMPUTE", "async_compute"}, {"RNC_PREBUILD_SHADERS", "prebuild_shaders"},
        {"RNC_ANISOTROPY", "anisotropy"},     {"RNC_VIBRATION", "vibration"},
        {"RNC_MOUSE_LOOK", "mouse_look"},     {"RNC_MOUSE_SENSITIVITY", "mouse_sensitivity"},
        {"RNC_MOUSE_WEAPON_WHEEL", "mouse_weapon_wheel"},
        {"RNC_CAMERA_SENSITIVITY", "camera_sensitivity"},
        {"RNC_CAMERA_SENSITIVITY_VERTICAL", "camera_sensitivity_vertical"},
        {"RNC_AUDIO_VOLUME", "master_volume"}, {"RNC_AUDIO_CHANNELS", "audio_channels"},
        {"RNC_MENU_CONFIRM_SWAP", "menu_confirm_swap"}, {"RNC_SKIP_OPENING", "skip_opening"},
        {"RNC_PAD_MAP", "pad_map"},       {"RNC_KEY_MAP", "key_map"},
        {"RNC_LANGUAGE", "language"},         {"RNC_VOICE_LANGUAGE", "voice_language"},
        {"RNC_BUTTON_ICONS", "button_icons"}, {"RNC_RENDER_RESOLUTION", "render_resolution"},
        {"RNC_FRAME_RATE", "frame_rate"},
        {"RNC_MOTION_BLUR", "motion_blur"},   {"RNC_DEPTH_OF_FIELD", "depth_of_field"},
        {"RNC_FILM_GRAIN", "film_grain"},     {"RNC_VIGNETTE", "vignette"},
        {"RNC_BLOOM", "bloom"},               {"RNC_AMBIENT_OCCLUSION", "ambient_occlusion"},
        {"RNC_CONTRAST", "contrast"},         {"RNC_FIELD_OF_VIEW", "field_of_view"},
        {"RNC_SHADOW_QUALITY", "shadow_quality"},
        {"RNC_OUTPUT_RESOLUTION", "output_resolution"},
        {"RNC_UPSCALER", "upscaler"},         {"RNC_UPSCALE_QUALITY", "upscale_quality"},
        {"RNC_SHARPNESS", "sharpness"},       {"RNC_ANTI_ALIASING", "anti_aliasing"},
    };
    for (const auto& [env, key] : env_keys) {
        if (const char* value = std::getenv(env); value && value[0]) {
            Set(v, key, value);
            set_by[key] = env;
        }
    }
    {
        std::scoped_lock lock{file_mutex};
        file_values = std::move(read);
        overrides = std::move(set_by);
    }
    CopyToSaveFolder();
}

void ResolveOutput(bool supported, int monitor_width, int monitor_height) {
    auto& v = Get();
    const auto [w, h] = RncGraphics::OutputSize(v.output_resolution, monitor_width, monitor_height,
                                                {v.output_custom_width, v.output_custom_height});
    const std::string spelled = v.output_resolution == RncGraphics::OutputCustom
                                    ? std::to_string(v.output_custom_width) + "x" + std::to_string(v.output_custom_height)
                                    : std::string(RncGraphics::OutputResolutionKeys[v.output_resolution]);
    const char* key = spelled.c_str();
    if ((w != 1920 || h != 1080) && !supported) {
        std::printf("Output: output_resolution=%s needs the game's code the patch was made for; 1920x1080\n", key);
        v.output_width = 1920;
        v.output_height = 1080;
        return;
    }
    v.output_width = w;
    v.output_height = h;
    if (v.output_resolution == RncGraphics::OutputAuto) {
        std::printf("Output: %dx%d (output_resolution=auto, monitor %dx%d)\n", w, h, monitor_width, monitor_height);
    } else if (w != 1920 || h != 1080) {
        std::printf("Output: %dx%d (output_resolution=%s)\n", w, h, key);
    }
}

} // namespace RncSettings

// rnc: the game's display size (src/runtime_render_size.c, probe.c).
extern "C" void rnc_output_size(int* width, int* height) {
    *width = RncSettings::Get().output_width;
    *height = RncSettings::Get().output_height;
}

extern "C" int rnc_gpu_menu_confirm_swap(void) {
    return RncSettings::Get().menu_confirm_swap.load(std::memory_order_relaxed);
}

extern "C" const char* rnc_button_icons(void) {
    return RncSettings::ButtonIconKeys[RncSettings::Get().button_icons].data();
}

// rnc: settings.ini language (RNC_LANGUAGE) as a PS4 language id (runtime_services.c).
extern "C" int rnc_system_language(void) {
    return RncSettings::SystemLanguage();
}

// rnc: the game's languages this copy runs (runtime_language.c lets them through the game's choice).
extern "C" unsigned rnc_languages(void) {
    return RncSettings::AvailableLanguages();
}

// rnc: the loader could not check the game's language code: only the languages it ships with, each
// with the game's own voices.
extern "C" void rnc_languages_limit(unsigned game_languages) {
    RncSettings::SetAvailableLanguages(RncSettings::AvailableLanguages() & game_languages);
    RncSettings::FixVoices();
}

// rnc: the game's voice id to play instead of its own pairing, 0 for that (runtime_language.c).
extern "C" int rnc_voice_language(void) {
    return RncSettings::VoiceOverride();
}

extern "C" int rnc_skip_opening(void) {
    return RncSettings::Get().skip_opening ? 1 : 0;
}

// rnc: settings.ini frame_rate (RNC_FRAME_RATE), 30 to 240.
extern "C" int rnc_frame_rate(void) {
    return RncSettings::Get().frame_rate;
}

extern "C" int rnc_render_4k(void) {
    return RncSettings::Get().render_resolution == RncSettings::Render4k;
}


// rnc: the game's own graphics options for the loader (src/runtime_graphics.c, gpu/rnc_gpu.h).
extern "C" int rnc_graphics_setting(int option) {
    const auto& v = RncSettings::Get();
    switch (option) {
    case RNC_GFX_MOTION_BLUR: return v.motion_blur.load(std::memory_order_relaxed);
    case RNC_GFX_DEPTH_OF_FIELD: return v.depth_of_field.load(std::memory_order_relaxed);
    case RNC_GFX_FILM_GRAIN: return v.film_grain.load(std::memory_order_relaxed);
    case RNC_GFX_VIGNETTE: return v.vignette.load(std::memory_order_relaxed);
    case RNC_GFX_BLOOM: return v.bloom.load(std::memory_order_relaxed);
    case RNC_GFX_AMBIENT_OCCLUSION: return v.ambient_occlusion.load(std::memory_order_relaxed);
    case RNC_GFX_CONTRAST: return v.contrast.load(std::memory_order_relaxed);
    case RNC_GFX_FIELD_OF_VIEW: return v.field_of_view.load(std::memory_order_relaxed);
    case RNC_GFX_SHADOW_QUALITY:
        return RncSettings::ShadowSizes[std::clamp(v.shadow_quality, 0, RncSettings::ShadowQualityCount - 1)];
    default: return 0;
    }
}

// rnc: camera sensitivity for the loader (src/runtime_controls.c, gpu/rnc_gpu.h).
extern "C" int rnc_controls_setting(int option) {
    const auto& v = RncSettings::Get();
    switch (option) {
    case RNC_CTL_CAMERA: return v.camera_sensitivity.load(std::memory_order_relaxed);
    case RNC_CTL_CAMERA_VERTICAL: return v.camera_sensitivity_vertical.load(std::memory_order_relaxed);
    default: return 100;
    }
}
