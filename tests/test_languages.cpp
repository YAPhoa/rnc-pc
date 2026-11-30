// SPDX-License-Identifier: GPL-2.0-or-later
// The game's languages a copy has (gpu/shim/rnc_languages.cpp): text languages in its
// asset_archive/toc reached by a PS4 language (never mx or ar), and the voice languages whose
// archives are all there. A synthetic toc; with RNC_GAME_DIR set, the North American dump as well.
#undef NDEBUG // the checks are asserts; release builds define NDEBUG
#include "rnc_languages.h"
#include "rnc_settings.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include <miniz.h>
#pragma GCC diagnostic pop

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace {

void Put(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.insert(out.end(), reinterpret_cast<const std::uint8_t*>(&v), reinterpret_cast<const std::uint8_t*>(&v) + 4);
}

// A toc: the archives (name, language), the languages with a localization (bit = game id).
std::vector<std::uint8_t> MakeToc(const std::vector<std::pair<std::string, int>>& archives, std::uint32_t text) {
    std::vector<std::uint8_t> names, languages;
    for (const auto& [name, language] : archives) {
        Put(names, std::uint32_t(language) << 24 | (language ? 2 : 0));
        Put(names, 10000);
        char field[16] = {};
        std::memcpy(field, name.data(), std::min<size_t>(name.size(), 15));
        names.insert(names.end(), field, field + 16);
    }
    for (int l = 0; l < RncLanguages::GameLanguages; ++l) {
        for (int r = 0; r < 6; ++r) {
            Put(languages, 0);
            Put(languages, r == 0 && (l == 0 || (text >> l & 1)) ? 1 : 0);
        }
    }
    std::vector<std::uint8_t> block{'1', 'T', 'A', 'D'};
    Put(block, 0);
    Put(block, 0);
    Put(block, 2);
    const std::uint32_t first = 16 + 2 * 12;
    Put(block, 0x398abff0), Put(block, first), Put(block, std::uint32_t(names.size()));
    Put(block, 0xede8ada9), Put(block, first + std::uint32_t(names.size())), Put(block, std::uint32_t(languages.size()));
    block.insert(block.end(), names.begin(), names.end());
    block.insert(block.end(), languages.begin(), languages.end());
    mz_ulong packed_size = mz_compressBound(mz_ulong(block.size()));
    std::vector<std::uint8_t> packed(packed_size);
    assert(mz_compress(packed.data(), &packed_size, block.data(), mz_ulong(block.size())) == MZ_OK);
    std::vector<std::uint8_t> toc;
    Put(toc, 0x77af12af);
    Put(toc, std::uint32_t(block.size()));
    toc.insert(toc.end(), packed.begin(), packed.begin() + std::ptrdiff_t(packed_size));
    return toc;
}

// The North American dump's archives: every voice archive is in its toc, five are on disc.
const std::vector<std::pair<std::string, int>> Archives = {
    {"g00s000", 0}, {"a00s003.us", 1}, {"a00s004.dk", 3}, {"a00s005.nl", 4}, {"a00s006.fi", 5}, {"a00s007.fr", 6},
    {"a00s008.de", 7}, {"a00s009.it", 8}, {"a00s010.jp", 9}, {"a00s011.no", 11}, {"a00s012.pl", 12},
    {"a00s013.pt", 13}, {"a00s014.ru", 14}, {"a00s015.es", 15}, {"a00s016.se", 16}, {"a00s017.mx", 17},
    {"a00s018.br", 18}, {"a00s019.ar", 19}, {"a00s020.tr", 20}, {"p000035", 0}};
constexpr std::uint32_t AllText = 0xfffffe; // ids 1-23
constexpr std::uint32_t Bit(int id) { return 1u << id; }

RncLanguages::Found With(const std::vector<std::uint8_t>& toc, std::set<std::string> present) {
    return RncLanguages::Available(RncLanguages::ReadToc(toc),
                                   [&](const std::string& name) { return present.count(name) > 0; });
}

} // namespace

