// SPDX-License-Identifier: GPL-2.0-or-later
// rnc-pc-setup (Linux): sets up the release folder it sits in (tools/package.py) from the player's
// Ratchet & Clank (CUSA01047) dump, and its game update when there is one, so the game starts
// from rnc-pc or its menu entry.
//
// With no arguments it opens a window like the Windows setup's (main.cpp): the game folder (the dump),
// its game update (found next to it when the box is empty), the save folder, an optional extra DLC
// folder, whether to skip the logos and the opening movie (settings.ini skip_opening), Play Game,
// Install and Exit; after an install it offers a menu entry. The window is Dear ImGui on SDL3 (its
// renderer and folder picker); with no display it asks in the terminal instead. Run it again to change
// a folder, or after unpacking a newer release over the folder.
// With arguments it installs from the command line:
//
//     rnc-pc-setup --game <dump or eboot.bin> [--save <folder>] [--copy-saves]
//                       [--update <folder>|--no-update] [--dlc <folder>|--no-dlc]
//                       [--skip-opening|--play-opening]
//                       [--shortcut <folder>|desktop|menu]

#include "setup.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>
#include <imgui_stdlib.h>
#include <strings.h>
#include <unistd.h>

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

// DejaVu Sans (gpu/third_party/fonts, Bitstream Vera license), the game overlay's font: every
// letter a path can hold, with no font of the system's needed.
asm(".section .rodata\n"
    ".balign 16\n"
    ".hidden rnc_setup_font\n"
    ".global rnc_setup_font\n"
    "rnc_setup_font:\n"
    ".incbin \"" RNC_FONT_PATH "\"\n"
    ".hidden rnc_setup_font_end\n"
    ".global rnc_setup_font_end\n"
    "rnc_setup_font_end:\n"
    ".previous\n");
extern "C" const unsigned char rnc_setup_font[], rnc_setup_font_end[];

