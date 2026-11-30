// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: finds the game's own shaders in a PS4 dump by their OrbShdr hash, for the shader prebuild
// (shadps4/video_core/renderer_vulkan/rnc_prebuild.cpp; tests/test_dump_shaders.cpp). They are in
// eboot.bin and in the materialgraph assets of asset_archive/: layout.csv names each asset's
// archive file, offset and size; an entry is a 0x24-byte header (+4 and +8: the sizes that add up
// to the unpacked size), then one LZ4 block. Each shader is a Gnm shader record whose GCN code
// starts with s_mov_b32 vcc_hi, imm, the immediate placing the OrbShdr footer after the code.
// With a game update (1.09 replaces every materialgraph asset), the update's eboot is read and
// its asset_archive/toc says where each asset is now: layout.csv (the game's only) still names
// them, by asset id. A dump with the update merged into it is read the same way, by its own toc.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function" // miniz's zlib-named wrappers (static inline)
#include <miniz.h>
#pragma GCC diagnostic pop

namespace RncDumpShaders {

namespace fs = std::filesystem;
inline constexpr std::uint32_t TokenMovVccHi = 0xBEEB03FF;
inline constexpr size_t FooterDwords = 7; ///< AmdGpu::BinaryInfo

/// One raw LZ4 block (the asset archive's compression).
inline bool Lz4Decompress(std::span<const std::uint8_t> src, std::span<std::uint8_t> dst) {
    size_t i = 0, o = 0;
    const auto length = [&](size_t n) -> std::optional<size_t> {
        for (std::uint8_t b = 255; b == 255;) {
            if (i >= src.size()) {
                return std::nullopt;
            }
            b = src[i++];
            n += b;
        }
        return n;
    };
    while (i < src.size()) {
        const std::uint8_t token = src[i++];
        size_t literals = token >> 4;
        if (literals == 15) {
            const auto n = length(literals);
            if (!n) {
                return false;
            }
            literals = *n;
        }
        if (literals > src.size() - i || literals > dst.size() - o) {
            return false;
        }
        std::memcpy(dst.data() + o, src.data() + i, literals);
        i += literals;
        o += literals;
        if (i >= src.size()) {
            break; // the last sequence has literals only
        }
        if (src.size() - i < 2) {
            return false;
        }
        const size_t offset = src[i] | size_t(src[i + 1]) << 8;
        i += 2;
        if (!offset || offset > o) {
            return false;
        }
        size_t match = token & 15;
        if (match == 15) {
            const auto n = length(match);
            if (!n) {
                return false;
            }
            match = *n;
        }
        match += 4;
        if (match > dst.size() - o) {
            return false;
        }
        for (size_t k = 0; k < match; ++k, ++o) { // a match may overlap its own output
            dst[o] = dst[o - offset];
        }
    }
    return o == dst.size();
}

/// Shader hash -> its GCN code, for the hashes asked for (value: their size in dwords).
struct Finder {
    std::unordered_map<std::uint64_t, std::uint32_t> wanted;
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> found;
    std::mutex mutex;
    std::atomic<size_t> remaining{};
    std::atomic<std::uint64_t> scanned{}; ///< files and assets read so far (progress)

    // Every OrbShdr footer of `data` (an eboot or a decompressed asset) closes a shader whose code
    // starts with s_mov_b32 vcc_hi, imm; the immediate places the footer (AmdGpu::SearchBinaryInfo).
    void Scan(std::span<const std::uint8_t> data) {
        constexpr std::uint32_t Orbs = 0x5362724f; // "OrbS"
        const size_t dwords = data.size() / 4;
        const auto dw = [&](size_t i) {
            std::uint32_t v;
            std::memcpy(&v, data.data() + i * 4, 4);
            return v;
        };
        for (size_t p = 0; p + FooterDwords < dwords; ++p) {
            if (dw(p) != Orbs || std::memcmp(data.data() + p * 4 + 4, "hdr", 3) != 0) {
                continue;
            }
            // AmdGpu::BinaryInfo: the code length in bytes in bits 8-31 of +8, the hash at +0x10.
            const std::uint32_t length = dw(p + 2) >> 8;
            std::uint64_t hash;
            std::memcpy(&hash, data.data() + p * 4 + 0x10, sizeof(hash));
            const auto want = wanted.find(hash);
            if (want == wanted.end() || length / 4 != want->second) {
                continue;
            }
            for (size_t s = p - std::min<size_t>(p, 2); s > 0 && p - s < 0x10000; --s) {
                if (dw(s) != TokenMovVccHi || s + 1 >= dwords || s + (dw(s + 1) + 1) * 2 != p) {
                    continue;
                }
                if (s + want->second > dwords) {
                    break;
                }
                std::vector<std::uint32_t> code(want->second);
                std::memcpy(code.data(), data.data() + s * 4, code.size() * 4);
                std::scoped_lock lock{mutex};
                if (found.emplace(hash, std::move(code)).second) {
                    --remaining;
                }
                break;
            }
        }
    }
};

inline std::optional<std::vector<std::uint8_t>> ReadFile(const fs::path& path) {
    std::ifstream file{path, std::ios::binary};
    if (!file) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> data;
    file.seekg(0, std::ios::end);
    data.resize(size_t(file.tellg()));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(data.data()), std::streamsize(data.size()))) {
        return std::nullopt;
    }
    return data;
}

