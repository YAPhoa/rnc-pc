// SPDX-License-Identifier: GPL-2.0-or-later
// Guest occlusion query bookkeeping (gpu/shim/rnc_occlusion_state.h): the RNC_OCCLUSION modes,
// the {begin, end} pair layout the game sums, begin/end dump matching, the Vulkan query segments
// an interval collects across render passes and overlapping queries, and the query slot pool.
#undef NDEBUG // the checks are asserts; release builds define NDEBUG
#include "rnc_occlusion_state.h"

#include <cassert>
#include <cstdio>
#include <map>

using namespace RncOcclusion;

int main() {
    // Modes.
    assert(ParseMode(nullptr) == Mode::Exact && ParseMode("") == Mode::Exact);
    assert(ParseMode("1") == Mode::Exact && ParseMode("0") == Mode::Fake);
    assert(ParseMode("2") == Mode::Lagged && ParseMode("01") == Mode::Exact);

    // Pair layout: the game's sum (end - begin over the pairs) is the count, for 8 and 16 RBs.
    for (const uint32_t pairs : {8u, 16u}) {
        for (const uint64_t count : {0ull, 1ull, 12345ull, (1ull << 40) + 7}) {
            uint64_t slots[2 * MaxPairs] = {};
            PackResults(count, pairs, slots);
            const auto sum = GameSum(slots, pairs);
            assert(sum && *sum == count);
            for (uint32_t i = 0; i < 2 * pairs; ++i) {
                assert(slots[i] & ValidBit);
            }
            for (uint32_t i = 2 * pairs; i < 2 * MaxPairs; ++i) {
                assert(slots[i] == 0); // past the RBs: untouched
            }
        }
    }
    {
        // Bit 63 of a count cannot leak into the valid bit.
        uint64_t slots[2 * MaxPairs] = {};
        PackResults(ValidBit | 5, 8, slots);
        assert(*GameSum(slots, 8) == 5);
    }
    {
        // Not ready until every slot is valid: the cleared results, then a half-written one.
        uint64_t slots[2 * MaxPairs] = {};
        assert(!GameSum(slots, 8));
        PackResults(99, 8, slots);
        slots[1] &= ~ValidBit;
        assert(!GameSum(slots, 8));
        slots[1] |= ValidBit;
        assert(*GameSum(slots, 8) == 99);
        slots[15] = 0; // the last RB's end
        assert(!GameSum(slots, 8));
    }

    // One query: begin dump at the results, a draw, end dump at results + 8.
    {
        Tracker t;
        assert(!t.AnyOpen() && !t.SegmentActive() && !t.EndSegment());
        auto d = t.Dump(0x1000);
        assert(!d.end && !d.closed && d.dropped.empty() && t.AnyOpen());
        t.BeginSegment(7);
        assert(t.SegmentActive());
        const auto ended = t.EndSegment();
        assert(ended && ended->first == 7 && ended->second == 1 && !t.SegmentActive());
        d = t.Dump(0x1008);
        assert(d.end && d.closed && d.closed->address == 0x1000);
        assert(d.closed->slots == std::vector<uint32_t>{7} && !t.AnyOpen());
    }
    // Results only 8-aligned: the end dump still matches its begin, not its own bit 3.
    {
        Tracker t;
        t.Dump(0x2008);
        const auto d = t.Dump(0x2010);
        assert(d.end && d.closed->address == 0x2008);
    }
    // The query's draws span render passes: one segment per pass, both counted.
    {
        Tracker t;
        t.Dump(0x1000);
        t.BeginSegment(1);
        t.EndSegment(); // EndRendering
        t.BeginSegment(2);
        t.EndSegment();
        const auto d = t.Dump(0x1008);
        assert((d.closed->slots == std::vector<uint32_t>{1, 2}));
    }
    // Overlapping queries: a segment counts for every query open during it.
    {
        Tracker t;
        t.Dump(0x1000);
        t.BeginSegment(1);
        t.EndSegment(); // before the next dump
        t.Dump(0x2000);
        t.BeginSegment(2);
        const auto ended = t.EndSegment();
        assert(ended->second == 2);
        auto d = t.Dump(0x1008);
        assert(d.closed->address == 0x1000 && (d.closed->slots == std::vector<uint32_t>{1, 2}));
        t.BeginSegment(3);
        assert(t.EndSegment()->second == 1);
        d = t.Dump(0x2008);
        assert(d.closed->address == 0x2000 && (d.closed->slots == std::vector<uint32_t>{2, 3}));
    }
    // Begun again without an end: the old run is dropped, the new one counts alone.
    {
        Tracker t;
        t.Dump(0x1000);
        t.BeginSegment(1);
        t.EndSegment();
        auto d = t.Dump(0x1000);
        assert(!d.end && d.dropped.size() == 1 && d.dropped[0].slots == std::vector<uint32_t>{1});
        assert(t.OpenCount() == 1);
        d = t.Dump(0x1008);
        assert(d.end && d.closed->slots.empty());
    }
    // Queries that never end: past MaxOpen the oldest is dropped.
    {
        Tracker t;
        for (uint64_t i = 0; i < Tracker::MaxOpen; ++i) {
            assert(t.Dump(0x10000 + i * 0x100).dropped.empty());
        }
        const auto d = t.Dump(0x90000);
        assert(d.dropped.size() == 1 && d.dropped[0].address == 0x10000);
        assert(t.OpenCount() == Tracker::MaxOpen);
        assert(!t.Dump(0x10008).end); // its end is now a begin of its own
    }
    // The command thread and the recording side classify the same dump stream alike.
    {
        Tracker cp, rec;
        const uint64_t stream[] = {0x1000, 0x2000, 0x1008, 0x3000, 0x3000, 0x3008, 0x2008, 0x5008};
        for (const uint64_t address : stream) {
            assert(cp.Dump(address).end == rec.Dump(address).end);
        }
    }

    // Slots: taken lowest first, shared ones freed after their last reader.
    {
        Slots s;
        assert(!s.Take() && s.Capacity() == 0);
        s.Grow(4);
        assert(s.Capacity() == 4 && s.FreeCount() == 4);
        const uint32_t a = *s.Take(), b = *s.Take();
        assert(a == 0 && b == 1);
        s.Ref(a, 2);
        assert(!s.Unref(a) && s.Unref(a));
        s.Give(a);
        s.Ref(b, 1);
        assert(s.Unref(b));
        s.Give(b);
        assert(s.FreeCount() == 4);
        assert(s.Unref(*s.Take())); // never referenced: free at once
        s.Grow(2);
        assert(s.Capacity() == 6);
    }

    // A frame of the game (Process Queries, then Finalize Queries): per glow a visible-area
    // query and a depth-tested one, each one draw; counts from the Vulkan queries reach the game
    // through the pair layout.
    {
        Tracker t;
        Slots s;
        s.Grow(16);
        std::map<uint32_t, uint64_t> samples; // what each Vulkan query counted
        std::map<uint64_t, uint64_t> results; // what the game reads per results address
        uint64_t next_count = 100;
        const auto draw = [&] {
            if (t.AnyOpen() && !t.SegmentActive()) {
                const uint32_t slot = *s.Take();
                t.BeginSegment(slot);
                samples[slot] = next_count;
                next_count += 100;
            }
        };
        const auto dump = [&](uint64_t address) {
            if (const auto ended = t.EndSegment()) {
                s.Ref(ended->first, ended->second);
            }
            auto d = t.Dump(address);
            if (d.closed) {
                uint64_t count = 0;
                for (const uint32_t slot : d.closed->slots) {
                    count += samples[slot];
                    if (s.Unref(slot)) {
                        s.Give(slot);
                    }
                }
                uint64_t slots[2 * MaxPairs] = {};
                PackResults(count, 8, slots);
                results[d.closed->address] = *GameSum(slots, 8);
            }
        };
        for (uint64_t glow = 0; glow < 4; ++glow) {
            for (uint64_t query = 0; query < 2; ++query) {
                const uint64_t address = 0x8000 + glow * 0x200 + query * 0x100;
                dump(address);
                draw();
                dump(address + 8);
            }
        }
        assert(results.size() == 8 && s.FreeCount() == 16);
        assert(results[0x8000] == 100 && results[0x8100] == 200 && results[0x8700] == 800);
    }

    // A glow's pair (0x16e6160 reads visible / area, unclamped): the area query (depth test off)
    // in one pass, the visible one split over two passes. Each segment's samples reach only its
    // own query, so visible / area is the drawn fraction and never above 1.
    {
        Tracker t;
        std::map<uint32_t, uint64_t> samples{{1, 400}, {2, 150}, {3, 90}}; // area 400, visible 240
        std::map<uint64_t, uint64_t> read;
        const auto dump = [&](uint64_t address) {
            t.EndSegment();
            if (auto d = t.Dump(address); d.closed) {
                uint64_t count = 0;
                for (const uint32_t slot : d.closed->slots) {
                    count += samples[slot];
                }
                uint64_t slots[2 * MaxPairs] = {};
                PackResults(count, 8, slots);
                read[d.closed->address] = *GameSum(slots, 8);
            }
        };
        dump(0xa000);
        t.BeginSegment(1);
        dump(0xa008);
        dump(0xa100);
        t.BeginSegment(2);
        t.EndSegment(); // render pass ends mid-query
        t.BeginSegment(3);
        dump(0xa108);
        assert(read[0xa000] == 400 && read[0xa100] == 240 && read[0xa100] <= read[0xa000]);
    }

    // RNC_DEBUG=1 draw notes reach only the queries open at the draw, and the last one stays.
    {
        Tracker t;
        t.NoteDraw({.samples = 4}); // no query open
        t.Dump(0xb000);
        t.NoteDraw({.samples = 1, .depth_test = true});
        t.Dump(0xb100);
        t.NoteDraw({.samples = 2});
        const auto first = t.Dump(0xb008);
        const auto second = t.Dump(0xb108);
        assert(first.closed && first.closed->draws == 2 && first.closed->note.samples == 2);
        assert(second.closed && second.closed->draws == 1 && !second.closed->note.depth_test);
    }

    std::printf("occlusion: all checks passed\n");
    return 0;
}