namespace {

constexpr char kTitle[] = "rnc-pc setup";

// The old save folder to copy from when the save folder changes and only the old one has saves.
std::optional<fs::path> saves_to_move(const fs::path& root, const fs::path& save) {
    auto old = setup::remembered_paths(root);
    if (!old || setup::same_path(old->save, save) || !setup::has_saves(old->save) || setup::has_saves(save))
        return std::nullopt;
    return old->save;
}

void out(const std::wstring& s) {
    std::cout << setup::narrow(s) << std::endl;
}

void err(const std::wstring& s) {
    std::cerr << setup::narrow(s) << std::endl;
}

// A folder as typed: without the spaces and quotes around it, ~/ as the home folder.
std::wstring typed_path(std::wstring value) {
    size_t a = value.find_first_not_of(L" \t'\""), b = value.find_last_not_of(L" \t'\"");
    value = a == std::wstring::npos ? L"" : value.substr(a, b - a + 1);
    if (value == L"~" || value.rfind(L"~/", 0) == 0)
        if (const char* home = std::getenv("HOME"))
            value = setup::widen(home) + value.substr(1);
    return value;
}

// --- command line -------------------------------------------------------------------------------

constexpr wchar_t kUsage[] =
    L"usage: rnc-pc-setup --game <dump or eboot.bin> [--save <folder>] [--copy-saves]\n"
    L"                         [--update <folder>|--no-update] [--dlc <folder>|--no-dlc]\n"
    L"                         [--skip-opening|--play-opening]\n"
    L"                         [--shortcut <folder>|desktop|menu]\n"
    L"  --game        the decrypted game dump (eboot.bin, sce_module, sce_sys, asset_archive), the\n"
    L"                game's 1.00; only ever read\n"
    L"  --update      the game update (patch) over it, e.g. 1.09 (default: the one paths.ini names,\n"
    L"                else <game>-patch or <game>-UPDATE next to it); --no-update plays the dump alone\n"
    L"  --save        where your saves go (default: the one paths.ini names, else save/ here)\n"
    L"  --copy-saves  when --save changes, copy the saves from the old save folder\n"
    L"  --dlc         one more folder of DLC to read, e.g. shadPS4's addcont (default: the one\n"
    L"                paths.ini names); --no-dlc reads only the save folder's addcont\n"
    L"  --skip-opening, --play-opening\n"
    L"                start at the main menu without the start-up notices, logos and title\n"
    L"                screen, or play them again\n"
    L"                (settings.ini skip_opening; default: leave it as it is)\n"
    L"  --shortcut    also write the game's desktop entry into this folder, onto the Desktop or into\n"
    L"                the application menu\n"
    L"Sets up the folder this program is in. With no arguments, opens the setup window.";

fs::path shortcut_folder(const std::wstring& where) {
    if (where == L"desktop")
        return setup::desktop_folder();
    if (where == L"menu")
        return setup::applications_folder();
    return setup::path_of(where);
}

int run_cli(const std::vector<std::wstring>& args) {
    std::wstring game, save, shortcut, dlc, update;
    bool copy_saves = false, no_dlc = false, no_update = false;
    std::optional<bool> skip_opening;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& a = args[i];
        std::wstring* value = a == L"--game"       ? &game
                              : a == L"--save"     ? &save
                              : a == L"--shortcut" ? &shortcut
                              : a == L"--dlc"      ? &dlc
                              : a == L"--update"   ? &update
                                                   : nullptr;
        if (value && i + 1 < args.size()) {
            *value = args[++i];
        } else if (a == L"--copy-saves") {
            copy_saves = true;
        } else if (a == L"--skip-opening" || a == L"--play-opening") {
            skip_opening = a == L"--skip-opening";
        } else if (a == L"--no-dlc") {
            no_dlc = true;
        } else if (a == L"--no-update") {
            no_update = true;
        } else {
            err(a == L"--help" || a == L"-h" ? kUsage : std::wstring(kUsage) + L"\n\nunexpected: " + a);
            return 2;
        }
    }
    if (game.empty()) {
        err(std::wstring(kUsage) + L"\n\n--game is required");
        return 2;
    }
    try {
        setup::Options opt;
        opt.root = setup::exe_folder();
        opt.game = setup::path_of(game);
        auto old = setup::remembered_paths(opt.root);
        opt.save = !save.empty() ? setup::path_of(save) : old ? old->save : setup::default_save();
        opt.dlc = no_dlc ? fs::path() : !dlc.empty() ? setup::path_of(dlc) : old ? old->dlc : fs::path();
        // The update: as asked, else the one paths.ini names for this same game, else next to it.
        if (no_update)
            opt.update = fs::path();
        else if (!update.empty())
            opt.update = setup::path_of(update);
        else if (old && !old->update.empty() && setup::same_path(old->game, setup::game_folder(opt.game)))
            opt.update = old->update;
        if (copy_saves)
            opt.copy_saves_from = saves_to_move(opt.root, opt.save);
        opt.skip_opening = skip_opening;
        fs::path exe = setup::install(opt, out);
        if (!shortcut.empty()) {
            fs::path entry = shortcut_folder(shortcut) / setup::kShortcutName;
            setup::create_shortcut(exe, entry);
            out(L"shortcut " + setup::text(entry));
        }
        out(L"\nDone. Run " + setup::text(exe));
        return 0;
    } catch (const setup::Error& e) {
        err(e.message);
        return 1;
    }
}

// --- window -------------------------------------------------------------------------------------

// A question over the window, as the Windows setup's message boxes: Enter picks the first answer,
// Escape the last.
struct Question {
    std::string text;
    std::vector<std::string> answers;
    std::function<void(int)> answered; // the index picked
};

// The folder picker's answer: the box it is for, the folder (empty when cancelled), its error.
struct Pick {
    std::string* box = nullptr;
    SDL_PropertiesID props = 0;
    bool done = false;
    std::string folder, error;
};

struct Ui {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    Uint32 wake = 0; // the event the install thread and the folder picker send
    float scale = 1;
    fs::path root;
    std::string game, update, save, dlc;
    bool skip_opening = false;
    std::vector<std::string> log;
    bool scroll_log = false;
    bool busy = false;  // installing: everything but the log waits
    bool ready = false; // set up for this release: Play Game
    bool quit = false, play = false, focus_game = true;
    std::deque<Question> questions;
    // The last install's game folder and the update box's text for it, and the game box as last
    // seen: a new game folder clears an update box still holding the old game's update.
    fs::path last_game;
    std::string last_update, game_seen;

    std::optional<Pick> pick; // while the folder picker is open

