// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: the bookkeeping of guest occlusion queries (video_core/renderer_vulkan/rnc_occlusion.cpp),
// without Vulkan so that tests/test_occlusion.cpp runs it.
//
// PS4 contract (GCN DB, Gnm DrawCommandBuffer::writeOcclusionQuery): EVENT_WRITE ZPASS_DONE with
// event PIXEL_PIPE_STAT_DUMP makes each render backend (8, 16 on a PS4 Pro) write its 64-bit
// z-pass sample counter with bit 63 (valid) set to address + 16 * rb. The query's begin dump goes
// to its results, the end dump to results + 8, so each RB holds a {begin, end} pair. The game
// clears the results, waits until every slot has bit 63 and sums end - begin over the pairs.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace RncOcclusion {

/// RNC_OCCLUSION: 0 = the old fake (every query reads as visible), 2 = lagged (the count of the
/// query's last finished run, written at once), unset or anything else = exact (the count of this
/// run, written once the GPU finished it).
enum class Mode { Fake, Exact, Lagged };

inline Mode ParseMode(const char* env) {
    if (env && env[0] == '0' && env[1] == '\0') {
        return Mode::Fake;
    }
    if (env && env[0] == '2' && env[1] == '\0') {
        return Mode::Lagged;
    }
    return Mode::Exact;
}

inline constexpr uint64_t ValidBit = 1ull << 63;
inline constexpr uint32_t MaxPairs = 16;

/// The dump layout reading `count` samples: pair 0 {valid, valid | count}, every other pair
/// {valid, valid}. The game's end - begin sum then gives `count` (bit 63 cancels).
inline void PackResults(uint64_t count, uint32_t pairs, uint64_t* out) {
    pairs = std::clamp<uint32_t>(pairs, 1, MaxPairs);
    for (uint32_t i = 0; i < pairs; ++i) {
        out[2 * i] = ValidBit;
        out[2 * i + 1] = ValidBit | (i == 0 ? count & ~ValidBit : 0);
    }
}

/// What the game reads from `pairs` {begin, end} pairs: nothing until every slot is valid, then
/// the sum of end - begin (1.00 0x17b2700, 1.09 0x171e6a0).
inline std::optional<uint64_t> GameSum(const uint64_t* slots, uint32_t pairs) {
    uint64_t all = ValidBit;
    for (uint32_t i = 0; i < 2 * pairs; ++i) {
        all &= slots[i];
    }
    if (!(all & ValidBit)) {
        return std::nullopt;
    }
    uint64_t sum = 0;
    for (uint32_t i = 0; i < pairs; ++i) {
        sum += slots[2 * i + 1] - slots[2 * i];
    }
    return sum;
}

/// RNC_DEBUG=1: what the renderer made of the last guest draw a query counted.
struct DrawNote {
    uint8_t samples = 0;        ///< the pipeline's rasterization samples
    uint8_t depth_samples = 0;  ///< the depth attachment's samples (1 when none is attached)
    uint8_t guest_samples = 0;  ///< the guest depth buffer's samples
    uint8_t colors = 0;         ///< colour attachments
    bool pixel_shader = false;
    bool depth_attached = false;
    bool depth_test = false;    ///< the Vulkan depth test as recorded (dynamic state)
    uint8_t depth_func = 0;     ///< its vk::CompareOp (6 = greater or equal: reversed Z)
    uint32_t vs = 0;            ///< vertex shader hash (low bits)
};

/// A guest query: from its begin dump to its end dump, and the Vulkan queries that counted it.
struct Interval {
    uint64_t address = 0; ///< the results (the begin dump's address)
    std::vector<uint32_t> slots;
    uint32_t draws = 0; ///< guest draws while it was open (RNC_DEBUG=1 only)
    DrawNote note;      ///< the last of them (RNC_DEBUG=1 only)
};

