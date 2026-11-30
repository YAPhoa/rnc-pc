// SPDX-License-Identifier: GPL-2.0-or-later
// User settings, read once at start from settings.ini (RNC_CONFIG overrides the path) and then
// from environment variables, which win. One "key=value" per line, '#' starts a comment.
#pragma once

#include <atomic>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rnc_graphics.h"
#include "rnc_upscaler_math.h"

namespace RncSettings {

/// Speaker layout the game's 7.1 audio is mixed down to (src/runtime_audio.c): the playback
/// device's own, stereo, 5.1 or 7.1. settings.ini and RNC_AUDIO_CHANNELS name them as below.
enum AudioChannels : int { AudioChannelsAuto = 0, AudioStereo, Audio51, Audio71, AudioChannelsCount };
inline constexpr std::string_view AudioChannelKeys[AudioChannelsCount] = {"auto", "stereo", "5.1", "7.1"};
/// A layout key (also "2.0", "6" and "8"); anything else is automatic.
inline int ParseAudioChannels(std::string_view value) {
    for (int c = 0; c < AudioChannelsCount; ++c) {
        if (value == AudioChannelKeys[c]) return c;
    }
    if (value == "2.0" || value == "2") return AudioStereo;
    if (value == "6") return Audio51;
    if (value == "8") return Audio71;
    return AudioChannelsAuto;
}
inline constexpr int MasterVolumeMin = 0, MasterVolumeMax = 200, MasterVolumeDefault = 100;
/// Button icon set the game's prompts show (key button_icons): the device last used (auto), the
/// game's own PS4 icons, or the glyphs from assets/prompts (src/runtime_prompts.c).
enum ButtonIcons : int { ButtonIconsAuto = 0, ButtonIconsPs4, ButtonIconsXbox, ButtonIconsKeyboard, ButtonIconsCount };
inline constexpr std::string_view ButtonIconKeys[ButtonIconsCount] = {"auto", "ps4", "xbox", "keyboard"};
/// rnc: the system language the game is told (key language, RNC_LANGUAGE): auto (the computer's
/// language, LanguageFromLocale), one of LanguageKeys, or a PS4 language id 0-22. The game turns it
/// into one of its own languages (GameLanguage) and plays that language's voices, or the ones it
/// falls back to (English for British English). The runner tells only a language this copy has,
/// text and voices (gpu/shim/rnc_languages.cpp, SetAvailableLanguages), else the nearest one it has
/// (ResolveLanguage), English at last. The North American edition has English, British English,
/// French, Portuguese, Brazilian Portuguese and Latin American Spanish, and Korean, Simplified and
/// Traditional Chinese (text only: the game plays English voices for them).
inline constexpr int LanguageCount = 23; ///< auto, then each language the runner can offer, in the page's order
inline constexpr std::string_view LanguageKeys[LanguageCount] = {
    "auto", "en", "en-gb", "fr", "pt", "pt-br", "es-la", "da", "de", "es", "fi", "it", "nl", "no", "pl", "sv", "tr",
    "ru", "ja", "ko", "zh-hans", "zh-hant", "ar"};
/// The PS4 language id of each (SCE_SYSTEM_PARAM_LANG_*); auto has none.
inline constexpr int LanguageIds[LanguageCount] = {-1, 1,  18, 2, 7,  17, 20, 14, 4, 3, 12, 5,
                                                   6,  15, 16, 13, 19, 8, 0,  9,  11, 10, 21};
/// The PS4 language id for a locale name ("fr_CA.UTF-8", "pt-BR", "es"), English for one the PS4
/// lacks; whether this copy has it is ResolveLanguage's question.
int LanguageFromLocale(std::string_view locale);
/// The game's own language id (1 English ... 21 Latin American Spanish, 1.00 table 0x39e9c30) for a
/// PS4 language id, as the game maps them (1.00 0x2c8ec40, 1.09 0x29a2ab0); English above 22.
int GameLanguage(int ps4);
/// The game's languages (bit = its id) its North American edition lets through (1.00 0x338b2e, 1.09
/// 0x31bf8e): English, French, Portuguese, Brazilian Portuguese, Latin American Spanish.
inline constexpr unsigned ShippedLanguages = 0x242042;
/// The game's languages (bit = its id) this copy has the text of: gpu/shim/rnc_languages.cpp's
/// detection at start; ShippedLanguages until then, or when it cannot tell.
void SetAvailableLanguages(unsigned game_languages);
/// rnc: the voices the game plays (key voice_language, RNC_VOICE_LANGUAGE): auto (the ones the game
/// pairs with the text language, GameVoice, else that language's other variety, else English), or
/// one of VoiceKeys when this copy has its archives. The text language's subtitles keep their own
/// timings: under other voices a line may show a little early or late.
inline constexpr int VoiceCount = 19; ///< auto, then each voice language, in the page's order
inline constexpr std::string_view VoiceKeys[VoiceCount] = {
    "auto", "en", "fr", "pt", "pt-br", "es-la", "da", "de", "es", "fi", "it", "nl", "no", "pl", "sv", "tr", "ru", "ja", "ar"};
/// The game's voice id of each (its language ids, as its voice archives a00sNNN.xx are named; es-la
/// is mx's, 17); auto has none.
inline constexpr int VoiceIds[VoiceCount] = {-1, 1, 6, 13, 18, 17, 3, 7, 15, 5, 8, 4, 11, 12, 16, 20, 14, 9, 19};
/// The voices the game plays for its language `game` (1.00 0x2c8a9f0, 1.09 0x2899610): its own, but
/// English for gb and kr, mx for la; past the table (cs, ct) English.
int GameVoice(int game);
/// The voices (bit = the game's voice id) the North American edition has: us fr pt mx br.
inline constexpr unsigned ShippedVoices = 1u << 1 | 1u << 6 | 1u << 13 | 1u << 17 | 1u << 18;
/// The voices this copy has every archive of (rnc_languages.cpp's detection); ShippedVoices until
/// then. FixVoices: the loader could not reach the game's voice choice, so the game's own pairing
/// it is (VoiceLanguage follows it, the row offers automatic only).
void SetAvailableVoices(unsigned voices);
unsigned AvailableVoices();
void FixVoices();
/// The game's voice id for voice_language `asked` (-1 auto) and PS4 language `ps4` (the text's): the
/// asked one when this copy has it, else the game's pairing, else its other variety, else English;
/// the pairing whatever was asked after FixVoices.
int ResolveVoice(int asked, int ps4);
/// The game's voice id this start plays: ResolveVoice of settings.ini's, resolved once.
int VoiceLanguage();
/// VoiceLanguage when it is not the game's own pairing for the text language, else 0.
int VoiceOverride();
unsigned AvailableLanguages();
/// The PS4 language id to tell the game for `ps4`: itself when this copy has its language, else the
/// same language's other variety it has (Spain's and Latin American Spanish, Portugal's and
/// Brazilian Portuguese, British and American English), else English.
int ResolveLanguage(int ps4);
/// Size the game renders at (key render_resolution): the PS4's 1080p, or the PS4 Pro's 2160p
/// (PS4 Pro mode and a 3840x2160 video out, probe.c mount_boot_config_4k).
enum RenderResolution : int { Render1080p = 0, Render4k };
/// rnc: the game's own graphics options (src/runtime_graphics.c writes them into the game).
/// Every default is the PS4 game's look.
/// Contrast (key contrast): the tone curve. standard leaves each level's own (the game's Provia,
/// its "standard" curve, wherever this was looked at); high forces Velvia, low Astia, everywhere.
enum Contrast : int { ContrastStandard = 0, ContrastHigh, ContrastLow, ContrastCount };
inline constexpr std::string_view ContrastKeys[ContrastCount] = {"standard", "high", "low"};
/// Shadow quality (key shadow_quality): the largest shadow map the game's one 8192x4096 shadow
/// atlas hands out. ps4 is the game's 1792; 4096 crashes (the atlas runs out), so 2048 is the most.
enum ShadowQuality : int { ShadowLow = 0, ShadowPs4, ShadowHigh, ShadowQualityCount };
inline constexpr std::string_view ShadowQualityKeys[ShadowQualityCount] = {"low", "ps4", "high"};
inline constexpr int ShadowSizes[ShadowQualityCount] = {1024, 1792, 2048};
/// Field of view (key field_of_view) in percent of the game's own, which scales every camera's.
inline constexpr int FieldOfViewMin = 80, FieldOfViewMax = 140, FieldOfViewDefault = 100;
/// rnc: camera sensitivity (keys camera_sensitivity, camera_sensitivity_vertical) in percent.
inline constexpr int CameraSensitivityMin = 25, CameraSensitivityMax = 300, CameraSensitivityDefault = 100;

struct Values {
    /// RncGraphics::DisplayMode (key display_mode: windowed, borderless, fullscreen);
    /// borderless by default, so the picture is scaled to the desktop resolution.
    std::atomic<int> display_mode{RncGraphics::Borderless};
    std::atomic<bool> vsync{true};
    /// With VSync off: present at once, tearing allowed (Vulkan Immediate), instead of the newest
    /// frame at each refresh (Mailbox, which some drivers hold to twice the refresh rate).
    std::atomic<bool> tearing{false};
    /// SDL display index the window opens on, -1 the primary (key monitor, RNC_MONITOR).
    std::atomic<int> monitor{-1};
    /// Resolution (key window, "1920x1080"): the window's size when windowed, the screen mode in
    /// exclusive fullscreen; borderless uses the desktop's.
    std::atomic<int> window_width{1920}, window_height{1080};
    /// Present rate limit, 0 paced by the vblank, FpsUnlimited none (RncGraphics::FpsLimits).
    std::atomic<int> fps_limit{0};
    std::atomic<bool> async_shaders{true};
    /// GPU frames a draw may be skipped while its shader or pipeline compiles asynchronously; then
    /// the GPU thread waits for it. 0 always waits; -1 is the earlier behaviour: skipped until the
    /// compile finishes, one permutation per program at a time, failed builds not retried
    /// (key async_shaders_skip_frames).
    std::atomic<int> async_shaders_skip_frames{1};
    /// With async_shaders: compute shaders and pipelines build on the workers as well, their
    /// dispatches skipped within the same budget (key async_compute; vk_pipeline_cache.cpp
    /// GetComputePipeline has what a skipped dispatch may leave stale).
    std::atomic<bool> async_compute{false}; // rnc: off: with an empty cache the first level load hangs (a skipped dispatch the game waits on)
    /// rnc: first start of a shader cache: the shaders of the shipped pipeline list
    /// (assets/pipelines) are built from the player's dump before the game starts, with a progress
    /// bar, and a level's own section while its loading screen is up (key prebuild_shaders;
    /// video_core/renderer_vulkan/rnc_prebuild.cpp, src/runtime_levels.c). Read once.
    bool prebuild_shaders = true;
    std::atomic<int> frames_queued{1};
    /// RncGraphics::Anisotropies; the samplers read it once.
    int anisotropy = 0;
    /// Controller vibration strength in percent of the game's own; 0 turns it off, default 50
    /// (the full strength is strong on most pads) (runtime_pad.c).
    std::atomic<int> vibration{50};
    /// rnc: the mouse moves the right stick (camera) while the window has it (window.cpp,
    /// runtime_pad.c mouse_look); sensitivity in percent of the default speed.
    std::atomic<int> mouse_look{1};
    std::atomic<int> mouse_sensitivity{100};
    /// rnc: the held mouse points in the weapon wheel and its scroll wheel turns the page
    /// (runtime_pad.c wheel_mouse). Not in the README's table: only for turning it off.
    std::atomic<int> mouse_weapon_wheel{1};
    /// rnc: the camera's turn speed with the right stick (and the mouse, which moves it) in percent
    /// of the game's own, and its up/down speed in percent of that. Live: the loader scales the
    /// game's turn rates (src/runtime_controls.c).
    std::atomic<int> camera_sensitivity{CameraSensitivityDefault}, camera_sensitivity_vertical{CameraSensitivityDefault};
    /// Button remapping for the gamepad and the keyboard/mouse (runtime_pad.c apply_button_map);
    /// set before the guest starts, read once at its first pad sample.
    std::string pad_map, key_map;
    /// Dialog confirmation button: 0 Cross confirms, Circle cancels; 1 the other way round.
    std::atomic<int> menu_confirm_swap{0};
    /// Start at the main menu without the opening (rnc_skip_opening, src/runtime_skip_opening.c);
    /// read once, before the game starts.
    std::atomic<bool> skip_opening{false};
    /// rnc: the game's frame rate, 30 (its own cap) to 240 (src/runtime_frame_rate.c); read once,
    /// before the game starts.
    int frame_rate = 30;
    /// Master volume of the game's audio in percent, 0 to 200: above 100 boosts the mix behind a
    /// soft limiter (src/runtime_audio.c).
    std::atomic<int> master_volume{MasterVolumeDefault};
    /// Speaker layout of the game's audio (AudioChannels), read when the game opens its ports.
    std::atomic<int> audio_channels{AudioChannelsAuto};
    /// ButtonIcons; read once, before the game loads its UI.
    int button_icons = ButtonIconsAuto;
    /// rnc: PS4 language id 0-22, or -1 for auto (SystemLanguage); read once, before the game starts.
    int language = -1;
    /// rnc: the game's voice id (VoiceIds), or -1 for auto (VoiceLanguage); read once, before the game starts.
    int voice_language = -1;
    /// RenderResolution; read once, before the game starts.
    int render_resolution = Render1080p; /* rnc: 1.00 has no Pro mode */
    /// rnc: the game's own post effects and quality options (keys motion_blur, depth_of_field,
    /// film_grain, vignette, bloom, ambient_occlusion: 1 on, the game's own, or 0 off; contrast;
    /// field_of_view in percent). Live: the loader writes them into the game on rnc_graphics_apply
    /// and keeps them there each frame (src/runtime_graphics.c).
    std::atomic<bool> motion_blur{true}, depth_of_field{true}, film_grain{true}, vignette{true}, bloom{true},
        ambient_occlusion{true};
    std::atomic<int> contrast{ContrastStandard};
    std::atomic<int> field_of_view{FieldOfViewDefault};
    /// rnc: ShadowQuality; read once, before the game starts.
    int shadow_quality = ShadowPs4;
    /// rnc: temporal upscaler (key upscaler, RncUpscale::Backend): off by default;
    /// a backend that cannot start falls back to FSR 3.1. Live: the renderer switches backends at the
    /// next frame (RncUpscaler::Switch), at the render size this start gave the game.
    std::atomic<int> upscaler{RncUpscale::Off};
    /// Output over render size per axis (key upscale_quality: quality, balanced, performance,
    /// ultra_performance, native, or a render scale such as 0.67 or 67%). Read once: the game sizes
    /// its render targets at start (RncUpscale::StartRenderSize).
    float upscale_ratio = RncUpscale::QualityRatio;
    /// rnc: RncGraphics::OutputResolution (key output_resolution): the size of the game's display
    /// buffers; read once. output_width/height: what it resolved to (ResolveOutput), 1920x1080 until
    /// then and whenever the game's code cannot take more.
    int output_resolution = RncGraphics::Output1080p;
    int output_custom_width = 0, output_custom_height = 0; ///< RncGraphics::OutputCustom's size
    int output_width = 1920, output_height = 1080;
    /// rnc: the game's own anti-aliasing (key anti_aliasing, RncUpscale::AntiAliasing): game (1.00
    /// SMAA, 1.09 temporal AA) or off (1.00 only: RncUpscale::AaCanTurnOff). Live: read per dispatch;
    /// an upscaler that runs anti-aliases instead.
    std::atomic<int> anti_aliasing{RncUpscale::AaGame};
    /// rnc: output sharpening 0 (off) to 10 (key sharpness, RncUpscale::ParseSharpness): AMD's RCAS,
    /// through the FSR backend or the runner's own pass (gpu/shim/rnc_sharpen.h). Live: read per frame.
    std::atomic<int> sharpness{RncUpscale::SharpnessDefault};
};

Values& Get();

/// Reads the file, then the environment overrides. Called once at start. When the save folder has
/// no settings.ini yet (Path()), the default file is copied there, so it holds one to edit.
void Load();

/// rnc: the text of a settings.ini with `keys` set: each "key=value" line of those keys gets the
/// new value (a repeated key too, since Load takes its last line), every other line (comments,
/// other keys) stays as it is, keys it lacks are appended; LF line endings. Pure, for SaveKeys and
/// the tests.
std::string RewriteIni(std::string_view text, const std::vector<std::pair<std::string, std::string>>& keys);

/// rnc: writes `keys` into the save folder's settings.ini (the file Load names; from the default
/// file's text until it exists) through RewriteIni: a temporary file beside it, then a rename over
/// it. They become the file's values (FileValue). false when the file cannot be written.
bool SaveKeys(const std::vector<std::pair<std::string, std::string>>& keys);

/// rnc: the value settings.ini gave `key` at start, or the last one SaveKeys wrote; *present false
/// when the file has no such key (the built-in default applies). Environment overrides are not in it.
std::string FileValue(const std::string& key, bool* present = nullptr);

/// rnc: the environment variable that set `key` at this start (it wins over settings.ini), or nullptr.
const char* OverriddenBy(const std::string& key);

/// rnc: the PS4 language id the game is told: the language key, else the computer's language,
/// as ResolveLanguage gives it. Fixed on the first call (after the detection).
int SystemLanguage();

/// rnc: parses `value` for `key` into `v` as a settings.ini line would.
void Parse(Values& v, const std::string& key, const std::string& value);

/// Sets output_width/height from output_resolution: `supported` = the game's code takes display
/// sizes above 1080p (src/runtime_render_size.c), the monitor's size in pixels for auto (0 unknown).
/// Called once the window is open, before the presenter starts.
void ResolveOutput(bool supported, int monitor_width, int monitor_height);

} // namespace RncSettings