    // Filled by the install thread.
    std::mutex mutex;
    std::vector<std::string> incoming;
    std::optional<std::pair<bool, std::wstring>> finished; // ok, and the game's path or the error
};
Ui ui;

void wake() {
    SDL_Event e = {};
    e.type = ui.wake;
    SDL_PushEvent(&e);
}

void ask(std::string text, std::vector<std::string> answers, std::function<void(int)> answered = nullptr) {
    ui.questions.push_back({std::move(text), std::move(answers), std::move(answered)});
}

void tell(const std::wstring& message) {
    ask(setup::narrow(message), {"OK"});
}

void append_log(std::string line) {
    ui.log.push_back(std::move(line));
    ui.scroll_log = true;
}

// The shell's folder picker (xdg-desktop-portal, else zenity or kdialog), starting in the folder the
// box names when it exists. The answer comes back to the event loop (take_pick).
void browse(std::string& box, const char* title) {
    if (ui.pick)
        return;
    ui.pick.emplace();
    ui.pick->box = &box;
    SDL_PropertiesID props = ui.pick->props = SDL_CreateProperties();
    SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, ui.window);
    SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, title);
    std::wstring current = typed_path(setup::widen(box));
    std::error_code ec;
    fs::path start = current.empty() ? fs::path() : setup::game_folder(setup::path_of(current));
    if (!start.empty() && fs::is_directory(start, ec))
        SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_LOCATION_STRING, start.c_str());
    // The callback may run on another thread.
    auto picked = [](void*, const char* const* files, int) {
        {
            std::lock_guard lock(ui.mutex);
            if (!files)
                ui.pick->error = SDL_GetError();
            else if (files[0])
                ui.pick->folder = files[0];
            ui.pick->done = true;
        }
        wake();
    };
    SDL_ShowFileDialogWithProperties(SDL_FILEDIALOG_OPENFOLDER, picked, nullptr, props);
}

void take_pick() {
    std::optional<Pick> pick;
    {
        std::lock_guard lock(ui.mutex);
        if (!ui.pick || !ui.pick->done)
            return;
        pick.swap(ui.pick);
    }
    SDL_DestroyProperties(pick->props);
    if (!pick->error.empty())
        tell(L"Couldn't open the folder picker (" + setup::widen(pick->error) +
             L").\n\nEnter or paste the folder path directly into the text box instead.");
    else if (!pick->folder.empty())
        *pick->box = pick->folder;
}

void install(const setup::Options& opt) {
    ui.log.clear();
    ui.busy = true;
    std::thread([opt] {
        auto log = [](const std::wstring& line) {
            {
                std::lock_guard lock(ui.mutex);
                ui.incoming.push_back(setup::narrow(line));
            }
            wake();
        };
        std::pair<bool, std::wstring> result;
        try {
            result = {true, setup::text(setup::install(opt, log))};
        } catch (const setup::Error& e) {
            result = {false, e.message};
        }
        {
            std::lock_guard lock(ui.mutex);
            ui.finished = result;
        }
        wake();
    }).detach();
}

void start_install() {
    if (ui.busy || ui.pick)
        return;
    std::wstring game = typed_path(setup::widen(ui.game)), save = typed_path(setup::widen(ui.save)),
                 dlc = typed_path(setup::widen(ui.dlc)), update = typed_path(setup::widen(ui.update));
    if (game.empty()) {
        tell(L"Please select your game folder (the decrypted PS4 dump).");
        return;
    }
    if (save.empty()) {
        tell(L"Please select a save folder.");
        return;
    }
    setup::Options opt;
    opt.root = ui.root;
    opt.game = setup::path_of(game);
    opt.save = setup::path_of(save);
    opt.dlc = dlc.empty() ? fs::path() : setup::path_of(dlc);
    // Empty: the update next to the game folder, if there is one; "none": the dump alone.
    if (!update.empty())
        opt.update = strcasecmp(setup::narrow(update).c_str(), "none") ? setup::path_of(update) : fs::path();
    opt.skip_opening = ui.skip_opening;
    try {
        if (auto old = saves_to_move(opt.root, opt.save)) {
            ask("Existing saves were found in your previous save folder. Copy them to the new folder?\n\nFrom: " + setup::narrow(setup::text(*old)) +
                    "\nTo: " + setup::narrow(save),
                {"Copy", "Skip", "Cancel"}, [opt, old](int answer) mutable {
                    if (answer == 2)
                        return;
                    if (answer == 0)
                        opt.copy_saves_from = old;
                    install(opt);
                });
            return;
        }
    } catch (const setup::Error& e) {
        tell(e.message);
        return;
    }
    install(opt);
}