/// Guest query intervals and the Vulkan query segments that count them. A command buffer can have
/// one occlusion query active at a time, and a query begun in a render pass must end in it; the
/// renderer splits passes where the guest has one. So a segment is one Vulkan query, active from
/// the first guest draw after a change (a dump, a new render pass) to the next change, and its
/// count goes to every interval open during it. The caller ends the active segment before Dump.
class Tracker {
public:
    static constexpr size_t MaxOpen = 64; ///< begun and never ended: the oldest is dropped

    struct Dumped {
        bool end = false;
        std::optional<Interval> closed;   ///< the interval this end dump finished
        std::vector<Interval> dropped;    ///< intervals that will never end (begun again, too many)
    };

    /// A ZPASS_DONE dump at `address`: the end of the interval begun at address - 8, else a begin.
    /// A begin at the address of an open interval starts that query again.
    Dumped Dump(uint64_t address) {
        Dumped out;
        for (size_t i = 0; i < open.size(); ++i) {
            if (open[i].address + 8 == address) {
                out.end = true;
                out.closed = std::move(open[i]);
                open.erase(open.begin() + i);
                return out;
            }
        }
        for (size_t i = 0; i < open.size(); ++i) {
            if (open[i].address == address) {
                out.dropped.push_back(std::move(open[i]));
                open.erase(open.begin() + i);
                break;
            }
        }
        if (open.size() >= MaxOpen) {
            out.dropped.push_back(std::move(open.front()));
            open.erase(open.begin());
        }
        open.push_back({address, {}, 0, {}});
        return out;
    }

    [[nodiscard]] bool AnyOpen() const noexcept {
        return !open.empty();
    }
    [[nodiscard]] size_t OpenCount() const noexcept {
        return open.size();
    }
    [[nodiscard]] bool SegmentActive() const noexcept {
        return segment.has_value();
    }

    /// RNC_DEBUG=1: a guest draw while queries are open.
    void NoteDraw(const DrawNote& note) {
        for (auto& interval : open) {
            ++interval.draws;
            interval.note = note;
        }
    }

    /// A Vulkan query now counts for the open intervals.
    void BeginSegment(uint32_t slot) {
        segment = slot;
    }

    /// Ends the active segment: its slot and the number of intervals that read it (each one
    /// adds it to its count).
    std::optional<std::pair<uint32_t, uint32_t>> EndSegment() {
        if (!segment) {
            return std::nullopt;
        }
        const uint32_t slot = *segment;
        segment.reset();
        for (auto& interval : open) {
            interval.slots.push_back(slot);
        }
        return std::pair{slot, static_cast<uint32_t>(open.size())};
    }

private:
    std::vector<Interval> open;
    std::optional<uint32_t> segment;
};

/// Query slots: free ones, and per slot how many intervals still have to read it. Not locked.
class Slots {
public:
    [[nodiscard]] uint32_t Capacity() const noexcept {
        return static_cast<uint32_t>(refs.size());
    }

    /// Adds slots [Capacity, Capacity + count) as free.
    void Grow(uint32_t count) {
        const uint32_t first = Capacity();
        refs.resize(first + count, 0);
        for (uint32_t i = first + count; i-- > first;) {
            free.push_back(i);
        }
    }

    /// A free slot (lowest first after Grow), or none.
    std::optional<uint32_t> Take() {
        if (free.empty()) {
            return std::nullopt;
        }
        const uint32_t slot = free.back();
        free.pop_back();
        return slot;
    }

    void Ref(uint32_t slot, uint32_t count) {
        refs[slot] += count;
    }

    /// One reader is done; true when none is left (the caller resets the query, then Give()s it).
    bool Unref(uint32_t slot) {
        return refs[slot] == 0 || --refs[slot] == 0;
    }

    void Give(uint32_t slot) {
        refs[slot] = 0;
        free.push_back(slot);
    }

    [[nodiscard]] size_t FreeCount() const noexcept {
        return free.size();
    }

private:
    std::vector<uint32_t> refs;
    std::vector<uint32_t> free;
};

} // namespace RncOcclusion
