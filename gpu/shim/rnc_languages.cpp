// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: the game's languages this copy runs (rnc_languages.h).
#include "rnc_languages.h"
#include "rnc_settings.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function" // miniz's zlib-named wrappers (static inline)
#include <miniz.h>
#pragma GCC diagnostic pop

namespace RncLanguages {

namespace {

constexpr std::uint32_t TocMagic = 0x77af12af, SectionArchives = 0x398abff0, SectionLanguages = 0xede8ada9;
// The game's ids, 1-23 (its as/cn branches take up to 0x17; src/runtime_language.c widens the
// none/na branch's `cmp ebx,0x15` to match).
constexpr std::uint32_t Choosable = 0xfffffe;

std::uint32_t U32(std::span<const std::uint8_t> d, size_t at) {
    std::uint32_t v = 0;
    if (at + 4 <= d.size()) std::memcpy(&v, d.data() + at, 4);
    return v;
}

std::vector<std::uint8_t> ReadFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return {};
    std::vector<std::uint8_t> data(size_t(file.tellg()));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(data.data()), std::streamsize(data.size()))) return {};
    return data;
}

} // namespace

bool Installed(const std::filesystem::path& archive) {
    std::ifstream file(archive, std::ios::binary);
    if (!file) return false;
    // A language chunk the dumping console never downloaded is on disk as one 1 MiB block of
    // filler repeated to the archive's size (the North American dump's fr, pt, mx and br): the game
    // plays nothing from it. A real archive's start (a RIFF header) and its data 1 MiB on differ.
    constexpr size_t Block = 1u << 20, Probe = 64u << 10;
    std::string first(Probe, '\0'), later(Probe, '\0');
    if (!file.read(first.data(), Probe) || !file.seekg(Block) || !file.read(later.data(), Probe)) return true;
    return first != later;
}

Toc ReadToc(std::span<const std::uint8_t> data) {
    Toc toc;
    if (data.size() < 8 || U32(data, 0) != TocMagic || U32(data, 4) > (64u << 20)) return toc;
    std::vector<std::uint8_t> block(U32(data, 4));
    mz_stream z{};
    if (mz_inflateInit(&z) != MZ_OK) return toc;
    z.next_in = data.data() + 8;
    z.avail_in = static_cast<unsigned>(data.size() - 8);
    z.next_out = block.data();
    z.avail_out = static_cast<unsigned>(block.size());
    const int status = mz_inflate(&z, MZ_SYNC_FLUSH);
    const bool whole = (status == MZ_OK || status == MZ_STREAM_END) && z.total_out == block.size();
    mz_inflateEnd(&z);
    if (!whole || block.size() < 16 || std::memcmp(block.data(), "1TAD", 4) != 0) return toc;
    std::span<const std::uint8_t> names, languages;
    const std::uint32_t sections = U32(block, 12);
    for (std::uint32_t i = 0; i < sections && 16 + 12 * (i + 1) <= block.size(); ++i) {
        const std::uint32_t key = U32(block, 16 + 12 * i), at = U32(block, 20 + 12 * i), n = U32(block, 24 + 12 * i);
        if (std::uint64_t(at) + n > block.size()) return toc;
        const std::span<const std::uint8_t> section{block.data() + at, n};
        if (key == SectionArchives) names = section;
        if (key == SectionLanguages) languages = section;
    }
    if (names.empty() || languages.size() != GameLanguages * 48) return toc;
    for (size_t at = 0; at + 24 <= names.size(); at += 24) {
        const char* name = reinterpret_cast<const char*>(names.data() + at + 8);
        toc.archives.emplace_back(std::string(name, strnlen(name, 16)), int(U32(names, at) >> 24));
    }
    // A language's first range holds its localization (and soundbanks when it has voices).
    for (int l = 1; l < GameLanguages; ++l) {
        if (U32(languages, 48 * l + 4)) toc.text |= 1u << l;
    }
    toc.ok = true;
    return toc;
}

Found Available(const Toc& toc, const std::function<bool(const std::string&)>& exists) {
    if (!toc.ok) return {};
    std::uint32_t reached = 0;
    for (int ps4 = 0; ps4 <= 22; ++ps4) reached |= 1u << RncSettings::GameLanguage(ps4);
    std::uint32_t voiced = 0, missing = 0;
    for (const auto& [name, language] : toc.archives) {
        if (language <= 0 || language >= GameLanguages) continue;
        (exists(name) ? voiced : missing) |= 1u << language;
    }
    voiced &= ~missing; // every archive of the voices, not some
    constexpr std::uint32_t Arabic = 1u << 19;
    return {toc.text & reached & Choosable & ~Arabic, voiced & Choosable};
}

Found Detect(const char* game_dir, const char* update_dir) {
    namespace fs = std::filesystem;
    if (!game_dir || !game_dir[0]) return {};
    const fs::path game{game_dir}, update{update_dir && update_dir[0] ? update_dir : ""};
    const auto merged = [&](const std::string& relative) {
        std::error_code ec;
        return !update.empty() && fs::is_regular_file(update / relative, ec) ? update / relative : game / relative;
    };
    const Toc toc = ReadToc(ReadFile(merged("asset_archive/toc")));
    const Found found = Available(toc, [&](const std::string& name) {
        std::error_code ec;
        const fs::path archive = merged("asset_archive/" + name);
        if (!fs::is_regular_file(archive, ec)) return false;
        if (Installed(archive)) return true;
        std::printf("Languages: %s is filler (a language the dump's console never installed)\n", name.c_str());
        return false;
    });
    if (!found.text || !found.voices) {
        std::printf("Languages: asset_archive/toc not read; the North American edition's five\n");
        return {};
    }
    static constexpr const char* Suffix[GameLanguages] = {"", "us", "gb", "dk", "nl", "fi", "fr", "de", "it", "jp",
                                                          "kr", "no", "pl", "pt", "ru", "es", "se", "mx", "br", "ar",
                                                          "tr", "la", "cs", "ct"};
    const auto names = [](std::uint32_t mask) {
        std::string out;
        for (int l = 1; l < GameLanguages; ++l) {
            if (mask >> l & 1) out += std::string(out.empty() ? "" : " ") + Suffix[l];
        }
        return out;
    };
    std::printf("Languages: this copy has text for %s (0x%x), voices for %s (0x%x)\n", names(found.text).c_str(),
                unsigned(found.text), names(found.voices).c_str(), unsigned(found.voices));
    return found;
}

} // namespace RncLanguages