void take_install() {
    std::optional<std::pair<bool, std::wstring>> finished;
    {
        std::lock_guard lock(ui.mutex);
        for (std::string& line : ui.incoming)
            append_log(std::move(line));
        ui.incoming.clear();
        finished.swap(ui.finished);
    }
    if (!finished)
        return;
    ui.busy = false;
    ui.ready = setup::ready(ui.root);
    if (!finished->first) {
        append_log("Installation failed.");
        tell(finished->second);
        return;
    }
    append_log("Installation complete. Click Play Game to launch.");
    fs::path exe = setup::path_of(finished->second);
    ask("Installation complete!\n\nAdd rnc-pc to your application menu?", {"Yes", "No"}, [exe](int answer) {
        if (answer != 0)
            return;
        try {
            fs::path entry = setup::applications_folder() / setup::kShortcutName;
            setup::create_shortcut(exe, entry);
            append_log("Added menu entry: " + setup::narrow(setup::text(entry)));
        } catch (const setup::Error& e) {
            tell(e.message);
        }
    });
}

// A folder box: its label, the path, Browse... at its right.
void folder_row(const char* label, std::string& box, const char* id, const char* title, float button,
                bool first = false) {
    ImGui::TextWrapped("%s", label);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - button - ImGui::GetStyle().ItemSpacing.x);
    if (first && ui.focus_game) { // the box a new window starts in
        ImGui::SetKeyboardFocusHere();
        ui.focus_game = false;
    }
    if (ImGui::InputText(id, &box, ImGuiInputTextFlags_EnterReturnsTrue)) // Enter installs, as on Windows
        start_install();
    ImGui::SameLine();
    ImGui::PushID(id);
    if (ImGui::Button("Browse...", ImVec2(button, 0)))
        browse(box, title);
    ImGui::PopID();
    ImGui::Dummy(ImVec2(0, 2 * ui.scale));
}

void show_question() {
    if (ui.questions.empty())
        return;
    if (!ImGui::IsPopupOpen(kTitle))
        ImGui::OpenPopup(kTitle);
    const ImGuiViewport* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(320 * ui.scale, 0), ImVec2(view->WorkSize.x - 40 * ui.scale, FLT_MAX));
    int picked = -1;
    if (ImGui::BeginPopupModal(kTitle, nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar)) {
        const Question& q = ui.questions.front();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 440 * ui.scale);
        ImGui::TextUnformatted(q.text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0, 8 * ui.scale));
        const float button = 90 * ui.scale, gap = ImGui::GetStyle().ItemSpacing.x;
        const float row = q.answers.size() * button + (q.answers.size() - 1) * gap;
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowContentRegionMax().x - row));
        for (size_t i = 0; i < q.answers.size(); ++i) {
            if (i)
                ImGui::SameLine();
            float width = std::max(button, ImGui::CalcTextSize(q.answers[i].c_str()).x + 2 * ImGui::GetStyle().FramePadding.x);
            if (ImGui::Button(q.answers[i].c_str(), ImVec2(width, 0)))
                picked = static_cast<int>(i);
        }
        // Not on the frame it appears: the Enter that started the install would answer it unseen.
        if (ImGui::IsWindowAppearing()) {
        } else if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) {
            picked = 0;
        } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            picked = static_cast<int>(q.answers.size()) - 1;
        }
        if (picked >= 0)
            ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (picked >= 0) {
        Question q = std::move(ui.questions.front());
        ui.questions.pop_front();
        if (q.answered)
            q.answered(picked);
    }
}

