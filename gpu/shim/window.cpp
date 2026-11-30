// rnc: SDL3 window for the Vulkan swapchain.
#include <algorithm>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <SDL3/SDL.h>
#ifdef _WIN32
#include <windows.h>
#include <dwmapi.h>
#endif
#include "common/assert.h"
#include "common/logging/log.h"
#include "sdl_window.h"
#include "rnc_overlay.h"
#include "rnc_graphics.h"
#include "rnc_settings.h"
#include "../rnc_gpu.h"
#include <mutex>

namespace Frontend {

/* rnc: mouse look. The window thread adds relative motion while it holds the mouse; the pad's
 * host thread takes it (rnc_mouse_take) and turns it into the right stick. */
static std::mutex mouse_mutex;
static float mouse_dx, mouse_dy;
static float mouse_scroll; // rnc: scroll wheel notches (+ up), fractions of high resolution wheels kept
static std::atomic<bool> mouse_captured{false};

// rnc: the display the window opens on. RNC_MONITOR is an index into SDL_GetDisplays()
// (the order SDL lists them in); absent or empty means the primary display. An invalid,
// negative or out-of-range value falls back to the primary with a diagnostic. SDL_WINDOWPOS_CENTERED
// is SDL_WINDOWPOS_CENTERED_DISPLAY(0), so the primary stays the safe default on every path.
static SDL_DisplayID MonitorDisplay() {
    auto& settings = RncSettings::Get();
    std::vector<int> monitors; // the SDL indices of displays with an area
    int detected = 0;
    if (SDL_DisplayID* list = SDL_GetDisplays(&detected)) {
        for (int i = 0; i < detected; ++i) {
            SDL_Rect bounds{};
            if (SDL_GetDisplayBounds(list[i], &bounds) && bounds.w > 0 && bounds.h > 0) {
                monitors.push_back(i);
            }
        }
        SDL_free(list);
    }
    const char* value = std::getenv("RNC_MONITOR");
    const int index = RncGraphics::ParseMonitor(value ? value : "");
    if (index == RncGraphics::PrimaryMonitor) {
        if (value && value[0]) {
            LOG_WARNING(Frontend, "RNC_MONITOR \"{}\" is not a monitor index; using the primary display", value);
        }
        return SDL_GetPrimaryDisplay();
    }
    int count = 0;
    SDL_DisplayID* displays = SDL_GetDisplays(&count);
    if (!displays || count == 0) {
        LOG_WARNING(Frontend, "No displays available; using the primary display");
        SDL_free(displays);
        return SDL_GetPrimaryDisplay();
    }
    if (index < 0 || index >= count || std::find(monitors.begin(), monitors.end(), index) == monitors.end()) {
        settings.monitor = -1;
        LOG_WARNING(Frontend, "RNC_MONITOR {} is out of range for {} display(s); using the primary display", value, count);
        SDL_free(displays);
        return SDL_GetPrimaryDisplay();
    }
    const SDL_DisplayID chosen = displays[index];
    SDL_free(displays);
    return chosen;
}

// rnc: a window opens at the size in settings.ini (window), fitted to the chosen display's
// usable area (with room for the title bar); one too large opens maximized, restoring to that size
// shrunk to fit. The picture is scaled to the window either way. True when shrunk.
static bool StartSize(s32& width, s32& height, SDL_DisplayID display) {
    constexpr int title_room = 48;
    const int w = RncSettings::Get().window_width, h = RncSettings::Get().window_height;
    double scale = 1.0;
    SDL_Rect usable{};
    if (SDL_GetDisplayUsableBounds(display, &usable) && usable.w > 0 && usable.h > title_room) {
        scale = std::min({1.0, double(usable.w) / w, double(usable.h - title_room) / h});
    }
    width = std::max(320, int(w * scale));
    height = std::max(180, int(h * scale));
    return scale < 1.0;
}

WindowSDL::WindowSDL(s32 width_, s32 height_, const char* title) : width{width_}, height{height_} {
    // Gamepads are sampled by runtime_pad.c; their events are pumped here with the window's.
    // rnc: the app id Wayland and X11 desktops match with setup's menu entry (rnc-pc.desktop), so
    // the taskbar and the window switcher show the game's icon.
    SDL_SetHint(SDL_HINT_APP_ID, "rnc-pc");
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
        UNREACHABLE_MSG("Failed to initialize SDL video: {}", SDL_GetError());
    }
    const SDL_DisplayID display = MonitorDisplay();
    const bool too_large = StartSize(width_, height_, display);
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, title);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(display));
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(display));
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, width_);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, height_);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_MAXIMIZED_BOOLEAN, too_large);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_VULKAN_BOOLEAN, true);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true); // until Show()
    base_title = title;
    window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    ASSERT_MSG(window, "Failed to create window: {}", SDL_GetError());
    // rnc: the window icon: RNC_WINDOW_ICON (a PNG or BMP), else rnc-pc.png beside the exe (the
    // Linux release and build ship it; on Windows the exe's own icon is the window's).
    {
        const char* env_icon = std::getenv("RNC_WINDOW_ICON");
        const char* base = SDL_GetBasePath();
        const std::string icon_path = env_icon && *env_icon ? env_icon
                                      : base                 ? std::string(base) + "rnc-pc.png"
                                                             : std::string();
        SDL_Surface* icon = nullptr;
        if (!icon_path.empty()) {
#if SDL_VERSION_ATLEAST(3, 4, 0)
            icon = SDL_LoadPNG(icon_path.c_str());
#endif
            if (!icon) icon = SDL_LoadBMP(icon_path.c_str());
        }
        if (icon) {
            SDL_SetWindowIcon(window, icon);
            SDL_DestroySurface(icon);
        }
    }

    const char* driver = SDL_GetCurrentVideoDriver();
    const SDL_PropertiesID wp = SDL_GetWindowProperties(window);