int main() {
    // The game's voices: English for British English and Korean, Mexican Spanish's for Latin
    // American, past its table (Chinese) English.
    assert(RncSettings::GameVoice(2) == 1 && RncSettings::GameVoice(10) == 1 && RncSettings::GameVoice(21) == 17);
    assert(RncSettings::GameVoice(7) == 7 && RncSettings::GameVoice(23) == 1 && RncSettings::GameVoice(0) == 1);

    const auto toc = MakeToc(Archives, AllText);
    const auto parsed = RncLanguages::ReadToc(toc);
    assert(parsed.ok && parsed.text == AllText && parsed.archives.size() == Archives.size());
    assert(parsed.archives[1] == std::make_pair(std::string("a00s003.us"), 1));
    // The North American disc: us fr pt mx br voices. Every text language but Mexican Spanish (a
    // partial table no PS4 language reaches) and Arabic (British English's text); those five voices.
    const std::set<std::string> na = {"g00s000", "p000035", "a00s003.us", "a00s007.fr", "a00s013.pt", "a00s017.mx",
                                      "a00s018.br"};
    const auto na_found = With(toc, na);
    constexpr std::uint32_t NaText = AllText & ~Bit(17) & ~Bit(19);
    assert(na_found.text == NaText && na_found.voices == RncSettings::ShippedVoices);
    // A copy with the German, Spain's Spanish and Arabic voices too offers them as voices.
    auto eu = na;
    eu.insert({"a00s008.de", "a00s015.es", "a00s019.ar"});
    assert(With(toc, eu).voices == (RncSettings::ShippedVoices | Bit(7) | Bit(15) | Bit(19)));
    assert(With(toc, eu).text == NaText);
    // Text languages need their text only; voices their archives only.
    assert(With(MakeToc(Archives, Bit(1) | Bit(7)), na).text == (Bit(1) | Bit(7)));
    assert(With(toc, {"a00s007.fr"}).voices == Bit(6) && With(toc, {"a00s007.fr"}).text == NaText);
    // A voice language split over two archives needs both.
    auto split = Archives;
    split.push_back({"a01s007.fr", 6});
    assert(!(With(MakeToc(split, AllText), na).voices & Bit(6)));
    // Not a toc: nothing (the runner keeps the shipped five).
    assert(!RncLanguages::ReadToc(std::vector<std::uint8_t>(64, 0)).ok && !With(std::vector<std::uint8_t>(8, 0), na).text);
    auto broken = toc;
    broken.resize(broken.size() / 2);
    assert(!With(broken, na).text && !With(broken, na).voices);

    // Filler (a language the dumping console never installed: 1 MiB repeated) is not an archive.
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / "rnc-languages-test";
        fs::create_directories(dir);
        std::string block(1u << 20, '\0');
        std::uint32_t x = 7;
        for (char& c : block) c = char((x = x * 1664525u + 1013904223u) >> 24);
        const auto write = [&](const char* name, const std::string& bytes) {
            std::ofstream(dir / name, std::ios::binary) << bytes;
            return dir / name;
        };
        assert(!RncLanguages::Installed(write("filler", block + block + block.substr(0, 1000))));
        std::string audio = "RIFF" + block.substr(4) + block.substr(0, 1u << 19);
        assert(RncLanguages::Installed(write("audio", audio)));
        assert(RncLanguages::Installed(write("small", block.substr(0, 4096)))); // too small to tell
        assert(!RncLanguages::Installed(dir / "absent"));
        fs::remove_all(dir);
    }

    // The dump itself, when there is one: every text language but mx and ar; of the five voices,
    // the ones its console installed (English for the North American dump this was made with).
    if (const char* game = std::getenv("RNC_GAME_DIR"); game && game[0]) {
        const char* update = std::getenv("RNC_UPDATE_DIR");
        const auto found = RncLanguages::Detect(game, update);
        std::printf("languages: %s: text 0x%x voices 0x%x\n", game, unsigned(found.text), unsigned(found.voices));
        assert(found.text == NaText && found.voices && !(found.voices & ~RncSettings::ShippedVoices));
    }
    std::puts("languages: ok");
    return 0;
}