void frame() {
    const ImGuiViewport* view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(view->WorkPos);
    ImGui::SetNextWindowSize(view->WorkSize);
    ImGui::Begin("##setup", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    const float button = 90 * ui.scale;
    const ImGuiStyle& style = ImGui::GetStyle();
    // A box being edited as the frame starts: Escape then undoes the typing, it doesn't close the setup.
    const bool editing = ImGui::IsAnyItemActive();
    // Not while installing, nor while the folder picker is open (its answer comes back to `ui`).
    const bool can_quit = !ui.busy && !ui.pick;

    ImGui::BeginDisabled(ui.busy || ui.pick.has_value());
    folder_row("Game folder (decrypted PS4 dump):", ui.game, "##game", "Select game dump folder (containing eboot.bin)",
               button, true);
    folder_row("Update folder (optional — blank auto-detects, or type \"none\" for 1.00):", ui.update, "##update",
               "Select update folder (patch containing eboot.bin)", button);
    folder_row("Save folder:", ui.save, "##save", "Select save folder", button);
    folder_row("Extra DLC folder (optional, e.g. shadPS4 addcont):", ui.dlc, "##dlc",
               "Select extra DLC folder (e.g. addcont)", button);
    ImGui::Checkbox("Skip intro logos and opening movie", &ui.skip_opening);
    ImGui::EndDisabled();
    if (ui.game != ui.game_seen) {
        ui.game_seen = ui.game;
        std::wstring game = typed_path(setup::widen(ui.game));
        if (!ui.update.empty() && ui.update == ui.last_update &&
            !(!game.empty() && setup::same_path(setup::path_of(game), ui.last_game)))
            ui.update.clear(); // empty: the new game's own update, next to it
    }

    // The log, as a read-only text box.
    const float buttons_row = ImGui::GetFrameHeight() + style.ItemSpacing.y + 6 * ui.scale;
    ImGui::BeginChild("##log", ImVec2(0, ImGui::GetContentRegionAvail().y - buttons_row), ImGuiChildFlags_Borders);
    for (const std::string& line : ui.log)
        ImGui::TextWrapped("%s", line.c_str());
    if (ui.scroll_log) {
        ImGui::SetScrollHereY(1.0f);
        ui.scroll_log = false;
    }
    ImGui::EndChild();

    ImGui::Dummy(ImVec2(0, 2 * ui.scale));
    ImGui::SetCursorPosX(ImGui::GetWindowContentRegionMax().x - 3 * button - 2 * style.ItemSpacing.x);
    ImGui::BeginDisabled(ui.busy || ui.pick.has_value() || !ui.ready);
    if (ImGui::Button("Play Game", ImVec2(button, 0)))
        ui.play = ui.quit = true;
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(ui.busy || ui.pick.has_value());
    if (ImGui::Button("Install", ImVec2(button, 0)))
        start_install();
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!can_quit);
    if (ImGui::Button("Exit", ImVec2(button, 0)) ||
        (ui.questions.empty() && !editing && !ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
        ui.quit = can_quit;
    ImGui::EndDisabled();

    show_question();
    ImGui::End();
}

// Light, square controls, as the Windows setup's.
void set_style() {
    ImGuiStyle& style = ImGui::GetStyle();
    ImGui::StyleColorsLight(&style);
    style.WindowPadding = ImVec2(12, 12);
    style.FramePadding = ImVec2(6, 4);
    style.ItemSpacing = ImVec2(6, 4);
    style.WindowRounding = style.ChildRounding = style.PopupRounding = 0;
    style.FrameRounding = style.GrabRounding = 2;
    style.WindowBorderSize = 1;
    style.ChildBorderSize = style.PopupBorderSize = style.FrameBorderSize = 1;
    style.ScrollbarRounding = 0;
    ImVec4* c = style.Colors;
    const ImVec4 face(0.94f, 0.94f, 0.94f, 1), white(1, 1, 1, 1), accent(0.0f, 0.47f, 0.84f, 1);
    c[ImGuiCol_Text] = ImVec4(0, 0, 0, 1);
    c[ImGuiCol_TextDisabled] = ImVec4(0.43f, 0.43f, 0.43f, 1);
    c[ImGuiCol_WindowBg] = c[ImGuiCol_PopupBg] = face;
    c[ImGuiCol_ChildBg] = white;
    c[ImGuiCol_Border] = ImVec4(0.67f, 0.67f, 0.67f, 1);
    c[ImGuiCol_FrameBg] = c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_FrameBgActive] = white;
    c[ImGuiCol_Button] = ImVec4(0.88f, 0.88f, 0.88f, 1);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.90f, 0.95f, 0.98f, 1);
    c[ImGuiCol_ButtonActive] = ImVec4(0.80f, 0.89f, 0.97f, 1);
    c[ImGuiCol_CheckMark] = ImVec4(0, 0, 0, 1);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_TitleBgCollapsed] = white;
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.25f);
    c[ImGuiCol_NavCursor] = accent;
    c[ImGuiCol_TextSelectedBg] = ImVec4(accent.x, accent.y, accent.z, 0.30f);
    c[ImGuiCol_ScrollbarBg] = face;
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.76f, 0.76f, 0.76f, 1);
    style.ScaleAllSizes(ui.scale);
    style.FontScaleDpi = ui.scale;
}