#ifdef _WIN32
    if (driver && !std::strcmp(driver, "windows")) {
        window_info.type = WindowSystemType::Windows;
        window_info.render_surface = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    } else
#endif
    if (driver && !std::strcmp(driver, "x11")) {
        window_info.type = WindowSystemType::X11;
        window_info.display_connection = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
        window_info.render_surface = reinterpret_cast<void*>(SDL_GetNumberProperty(wp, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
    } else if (driver && !std::strcmp(driver, "wayland")) {
        window_info.type = WindowSystemType::Wayland;
        window_info.display_connection = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr);
        window_info.render_surface = SDL_GetPointerProperty(wp, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr);
    } else {
        UNREACHABLE_MSG("Unsupported SDL video driver {}", driver ? driver : "(none)");
    }
    ApplyDisplayMode(RncSettings::Get().display_mode);
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    width = w;
    height = h;
    LOG_INFO(Frontend, "Window {}x{} on {}", w, h, driver);
}

// Windowed, borderless (desktop-sized, no mode change) or exclusive fullscreen at the display mode
// closest to settings.ini's window size (the desktop's when none is close). Window thread only
// (SDL). The swapchain follows the size events.
void WindowSDL::ApplyDisplayMode(int mode) {
    display_mode = mode;
    if (mode == RncGraphics::Windowed) {
        SDL_SetWindowFullscreen(window, false);
    } else {
        const SDL_DisplayID display = SDL_GetDisplayForWindow(window);
        SDL_DisplayMode chosen{};
        const SDL_DisplayMode* target = SDL_GetDesktopDisplayMode(display);
        if (mode == RncGraphics::Fullscreen &&
            SDL_GetClosestFullscreenDisplayMode(display, RncSettings::Get().window_width, RncSettings::Get().window_height,
                                                0.0f, false, &chosen)) {
            target = &chosen;
        }
        const bool exclusive = mode == RncGraphics::Fullscreen && target;
        if (!SDL_SetWindowFullscreenMode(window, exclusive ? target : nullptr)) {
            LOG_WARNING(Frontend, "Fullscreen mode: {}", SDL_GetError());
        }
        SDL_SetWindowFullscreen(window, true);
    }
    SDL_SyncWindow(window);
    std::printf("Window: %s\n", RncGraphics::DisplayModeNames[mode]);
}

WindowSDL::~WindowSDL() {
    SDL_DestroyWindow(window);
}

