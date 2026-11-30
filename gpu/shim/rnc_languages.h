// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: which of the game's languages this copy of the game has: the text languages in its
// localization and the voices whose archives are all there, read from asset_archive/toc and the
// archive files present. The North American edition has every language's text and five voice
// archives (us, fr, pt, mx, br), but a dump holds real audio only for the languages its console
// installed (usually one): the others are filler, and count as missing.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace RncLanguages {

/// The game's language ids (1.00 table 0x39e9c30, its archive suffixes): 1 us, 2 gb, 3 dk, 4 nl,
/// 5 fi, 6 fr, 7 de, 8 it, 9 jp, 10 kr, 11 no, 12 pl, 13 pt, 14 ru, 15 es, 16 se, 17 mx, 18 br,
/// 19 ar, 20 tr, 21 la, 22 cs, 23 ct.
inline constexpr int GameLanguages = 24;

/// What an asset_archive/toc says of the languages: the ones with text (a localization in their
/// part of the toc; section 0xede8ada9 holds 24 parts of 6 (first, count) ranges, part 0 common),
/// and each archive file with the language its header names (+3 byte; 0 common).
struct Toc {
    bool ok = false;
    std::uint32_t text = 0; ///< bit = game language id
    std::vector<std::pair<std::string, int>> archives;
};
Toc ReadToc(std::span<const std::uint8_t> data);

/// What a copy offers (bits = the game's language ids).
struct Found {
    /// The text languages: text in the toc, reached by a PS4 language (the game's map), taken as the
    /// copy ships them (kr and cs lack ~350 chatter subtitles, ct 4 lines, pl and ru ~150-265). Not mx
    /// (a partial table no PS4 language reaches) nor ar (its text is gb's, byte for byte: Arabic is
    /// a voice language only).
    std::uint32_t text = 0;
    /// The voice languages whose archives are all there (`exists`, by archive file name).
    std::uint32_t voices = 0;
};
Found Available(const Toc& toc, const std::function<bool(const std::string&)>& exists);

/// False when `archive` is filler: a language chunk the dumping console never installed (1 MiB of
/// filler repeated), or when it cannot be opened. Archives under 1 MiB + 64 KiB count as installed.
bool Installed(const std::filesystem::path& archive);

/// Available() for the game at `game_dir` with the update `update_dir` over it (nullptr: none): the
/// update's toc and files win. Nothing when the toc cannot be read.
Found Detect(const char* game_dir, const char* update_dir);

} // namespace RncLanguages