void fill_from_last_install() {
    // Start from what the last install chose (paths.ini here, else the per-user copy), else an empty
    // game folder and save/ here.
    std::optional<setup::Paths> paths;
    try {
        paths = setup::remembered_paths(ui.root);
    } catch (const setup::Error&) {
    }
    auto box = [](const fs::path& p) { return p.empty() ? std::string() : setup::narrow(setup::text(p)); };
    fs::path save = paths ? paths->save : setup::default_save();
    ui.game = box(paths ? paths->game : fs::path());
    ui.save = box(save);
    if (paths) {
        ui.update = ui.last_update = box(paths->update);
        ui.dlc = box(paths->dlc);
        ui.last_game = paths->game;
    }
    ui.game_seen = ui.game;
    // What settings.ini says now; Install writes the box's state, so unticking it brings the movie back.
    ui.skip_opening = setup::skip_opening(ui.root, save);
    ui.ready = setup::ready(ui.root);
    append_log(ui.ready  ? "Ready to play. Click Play Game to launch, or update your folders and click Install."
               : paths ? "Previous folders loaded. Click Install to set up this version."
                       : "Select your folders above, then click Install.");
}

// Opens the window; false when there is no display to open it on.
bool open_window() {
    if (!SDL_Init(SDL_INIT_VIDEO))
        return false;
    ui.scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    if (ui.scale <= 0)
        ui.scale = 1;
    ui.window = SDL_CreateWindow(kTitle, static_cast<int>(620 * ui.scale), static_cast<int>(500 * ui.scale),
                                 SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (ui.window)
        ui.renderer = SDL_CreateRenderer(ui.window, nullptr);
    if (!ui.renderer) {
        err(L"Cannot open the setup window (" + setup::widen(SDL_GetError()) + L").");
        if (ui.window)
            SDL_DestroyWindow(ui.window);
        SDL_Quit();
        return false;
    }
    SDL_SetRenderVSync(ui.renderer, 1);
    std::error_code ec;
    if (fs::path icon = ui.root / "rnc-pc.png"; fs::is_regular_file(icon, ec))
        if (SDL_Surface* surface = SDL_LoadPNG(icon.c_str())) {
            SDL_SetWindowIcon(ui.window, surface);
            SDL_DestroySurface(surface);
        }
    ui.wake = SDL_RegisterEvents(1);
    return true;
}

int run_window() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard; // Tab between the boxes and buttons
    ImFontConfig font;
    font.FontDataOwnedByAtlas = false;
    io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(rnc_setup_font),
                                   static_cast<int>(rnc_setup_font_end - rnc_setup_font), 15.0f, &font);
    set_style();
    ImGui_ImplSDL3_InitForSDLRenderer(ui.window, ui.renderer);
    ImGui_ImplSDLRenderer3_Init(ui.renderer);
    fill_from_last_install();
    SDL_SetWindowPosition(ui.window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    SDL_ShowWindow(ui.window);

    while (!ui.quit) {
        // Drawn when something happens, and a few times a second for the text cursor.
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 250)) {
            do {
                ImGui_ImplSDL3_ProcessEvent(&e);
                if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
                    ui.quit = !ui.busy && !ui.pick;
            } while (SDL_PollEvent(&e));
        }
        take_pick();
        take_install();
        // Two frames, so what a click changes is drawn at once.
        for (int i = 0; i < 2 && !ui.quit; ++i) {
            ImGui_ImplSDLRenderer3_NewFrame();
            ImGui_ImplSDL3_NewFrame();
            ImGui::NewFrame();
            frame();
            ImGui::Render();
            SDL_SetRenderScale(ui.renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
            const ImVec4 face = ImGui::GetStyle().Colors[ImGuiCol_WindowBg];
            SDL_SetRenderDrawColorFloat(ui.renderer, face.x, face.y, face.z, 1);
            SDL_RenderClear(ui.renderer);
            ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), ui.renderer);
            SDL_RenderPresent(ui.renderer);
        }
    }
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(ui.renderer);
    SDL_DestroyWindow(ui.window);
    SDL_Quit();
    if (ui.play) {
        // The game in place of the setup, started in its folder as its menu entry would.
        fs::path exe = ui.root / setup::kGameExe;
        if (!chdir(ui.root.c_str()))
            execl(exe.c_str(), exe.c_str(), static_cast<char*>(nullptr));
        err(L"Cannot start " + setup::text(exe));
        return 1;
    }
    return 0;
}

