// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: bug reports (F8). One zip in <save folder>/reports/report-<date>-<time>.zip holds what a
// report needs, small enough for a GitHub issue (25 MB per file): the picture shown when F8 was
// pressed (JPEG), the saves (the game cannot go back to a level's earlier state, so the save is how
// a problem is reached again), the log so far, the newest crash logs (long logs keep their start
// and their end), settings.ini and the shader cache's pipeline records (the .rec and .key files
// tools/rnc_pipeline_list.py turns into the shipped pipeline lists: no shader code), so a report
// also says which shaders the player's game built. The player's home folder in the text files
// becomes "~", so a report can be posted as it is.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>

namespace RncReport {

/// GPU start: the save folder (savedata/, log/, settings.ini) and how a result is shown.
void Configure(const std::filesystem::path& save_dir, std::function<void(const std::string&)> notice);
/// GPU start: where the shader cache of this game is (called when a report is written).
void SetShaderCache(std::function<std::filesystem::path()> folder);
/// Window thread (F8): asks for a report. The presenter takes it with the next game frame shown;
/// a game that shows none within 3 s (a frozen picture) gets one without the picture.
void Request();
/// Presenter, per game frame shown: true once per request.
bool TakeRequest();
/// Any thread but the presenter's: writes the report with the picture `rgba` (width x height RGBA8;
/// empty: none), logs and shows where it went.
void Write(std::span<const std::uint8_t> rgba, std::uint32_t width, std::uint32_t height);

/// The parts Write uses, for the tests.
/// `text` with every spelling of `home` (as given and with the other slash) replaced by "~".
std::string Redact(std::string text, const std::string& home);
/// `text` when it is at most `limit` bytes, else its first eighth and its end with a line saying how
/// much was left out between.
std::string Trim(const std::string& text, size_t limit);
/// Writes `zip`: screenshot.jpg when `rgba` is set, savedata/ of `save_dir`, log/rnc-pc.log and its
/// three newest crash-*.log, settings.ini from `settings` (each text file through Redact and Trim),
/// and the *.rec and *.key files of `shader_cache` (empty: none) as shaders/<its name>/.
/// Over MaxBytes, it is written again with shorter logs, then also without the records. False with `error` set when it cannot be
/// written.
inline constexpr size_t MaxBytes = 24u << 20; // GitHub takes 25 MB per attached file
bool WriteZip(const std::filesystem::path& zip, const std::filesystem::path& save_dir,
              const std::filesystem::path& settings, std::span<const std::uint8_t> rgba, std::uint32_t width,
              std::uint32_t height, const std::string& home, std::string& error,
              const std::filesystem::path& shader_cache = {});

} // namespace RncReport
