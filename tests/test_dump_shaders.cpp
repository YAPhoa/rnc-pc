// SPDX-License-Identifier: GPL-2.0-or-later
// The shader prebuild's dump reader (gpu/shim/rnc_dump_shaders.h): raw LZ4 blocks, and shaders
// found by their OrbShdr hash in a buffer laid out as the game's are. With RNC_GAME_DIR, it also
// finds shaders of the real dump: one in the eboot, two in materialgraph assets.
#undef NDEBUG // the checks are asserts; release builds define NDEBUG
#include "rnc_dump_shaders.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace {

using RncDumpShaders::Finder;
using RncDumpShaders::Lz4Decompress;

std::vector<std::uint8_t> Bytes(std::initializer_list<int> values) {
    std::vector<std::uint8_t> out;
    for (const int v : values) out.push_back(std::uint8_t(v));
    return out;
}

void Lz4() {
    // "abc", then a match 3 back for 9 bytes (overlapping its own output), then a last literal.
    auto block = Bytes({0x35, 'a', 'b', 'c', 3, 0, 0x10, '!'});
    std::vector<std::uint8_t> out(13);
    assert(Lz4Decompress(block, out));
    assert(std::string(out.begin(), out.end()) == "abcabcabcabc!");
    std::vector<std::uint8_t> wrong(12);
    assert(!Lz4Decompress(block, wrong)); // the size must come out exact
    auto bad = Bytes({0x15, 'a', 9, 0, 0x10, '!'}); // a match before the start
    assert(!Lz4Decompress(bad, out));
    // Long lengths: 15+5 literals, then 15+255+26 (+4) match bytes.
    std::vector<std::uint8_t> big = Bytes({0xff, 5});
    for (int i = 0; i < 20; ++i) big.push_back(std::uint8_t(i));
    for (const int v : {1, 0, 255, 300 - 19 - 255, 0x10, int('.')}) big.push_back(std::uint8_t(v));
    std::vector<std::uint8_t> long_out(321);
    assert(Lz4Decompress(big, long_out));
    assert(long_out[19] == 19 && long_out[20] == 19 && long_out[319] == 19 && long_out[320] == '.');
}

// A shader as the game stores it: s_mov_b32 vcc_hi, imm at the start, the footer imm+1 qwords on.
std::vector<std::uint32_t> Shader(std::uint64_t hash, std::uint32_t code_dwords, std::uint32_t fill) {
    const std::uint32_t imm = code_dwords / 2 + 3;
    std::vector<std::uint32_t> words{0x11111111, 0x22222222, RncDumpShaders::TokenMovVccHi, imm};
    for (std::uint32_t i = 2; i < (imm + 1) * 2; ++i) words.push_back(fill + i);
    std::uint32_t footer[8] = {};
    std::memcpy(footer, "OrbShdr\x07", 8);
    footer[2] = code_dwords * 4 << 8;
    std::memcpy(&footer[4], &hash, 8);
    words.insert(words.end(), footer, footer + 8);
    return words;
}

void Scan() {
    auto data = Shader(0x1234, 10, 0x100);
    const auto second = Shader(0xabcd, 6, 0x900);
    data.insert(data.end(), second.begin(), second.end());
    Finder finder;
    finder.wanted = {{0x1234, 10}, {0xabcd, 6}, {0x5555, 4}};
    finder.remaining = finder.wanted.size();
    finder.Scan({reinterpret_cast<const std::uint8_t*>(data.data()), data.size() * 4});
    assert(finder.found.size() == 2 && finder.remaining == 1);
    const auto& code = finder.found.at(0x1234);
    assert(code.size() == 10 && code[0] == RncDumpShaders::TokenMovVccHi && code[2] == 0x102);
    assert(finder.found.at(0xabcd)[2] == 0x902);
    // A length that does not match the record is not that shader.
    Finder other;
    other.wanted = {{0x1234, 12}};
    other.remaining = 1;
    other.Scan({reinterpret_cast<const std::uint8_t*>(data.data()), data.size() * 4});
    assert(other.found.empty());
}

void RealDump(const char* game) {
    Finder finder;
    // Hashes and code sizes seen in this dump: an eboot compute shader, and a pixel and a vertex
    // shader of materialgraph assets.
    finder.wanted = {{0x6e0aeb06, 0x98 / 4}, {0xca4a9459, 0xb4 / 4}, {0xdbc37ed6, 0x2ab0 / 4}};
    const auto started = std::chrono::steady_clock::now();
    RncDumpShaders::FindShaders(game, finder, std::max(1u, std::thread::hardware_concurrency()));
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    assert(finder.found.size() == 3);
    for (const auto& [hash, code] : finder.found) {
        assert(code.size() == finder.wanted.at(hash) && code[0] == RncDumpShaders::TokenMovVccHi);
    }
    std::printf("dump shaders: 3 of 3 found in %.2f s\n", seconds);
}

// The game with its 1.09 update over it: the update's eboot, and materialgraph assets that the
// update's toc moved into its own archives.
void RealUpdate(const char* game, const char* update) {
    Finder finder;
    // CS_TemporalAaApplyUpsample (1.09 eboot only), two materialgraph shaders of p000036.
    finder.wanted = {{0x282474e9, 0xe1c / 4}, {0xeb1c44b6, 0xb4 / 4}, {0x08b7b7eb, 0x36a8 / 4}};
    RncDumpShaders::FindShaders(game, finder, std::max(1u, std::thread::hardware_concurrency()), update);
    assert(finder.found.size() == 3);
    // Without the update none of them is there.
    Finder base;
    base.wanted = finder.wanted;
    RncDumpShaders::FindShaders(game, base, std::max(1u, std::thread::hardware_concurrency()));
    assert(base.found.empty());
    std::printf("dump shaders: 3 of 3 found with the update\n");
}

} // namespace

int main() {
    Lz4();
    Scan();
    if (const char* game = std::getenv("RNC_GAME_DIR"); game && game[0]) {
        RealDump(game);
        if (const char* update = std::getenv("RNC_UPDATE_DIR"); update && update[0]) {
            RealUpdate(game, update);
        }
    }
    std::puts("dump shaders: ok");
    return 0;
}