// --- terminal (no display) ----------------------------------------------------------------------

// Questions in the terminal the setup was started from, when there is no display for the window.
class Terminal {
public:
    // A folder (or the dump's eboot.bin), starting from `current`; nullopt when the input ends.
    std::optional<fs::path> folder(const std::wstring& title, const fs::path& current) {
        for (;;) {
            out(title + (current.empty() ? L"" : L"\n  (Enter keeps " + setup::text(current) + L")"));
            std::cout << "> " << std::flush;
            std::string line;
            if (!std::getline(std::cin, line))
                return std::nullopt;
            std::wstring value = typed_path(setup::widen(line));
            if (value.empty() && !current.empty())
                return current;
            if (!value.empty())
                return setup::path_of(value);
        }
    }
    // The index of the answer picked (the first is the default); -1 when the input ends.
    int choose(const std::wstring& question, const std::vector<std::wstring>& answers) {
        for (;;) {
            out(question);
            for (size_t i = 0; i < answers.size(); ++i)
                out(L"  " + std::to_wstring(i + 1) + L") " + answers[i] + (i ? L"" : L" (Enter)"));
            std::cout << "> " << std::flush;
            std::string line;
            if (!std::getline(std::cin, line))
                return -1;
            if (line.empty())
                return 0;
            char* end = nullptr;
            long n = std::strtol(line.c_str(), &end, 10);
            if (end != line.c_str() && n >= 1 && n <= static_cast<long>(answers.size()))
                return static_cast<int>(n - 1);
        }
    }
};

// Replaces this process with the game, started in its folder as its menu entry would.
void play_from_terminal(const fs::path& root) {
    fs::path exe = root / setup::kGameExe;
    if (!chdir(root.c_str()))
        execl(exe.c_str(), exe.c_str(), static_cast<char*>(nullptr));
    err(L"Cannot start " + setup::text(exe));
}

