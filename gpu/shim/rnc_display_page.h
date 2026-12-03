// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: the rows of the runner's two pages in the game's own Options menu: VIDEO OPTIONS (display
// settings) and GRAPHICS OPTIONS (the game's own graphics options, texture filtering, shadows), and
// its rows on the game's own pages (camera speed on CONTROL, LANGUAGE on GAME OPTIONS). The
// pages themselves are the game's movie rewritten by scripts/rnc_options_page.py, its calls are
// answered by src/runtime_display_page.c. A page shows what settings.ini says and writes each change
// to it at once, changed keys only (RncSettings::SaveKeys); live rows (fps_limit, vsync,
// display_mode, upscaler, anti_aliasing, sharpness, the post effects, AO, contrast, field of view)
// apply at once as well, the others at the next start. A key an environment variable sets is locked. A row whose option cannot
// work here (a graphics option whose code this game build lacks, sharpening without its pass) is
// not shown.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace RncDisplayPage {

/// The game's text for one of its own keys (UI_OPTIONS_ON ...), or "" when it has none.
using Localize = std::function<std::string(const char* key)>;

enum Row : int {
    FrameRate, FpsLimit, Vsync, WindowMode, Upscaler, UpscaleQuality, OutputResolution, Prebuild, Language, Brightness,
    Sharpness, Anisotropy, ShadowQuality, AmbientOcclusion, FieldOfView, MotionBlur, DepthOfField, Bloom, FilmGrain,
    Vignette, Contrast, CameraSensitivity, CameraVertical, AntiAliasing, VoiceLanguage,
    RowCount
};
/// The pages: VIDEO OPTIONS (the game's own empty category) and GRAPHICS OPTIONS (a category the
/// movie adds after it); the camera rows go on the game's own CONTROL page, before its RESET TO
/// DEFAULTS, and TEXT LANGUAGE and VOICE LANGUAGE on its GAME OPTIONS page, after DIFFICULTY (the
/// game sets that row by its index, 0). Page keys are the movie's category keys.
enum Page : int { VideoPage, GraphicsPage, ControlsPage, GameplayPage, PageCount };
inline constexpr const char* PageKeys[PageCount] = {"video", "graphics", "controls", "gameplay"};

/// The page a row is on.
Page PageOf(int row);
/// The rows the pages show, VIDEO's, GRAPHICS', CONTROL's then GAME OPTIONS', each in its page's
/// order (the menu's), without the rows that cannot work here. Fixed for the run once the game has started.
std::vector<int> Visible();
/// A page's title in the page's language; the game's own for its categories (UI_TITLE_SETTINGS_*).
std::string PageTitle(int page, const Localize& localize);
/// The option id a row has on the page (the game's own ids are 0-22 and 100-103): 200 + row; the
/// brightness row is the game's own BRIGHTNESS_ID 8, handled by the game and kept in its profile.
inline constexpr int FirstId = 200, BrightnessId = 8;

/// What a row shows. kind 'e': a list (choices, selected); 's': the game's brightness slider.
struct View {
    char kind = 'e';
    int id = 0;
    std::string label;
    std::vector<std::string> choices;
    int selected = 0;
    std::string info;   ///< the description under the list
    bool locked = false; ///< an environment variable sets the key: one choice, the value in effect
};

/// Whether an upscaler backend (RncUpscale::Backend) can start here: its files and the GPU.
using BackendCheck = std::function<bool(int backend)>;

/// Set once the GPU is known (vk_presenter.cpp); before it, only off, auto and FSR 3.1 are listed.
void SetBackendCheck(BackendCheck check);
/// An upscaler stopped running here (it failed while running): UPSCALER's choices are made again
/// the next time the page shows the row (its index for a choice is the one that Show gave).
void UpscalersChanged();

/// Row `row` as the page shows it. A row's choices are fixed the first time it is shown, for the
/// whole run, so the page's indices keep their meaning (UPSCALER QUALITY's labels follow the
/// upscaler, same values). The movie asks again after every change (rncRefresh): a lock or label
/// that another row's change moves shows on the same visit.
View Show(int row, const Localize& localize);

/// The page set row `row` to choice `index`: saved to settings.ini (and applied when the row is
/// live). 1 saved, 0 already so, -1 refused (locked, out of range, or the file not written).
int Choose(int row, int index);

/// Restart-only rows whose settings.ini value differs from the one this run started with.
int PendingRestart();

/// The page's language as a PS4 language id (its texts: English, French, Portuguese, Brazilian
/// Portuguese, Latin American Spanish, as the game's edition); -1, the default, the one the game is
/// told (RncSettings::SystemLanguage). For the tests; call Reset after it.
void SetLanguage(int id);

/// The restart alert's message, in the page's language, after the names of the rows waiting for the
/// next start ("FRAME RATE, UPSCALER QUALITY. Some of the changes ...").
std::string AlertText();

/// For the tests: whether a graphics option (RNC_GFX_*) runs in this game build, and whether the
/// sharpening pass does; nullptr (the default) asks the loader and RncSharpen. Call Reset after it.
using Available = std::function<bool(int option)>;
void SetAvailable(Available graphics, Available sharpen);
/// For the tests: whether a camera option (RNC_CTL_*) runs in this game build; nullptr asks the loader.
void SetControlsAvailable(Available controls);

/// For the tests: forgets the fixed choices.
void Reset();

} // namespace RncDisplayPage