void WindowSDL::BeginTextInput(const std::string& initial, const std::string& prompt) {
    std::scoped_lock lock{text_mutex};
    text = initial;
    text_prompt = prompt;
    text_state = 0;
    text_requested = true;
}

int WindowSDL::PollTextInput(std::string& out) {
    std::scoped_lock lock{text_mutex};
    out = text;
    return text_state;
}

void WindowSDL::UpdateTextTitle() {
    const std::string title = text_active ? base_title + " \u2014 " + text_prompt + ": " + text + "_  (Enter = OK, Esc = cancel)"
                                          : base_title;
    SDL_SetWindowTitle(window, title.c_str());
    RncOverlay::SetTextEntry(text_active, text_prompt, text);
}

#ifdef _WIN32
// DWM cloaking: a cloaked window is shown, sized and drawn into, but not composed on screen.
bool WindowSDL::Cloak(bool on) {
    const BOOL value = on;
    return window_info.type == WindowSystemType::Windows &&
           SUCCEEDED(DwmSetWindowAttribute(static_cast<HWND>(window_info.render_surface), DWMWA_CLOAK,
                                           &value, sizeof(value)));
}
#endif

bool WindowSDL::PollEvents() {
    if (!shown && show_requested.load(std::memory_order_acquire)) {
        shown = true;
#ifdef _WIN32
        // Shown cloaked: it takes its borderless/fullscreen size and the presenter draws the start-up
        // picture into it before anyone sees it, where a plain show shows it black for a moment.
        cloaked = Cloak(true);
        shown_at = SDL_GetTicks();
#endif
        SDL_ShowWindow(window);
        SDL_SyncWindow(window);
        int w = 0, h = 0; // a window created hidden takes its borderless/fullscreen size only now
        SDL_GetWindowSizeInPixels(window, &w, &h);
        width = w;
        height = h;
        shown_done.store(true, std::memory_order_release);
#ifdef _WIN32
        if (!cloaked)
#endif
            revealed.store(true, std::memory_order_release);
    }
#ifdef _WIN32
    // Revealed once the presenter has drawn into it, or after a second whatever happened.
    if (cloaked && (reveal_requested.load(std::memory_order_acquire) || SDL_GetTicks() - shown_at > 1000)) {
        Cloak(false);
        cloaked = false;
        revealed.store(true, std::memory_order_release);
    }
#endif
    {
        std::scoped_lock lock{text_mutex};
        if (text_requested) { // SDL text input must be toggled from the window thread
            text_requested = false;
            text_active = true;
            SDL_StartTextInput(window);
            UpdateTextTitle();
        }
    }
    // rnc: the Display page's window mode applies at once (SDL calls belong to this thread).
    if (const int mode = RncSettings::Get().display_mode; mode != display_mode) {
        ApplyDisplayMode(mode);
    }
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (text_active && (event.type == SDL_EVENT_TEXT_INPUT || event.type == SDL_EVENT_KEY_DOWN)) {
            std::scoped_lock lock{text_mutex};
            if (event.type == SDL_EVENT_TEXT_INPUT) {
                text += event.text.text;
            } else if (event.key.key == SDLK_BACKSPACE && !text.empty()) {
                size_t cut = text.size() - 1; // drop one UTF-8 code point
                while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
                text.erase(cut);
            } else if (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER || event.key.key == SDLK_ESCAPE) {
                text_state = event.key.key == SDLK_ESCAPE ? 2 : 1;
                text_active = false;
                SDL_StopTextInput(window);
            }
            UpdateTextTitle();
            continue;
        }
        // The controller finishes the text dialog too: Cross (A) accepts, Circle (B) cancels (or swapped).
        if (text_active && event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN &&
            (event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH ||
             event.gbutton.button == SDL_GAMEPAD_BUTTON_EAST)) {
            std::scoped_lock lock{text_mutex};
            const bool swapped = RncSettings::Get().menu_confirm_swap.load(std::memory_order_relaxed) != 0;
            const u8 confirm_btn = swapped ? SDL_GAMEPAD_BUTTON_EAST : SDL_GAMEPAD_BUTTON_SOUTH;
            text_state = event.gbutton.button == confirm_btn ? 1 : 2;
            text_active = false;
            SDL_StopTextInput(window);
            UpdateTextTitle();
            continue;
        }
        if (RncOverlay::HandleEvent(event)) {
            continue;
        }
        switch (event.type) {
        case SDL_EVENT_MOUSE_MOTION:
            if (mouse_captured.load(std::memory_order_relaxed)) {
                std::scoped_lock lock{mouse_mutex};
                mouse_dx += event.motion.xrel;
                mouse_dy += event.motion.yrel;
            }
            break;
        case SDL_EVENT_MOUSE_WHEEL: // rnc: the weapon wheel's pages (runtime_pad.c wheel_mouse)
            if (mouse_captured.load(std::memory_order_relaxed)) {
                std::scoped_lock lock{mouse_mutex};
                mouse_scroll += event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -event.wheel.y : event.wheel.y;
            }
            break;
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_RESIZED: {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(window, &w, &h);
            width = w;
            height = h;
            break;
        }
        case SDL_EVENT_WINDOW_MINIMIZED:
        case SDL_EVENT_WINDOW_HIDDEN:
        case SDL_EVENT_WINDOW_OCCLUDED:
            is_minimized.store(true, std::memory_order_release);
            break;
        case SDL_EVENT_WINDOW_RESTORED:
        case SDL_EVENT_WINDOW_SHOWN:
        case SDL_EVENT_WINDOW_EXPOSED: {
            is_minimized.store(false, std::memory_order_release);
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(window, &w, &h);
            if (w > 0 && h > 0) {
                width = w;
                height = h;
            }
            break;
        }
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            is_open = false;
            break;
        default:
            break;
        }
    }
    if (window) {
        const SDL_WindowFlags flags = SDL_GetWindowFlags(window);
        // Mouse look holds the mouse (relative mode: hidden, unbounded motion) while the window has
        // the input focus and no dialog (save list, text entry) takes the input; Alt+Tab frees it.
        const bool want_mouse = RncSettings::Get().mouse_look.load(std::memory_order_relaxed) &&
                                (flags & SDL_WINDOW_INPUT_FOCUS) && !text_active &&
                                !rnc_gpu_overlay_captures_input();
        if (want_mouse != mouse_captured.load(std::memory_order_relaxed)) {
            SDL_SetWindowRelativeMouseMode(window, want_mouse);
            mouse_captured.store(want_mouse, std::memory_order_relaxed);
            std::scoped_lock lock{mouse_mutex};
            mouse_dx = mouse_dy = mouse_scroll = 0;
        }
        const bool min = (flags & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN | SDL_WINDOW_OCCLUDED)) != 0;
        const bool was_min = is_minimized.exchange(min, std::memory_order_acq_rel);
        // A covered window on Wayland is "suspended" (SDL: occluded): the log tells why nothing shows.
        static bool logged_min = false;
        if (shown && min != logged_min) {
            logged_min = min;
            std::printf("Window: %s\n", min ? "minimized, hidden or covered: frames are not presented"
                                            : "visible: frames are presented");
        }
        if (was_min && !min) {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(window, &w, &h);
            if (w > 0 && h > 0) {
                width = w;
                height = h;
            }
        }
    }
    return is_open;
}

bool WindowSDL::IsMinimized() const {
    if (is_minimized.load(std::memory_order_acquire)) {
        return true;
    }
    return width.load(std::memory_order_relaxed) <= 0 || height.load(std::memory_order_relaxed) <= 0;
}

} // namespace Frontend

extern "C" int rnc_mouse_take(float* dx, float* dy) {
    std::scoped_lock lock{Frontend::mouse_mutex};
    *dx = Frontend::mouse_dx;
    *dy = Frontend::mouse_dy;
    Frontend::mouse_dx = Frontend::mouse_dy = 0;
    return Frontend::mouse_captured.load(std::memory_order_relaxed) ? 1 : 0;
}

extern "C" int rnc_mouse_scroll_take(void) {
    std::scoped_lock lock{Frontend::mouse_mutex};
    const int notches = int(Frontend::mouse_scroll); // toward zero: a part notch waits for the rest
    Frontend::mouse_scroll -= float(notches);
    return notches;
}