int run_terminal(Terminal& ask) {
    fs::path root = setup::exe_folder();
    std::optional<setup::Paths> paths;
    try {
        paths = setup::remembered_paths(root);
    } catch (const setup::Error&) {
    }
    if (setup::ready(root)) {
        int answer = ask.choose(L"The game is set up.\n\nGame folder: " + setup::text(paths->game) +
                                    (paths->update.empty() ? L"" : L"\nGame update: " + setup::text(paths->update)) +
                                    L"\nSave folder: " + setup::text(paths->save) +
                                    (paths->dlc.empty() ? L"" : L"\nExtra DLC folder: " + setup::text(paths->dlc)),
                                {L"Play Game", L"Set up again", L"Exit"});
        if (answer == 0) {
            play_from_terminal(root);
            return 1;
        }
        if (answer != 1)
            return 0;
    }

    std::optional<fs::path> game =
        ask.folder(L"Select the game folder (your game dump, the one with eboot.bin)", paths ? paths->game : fs::path());
    if (!game)
        return 1;
    // The game update (patch, e.g. 1.09): the one chosen last time for this game, else the one next
    // to it; without one the dump's own version (1.00) plays.
    fs::path update = paths && !paths->update.empty() && setup::same_path(paths->game, *game) ? paths->update
                                                                                              : setup::find_update(*game);
    int use = update.empty()
                  ? ask.choose(L"Do you have the game's update (patch, e.g. 1.09) in another folder?\n\n"
                               L"Without one the game's own version (1.00) plays.",
                               {L"No", L"Choose the update folder", L"Cancel"})
                  : ask.choose(L"Play with the game update in this folder?\n\n" + setup::text(update),
                               {L"Yes", L"Choose another folder", L"No (the game's own 1.00)", L"Cancel"});
    if (use < 0 || use == (update.empty() ? 2 : 3))
        return 1;
    if (use == 1) {
        std::optional<fs::path> picked =
            ask.folder(L"Select the game update folder (the patch, with its own eboot.bin)", update);
        if (!picked)
            return 1;
        update = *picked;
    } else if (!update.empty() && use == 2) {
        update.clear();
    }
    fs::path save = paths ? paths->save : setup::default_save();
    int keep = ask.choose(L"Keep your saves in this folder?\n\n" + setup::text(save),
                          {L"Yes", L"Choose another folder", L"Cancel"});
    if (keep == 1) {
        std::optional<fs::path> picked = ask.folder(L"Select the save folder", save);
        if (!picked)
            return 1;
        save = *picked;
    } else if (keep != 0) {
        return 1;
    }
    // The current choice (settings.ini skip_opening) is the default answer; Install writes the new one.
    const bool skipping = setup::skip_opening(root, save);
    std::vector<std::wstring> answers = {L"Skip it", L"Play it"};
    if (!skipping)
        std::swap(answers[0], answers[1]);
    int skip = ask.choose(L"Skip the opening movie (set skip_opening=0 in settings.ini to bring it back)?", answers);
    if (skip < 0)
        return 1;

    // An extra DLC folder, read next to the save folder's addcont (e.g. shadPS4's addcont).
    fs::path dlc = paths ? paths->dlc : fs::path();
    int extra = dlc.empty()
                    ? ask.choose(L"Also read DLC from another folder (e.g. shadPS4's addcont)?\n\n"
                                 L"DLC in the save folder's addcont folder is always read.",
                                 {L"No", L"Choose a folder", L"Cancel"})
                    : ask.choose(L"Also read DLC from this folder?\n\n" + setup::text(dlc),
                                 {L"Yes", L"Choose another folder", L"No", L"Cancel"});
    if (extra < 0 || extra == (dlc.empty() ? 2 : 3))
        return 1;
    if (extra == 1) {
        std::optional<fs::path> picked = ask.folder(L"Select a folder of DLC (e.g. shadPS4's addcont)", dlc);
        if (!picked)
            return 1;
        dlc = *picked;
    } else if (!dlc.empty() && extra == 2) {
        dlc.clear();
    }
    setup::Options opt;
    opt.root = root;
    opt.game = *game;
    opt.update = update;
    opt.save = save;
    opt.skip_opening = (skip == 0) == skipping;
    opt.dlc = dlc;
    try {
        if (auto old = saves_to_move(opt.root, opt.save)) {
            int answer = ask.choose(L"Copy your saves to the new save folder?\n\nFrom: " + setup::text(*old) +
                                        L"\nTo: " + setup::text(save),
                                    {L"Yes", L"No", L"Cancel"});
            if (answer < 0 || answer == 2)
                return 1;
            if (answer == 0)
                opt.copy_saves_from = old;
        }
        fs::path exe = setup::install(opt, out);
        if (ask.choose(L"Done!\n\nAdd the game to your application menu?", {L"Yes", L"No"}) == 0) {
            fs::path entry = setup::applications_folder() / setup::kShortcutName;
            setup::create_shortcut(exe, entry);
            out(L"Menu entry " + setup::text(entry));
        }
    } catch (const setup::Error& e) {
        err(L"\n" + e.message + L"\n");
        return 1;
    }
    if (ask.choose(L"Start the game now?", {L"Play Game", L"Exit"}) == 0) {
        play_from_terminal(root);
        return 1;
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::wstring> args;
    for (int i = 1; i < argc; ++i)
        args.push_back(setup::widen(argv[i]));
    if (!args.empty())
        return run_cli(args);
    ui.root = setup::exe_folder();
    // SIGTERM and SIGINT end the setup as usual (SDL would turn them into a quit event).
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    if (open_window())
        return run_window();
    if (isatty(STDIN_FILENO) && isatty(STDOUT_FILENO)) {
        Terminal ask;
        out(L"rnc-pc setup (no display, so it asks here; Ctrl+C or Ctrl+D cancels)\n");
        return run_terminal(ask);
    }
    err(std::wstring(kUsage) + L"\n\nNo display and no terminal (" + setup::widen(SDL_GetError()) + L").");
    return 2;
}