struct AssetEntry {
    std::string archive;
    std::uint64_t offset;
    std::uint32_t size;
    auto operator<=>(const AssetEntry&) const = default;
};

/// Asset id -> where it is, from an asset_archive/toc: magic 0x77af12af, the unpacked size, then a
/// zlib stream (not closed) holding a DAT1 block. Its sections: the archive files (24 bytes, the
/// name at +8), the asset ids (u64), their sizes (12 bytes: variants, size, first offset index)
/// and the offsets (8 bytes: archive index, offset). An asset with variants gets the first.
inline std::unordered_map<std::uint64_t, AssetEntry> ReadToc(std::span<const std::uint8_t> data) {
    std::unordered_map<std::uint64_t, AssetEntry> assets;
    const auto u32 = [](std::span<const std::uint8_t> d, size_t at) {
        std::uint32_t v = 0;
        if (at + 4 <= d.size()) {
            std::memcpy(&v, d.data() + at, 4);
        }
        return v;
    };
    if (data.size() < 8 || u32(data, 0) != 0x77af12af || u32(data, 4) > (64u << 20)) {
        return assets;
    }
    std::vector<std::uint8_t> block(u32(data, 4));
    mz_stream z{};
    if (mz_inflateInit(&z) != MZ_OK) {
        return assets;
    }
    z.next_in = data.data() + 8;
    z.avail_in = static_cast<unsigned>(data.size() - 8);
    z.next_out = block.data();
    z.avail_out = static_cast<unsigned>(block.size());
    const int status = mz_inflate(&z, MZ_SYNC_FLUSH);
    const bool whole = (status == MZ_OK || status == MZ_STREAM_END) && z.total_out == block.size();
    mz_inflateEnd(&z);
    if (!whole || block.size() < 16 || std::memcmp(block.data(), "1TAD", 4) != 0) {
        return assets;
    }
    std::span<const std::uint8_t> names, ids, sizes, offsets;
    const std::uint32_t sections = u32(block, 12);
    for (std::uint32_t i = 0; i < sections && 16 + 12 * (i + 1) <= block.size(); ++i) {
        const std::uint32_t key = u32(block, 16 + 12 * i), at = u32(block, 20 + 12 * i), n = u32(block, 24 + 12 * i);
        if (std::uint64_t(at) + n > block.size()) {
            return assets;
        }
        const std::span<const std::uint8_t> section{block.data() + at, n};
        if (key == 0x398abff0) {
            names = section;
        } else if (key == 0x506d7b8a) {
            ids = section;
        } else if (key == 0x65bcf461) {
            sizes = section;
        } else if (key == 0xdcd720b5) {
            offsets = section;
        }
    }
    std::vector<std::string> archives;
    for (size_t at = 0; at + 24 <= names.size(); at += 24) {
        const char* name = reinterpret_cast<const char*>(names.data() + at + 8);
        archives.emplace_back(name, strnlen(name, 16));
    }
    if (sizes.size() != ids.size() / 8 * 12) {
        return assets;
    }
    for (size_t i = 0; i < ids.size() / 8; ++i) {
        std::uint64_t id;
        std::memcpy(&id, ids.data() + 8 * i, 8);
        const std::uint32_t variants = u32(sizes, 12 * i), size = u32(sizes, 12 * i + 4), first = u32(sizes, 12 * i + 8);
        if (!variants || std::uint64_t(first) * 8 + 8 > offsets.size()) {
            continue;
        }
        const std::uint32_t archive = u32(offsets, 8 * first), offset = u32(offsets, 8 * first + 4);
        if (archive < archives.size()) {
            assets.try_emplace(id, AssetEntry{archives[archive], offset, size});
        }
    }
    return assets;
}

