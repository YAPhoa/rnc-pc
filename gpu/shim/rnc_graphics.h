// SPDX-License-Identifier: GPL-2.0-or-later
// Display options of settings.ini (rnc_settings.h) and how their values are parsed.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

namespace RncGraphics {

enum DisplayMode : int { Windowed = 0, Borderless = 1, Fullscreen = 2, DisplayModeCount };
inline constexpr std::array<std::string_view, DisplayModeCount> DisplayModeKeys = {
    "windowed", "borderless", "fullscreen"};
inline constexpr std::array<const char*, DisplayModeCount> DisplayModeNames = {
    "Windowed", "Borderless", "Fullscreen"};

/// Present rate limits; FpsUnlimited = none (as fast as the game makes frames), 0 = paced by the vblank.
inline constexpr int FpsUnlimited = -1;
inline constexpr std::array<int, 9> FpsLimits = {30, 60, 100, 120, 144, 180, 240, FpsUnlimited, 0};

template <typename T, std::size_t N>
constexpr int IndexOf(const std::array<T, N>& values, const T& value, int fallback) {
    for (std::size_t i = 0; i < N; ++i) {
        if (values[i] == value) return int(i);
    }
    return fallback;
}

/// A listed mode, else borderless (the default).
inline int ParseDisplayMode(std::string_view text) {
    return IndexOf(DisplayModeKeys, text, Borderless);
}
/// The primary display, the default. -1 keeps it distinct from an explicit index 0, which names
/// the first display SDL3 lists even when it is not the primary.
inline constexpr int PrimaryMonitor = -1;
/// The display the window opens on: an index into SDL_GetDisplays(), or PrimaryMonitor. Empty,
/// negative, non-numeric or too large for an int is PrimaryMonitor.
inline int ParseMonitor(std::string_view text) {
    if (text.empty()) return PrimaryMonitor;
    int index = 0;
    for (const char digit : text) {
        if (digit < '0' || digit > '9') return PrimaryMonitor;
        if (index > (std::numeric_limits<int>::max() - (digit - '0')) / 10) return PrimaryMonitor;
        index = index * 10 + (digit - '0');
    }
    return index;
}
/// A listed limit, else 0.
inline int ParseFpsLimit(int value) {
    return IndexOf(FpsLimits, value, -1) >= 0 ? value : 0;
}
/// The window size "<width>x<height>"; anything else is the game's 1920x1080.
inline std::pair<int, int> ParseWindowSize(std::string_view text) {
    const std::size_t x = text.find('x');
    if (x != std::string_view::npos) {
        const int w = std::atoi(std::string(text.substr(0, x)).c_str());
        const int h = std::atoi(std::string(text.substr(x + 1)).c_str());
        if (w >= 320 && h >= 180) return {w, h};
    }
    return {1920, 1080};
}

/// rnc: size of the game's display buffers (key output_resolution): the PS4's 1080p, 1440p, 4K,
/// auto = the monitor's (OutputSize), or a size of its own, "<width>x<height>" (OutputCustom, any
/// shape: 21:9, 32:9, 16:10). src/runtime_render_size.c patches the game for it (a shape other than
/// 16:9: src/runtime_aspect.c); the presenter scales it to the window.
enum OutputResolution : int { Output1080p = 0, Output1440p, Output4k, OutputAuto, OutputResolutionCount };
inline constexpr int OutputCustom = OutputResolutionCount; ///< output_custom_width x _height
inline constexpr std::array<std::string_view, OutputResolutionCount> OutputResolutionKeys = {"1080p", "1440p", "4k",
                                                                                            "auto"};
/// The display sizes the game's code takes (src/runtime_render_size.c): 1920x1080 at least, 2160 high
/// and 3840x2160's pixels (its GPU heap) at most, up to 5120 wide (32:9 at 1440); multiples of 4 (the
/// game rounds its render buffers to 4).
inline constexpr int MinOutputWidth = 1920, MinOutputHeight = 1080, MaxOutputWidth = 5120, MaxOutputHeight = 2160;
inline constexpr long long MaxOutputPixels = 3840LL * 2160;
/// A key, its height alone ("2160p", "1080"), or its size ("2560x1440"), any case; -1 otherwise.
inline int ParseOutputResolution(std::string_view text) {
    std::string v;
    for (const char c : text) v += char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    if (v == "1080p" || v == "1080" || v == "1920x1080") return Output1080p;
    if (v == "1440p" || v == "1440" || v == "2560x1440") return Output1440p;
    if (v == "4k" || v == "2160p" || v == "2160" || v == "3840x2160") return Output4k;
    if (v == "auto") return OutputAuto;
    return -1;
}
/// A size of its own, "<width>x<height>" (digits only), each side rounded down to a multiple of 4;
/// {0, 0} when it is not one or the game cannot take it (the limits above).
inline std::pair<int, int> ParseOutputSize(std::string_view text) {
    const std::size_t x = text.find_first_of("xX");
    if (x == std::string_view::npos || x == 0 || x + 1 >= text.size() || x > 5 || text.size() - x - 1 > 5) return {0, 0};
    int side[2] = {0, 0};
    for (int i = 0; i < 2; ++i) {
        for (const char c : i ? text.substr(x + 1) : text.substr(0, x)) {
            if (c < '0' || c > '9') return {0, 0};
            side[i] = side[i] * 10 + (c - '0');
        }
        side[i] -= side[i] % 4;
    }
    const auto [w, h] = side;
    if (w < MinOutputWidth || h < MinOutputHeight || w > MaxOutputWidth || h > MaxOutputHeight ||
        (long long)w * h > MaxOutputPixels)
        return {0, 0};
    return {w, h};
}
/// The display size for a setting (`custom` for OutputCustom). auto takes the largest 16:9 size that
/// fits a `monitor_width` x `monitor_height` (pixels) monitor, from 1920x1080 to 3840x2160; on a
/// monitor more than 1% wider than 16:9 (21:9, 32:9) the largest size of the monitor's own shape
/// the game takes (the limits above). Both sides multiples of 4. A monitor size of 0 (unknown) gives
/// 1920x1080 for auto.
inline std::pair<int, int> OutputSize(int setting, int monitor_width, int monitor_height,
                                      std::pair<int, int> custom = {0, 0}) {
    switch (setting) {
    case Output1440p: return {2560, 1440};
    case Output4k: return {3840, 2160};
    case OutputAuto: {
        if (monitor_height > 0 && (long long)monitor_width * 900 > (long long)monitor_height * 1616) {
            const double ratio = double(monitor_width) / monitor_height;
            double h = std::min(monitor_height, MaxOutputHeight), w = h * ratio;
            if (w > MaxOutputWidth) w = MaxOutputWidth, h = w / ratio;
            if (w * h > double(MaxOutputPixels)) {
                const double scale = std::sqrt(double(MaxOutputPixels) / (w * h));
                w *= scale, h *= scale;
            }
            if (h < MinOutputHeight) h = MinOutputHeight, w = std::min(h * ratio, double(MaxOutputWidth));
            int iw = int(w), ih = int(h);
            iw -= iw % 4, ih -= ih % 4;
            return {std::max(iw, MinOutputWidth), ih};
        }
        // 16k x 9k: k a multiple of 4 between 120 (1080p) and 240 (2160p).
        int k = std::min(monitor_width / 16, monitor_height / 9);
        k = std::clamp(k - k % 4, 120, 240);
        return {16 * k, 9 * k};
    }
    case OutputCustom: return custom.first ? custom : std::pair<int, int>{1920, 1080};
    default: return {1920, 1080};
    }
}

/// Anisotropic filtering forced on the game's mipmapped textures; 0 = the game's own. Samplers
/// are cached, so it applies on restart.
inline constexpr std::array<int, 5> Anisotropies = {0, 2, 4, 8, 16};
inline int ParseAnisotropy(int value) {
    return IndexOf(Anisotropies, value, -1) >= 0 ? value : 0;
}

/// Frames the GPU command thread may queue ahead of the GPU; 0 = unbounded.
inline constexpr std::array<int, 3> FramesQueued = {1, 2, 0};
inline int ParseFramesQueued(int value) {
    return IndexOf(FramesQueued, value, -1) >= 0 ? value : 1;
}

} // namespace RncGraphics