// The materialgraph assets, which hold the game's own shaders: asset_archive/layout.csv names
// each asset's archive file, offset and size (columns 11, 12 and 3; type in column 4) and its
// built file (column 1), named by asset id. `toc` (an update's, else empty) moves them.
inline std::vector<AssetEntry> MaterialGraphs(const fs::path& archive,
                                              const std::unordered_map<std::uint64_t, AssetEntry>& toc = {}) {
    const auto csv = ReadFile(archive / "layout.csv");
    if (!csv) {
        return {};
    }
    std::vector<AssetEntry> entries;
    std::vector<std::string> fields;
    std::string field;
    bool quoted = false;
    const auto row = [&] {
        fields.push_back(std::move(field));
        field.clear();
        if (fields.size() > 12 && fields[4] == "materialgraph") {
            try {
                if (toc.empty()) {
                    entries.push_back({fields[11], std::stoull(fields[12]), std::uint32_t(std::stoul(fields[3]))});
                } else {
                    const auto& built = fields[1];
                    const size_t slash = built.find_last_of("/\\") + 1, dot = built.find('.', slash);
                    const auto id = std::stoull(built.substr(slash, dot - slash), nullptr, 16);
                    if (const auto at = toc.find(id); at != toc.end()) {
                        entries.push_back(at->second);
                    }
                }
            } catch (...) {
            }
        }
        fields.clear();
    };
    for (const std::uint8_t c : *csv) {
        if (c == '"') {
            quoted = !quoted;
        } else if (c == ',' && !quoted) {
            fields.push_back(std::move(field));
            field.clear();
        } else if (c == '\n' && !quoted) {
            row();
        } else if (c != '\r') {
            field += char(c);
        }
    }
    std::ranges::sort(entries);
    entries.erase(std::unique(entries.begin(), entries.end()), entries.end());
    return entries;
}

// Finds the wanted shaders in the dump (with `update`, non-empty, over it as the PS4 merges them):
// the eboot's own, then the materialgraph assets'.
inline void FindShaders(const fs::path& game, Finder& shaders, unsigned threads, const fs::path& update = {}) {
    shaders.remaining = shaders.wanted.size();
    if (!shaders.remaining) {
        return;
    }
    // The update's file when it has one, else the game's.
    const auto merged = [&](const fs::path& relative) {
        std::error_code ec;
        return !update.empty() && fs::is_regular_file(update / relative, ec) ? update / relative : game / relative;
    };
    if (const auto eboot = ReadFile(merged("eboot.bin"))) {
        shaders.Scan(*eboot);
    }
    ++shaders.scanned;
    const fs::path archive = game / "asset_archive";
    std::vector<AssetEntry> entries;
    if (shaders.remaining) {
        std::unordered_map<std::uint64_t, AssetEntry> toc;
        if (const auto data = ReadFile(merged("asset_archive/toc"))) {
            toc = ReadToc(*data);
        }
        entries = MaterialGraphs(archive, toc);
        if (update.empty()) {
            // A dump with an update merged into it: its toc has moved the materialgraphs off the
            // places layout.csv gives. A plain one's toc lists only some of them, where layout.csv
            // has them: every layout.csv row then.
            auto plain = MaterialGraphs(archive);
            if (std::ranges::all_of(entries, [&](const AssetEntry& e) { return std::ranges::binary_search(plain, e); })) {
                entries = std::move(plain);
            }
        }
    }
    std::atomic<size_t> next{0};
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t) {
        pool.emplace_back([&] {
            std::map<std::string, std::ifstream> files;
            std::vector<std::uint8_t> packed, unpacked;
            for (size_t i = 0; shaders.remaining && (i = next++) < entries.size();) {
                const auto& e = entries[i];
                ++shaders.scanned;
                auto& file = files[e.archive];
                if (!file.is_open()) {
                    file.open(merged(fs::path{"asset_archive"} / e.archive), std::ios::binary);
                }
                if (e.size < 0x24 || e.size > (std::uint32_t{256} << 20)) {
                    continue;
                }
                packed.resize(e.size);
                if (!file.seekg(std::streamoff(e.offset)) ||
                    !file.read(reinterpret_cast<char*>(packed.data()), e.size)) {
                    file.clear();
                    continue;
                }
                std::uint32_t sizes[2];
                std::memcpy(sizes, packed.data() + 4, sizeof(sizes));
                const std::uint64_t size = std::uint64_t(sizes[0]) + sizes[1];
                if (size > (std::uint64_t{256} << 20)) {
                    continue;
                }
                unpacked.resize(size);
                if (Lz4Decompress(std::span{packed}.subspan(0x24), unpacked)) {
                    shaders.Scan(unpacked);
                }
            }
        });
    }
    for (auto& t : pool) {
        t.join();
    }
}

} // namespace RncDumpShaders
