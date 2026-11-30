// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: guest occlusion queries (rnc_occlusion.h).

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <optional>
#include <unordered_map>

#include "core/memory.h"
#include "rnc_toggles.h"
#include "video_core/renderer_vulkan/rnc_occlusion.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

extern "C" int rnc_debug_mode(void); // gpu/rnc_gpu.h

namespace Vulkan {

namespace {
constexpr u32 PoolSize = 1024;
constexpr u32 MaxPools = 16; ///< 16384 queries in flight; past that the open queries miss draws
constexpr size_t MaxLastCounts = 4096;

/// One u64 of guest memory, as a fence is written (it may be write-protected for page tracking).
void PutGuest(VAddr address, u64 value) {
    void* pointer = reinterpret_cast<void*>(address);
    if (!Core::Memory::Instance()->TryWriteBacking(pointer, &value, sizeof(value))) {
        std::memcpy(pointer, &value, sizeof(value));
    }
}

/// The dump of `count` samples into the results at `address` (rnc_occlusion_state.h). Pair 0's
/// end goes last, and first without the valid bit: should the 8-byte store tear, the game never
/// sees bit 63 beside an old count.
void WriteResults(VAddr address, u32 pairs, u64 count) {
    std::array<u64, 2 * RncOcclusion::MaxPairs> slots;
    pairs = std::clamp<u32>(pairs, 1, RncOcclusion::MaxPairs);
    RncOcclusion::PackResults(count, pairs, slots.data());
    PutGuest(address, slots[0]);
    for (u32 i = 2; i < 2 * pairs; ++i) {
        PutGuest(address + i * sizeof(u64), slots[i]);
    }
    PutGuest(address + sizeof(u64), slots[1] & ~RncOcclusion::ValidBit);
    PutGuest(address + sizeof(u64), slots[1]);
}
} // namespace

struct OcclusionQueries::Shared {
    vk::Device device;
    RncOcclusion::Mode mode;
    std::mutex mutex; ///< slots, pools, last_counts
    RncOcclusion::Slots slots;
    std::array<vk::QueryPool, MaxPools> pools{}; ///< released with the device
    u32 num_pools = 0;
    std::unordered_map<VAddr, u64> last_counts; ///< lagged mode: results address -> last count

    // RNC_DEBUG=1 report (every 5 s): guest queries ended, results written to the guest, Vulkan
    // queries used, queries that saw samples, unreadable Vulkan queries, lagged writes, and the
    // time from the end dump to the written result.
    std::atomic<u64> queries{0}, written{0}, segments{0}, visible{0}, unread{0}, lagged{0},
        latency_ns{0};
    u64 report_frame = 0;
    u32 records = 0; ///< per-query lines printed in this report window
    std::chrono::steady_clock::time_point report_time = std::chrono::steady_clock::now();

    /// A free query slot and its pool, growing the pools when none is free.
    std::optional<std::pair<u32, vk::QueryPool>> Take() {
        std::scoped_lock lk{mutex};
        auto slot = slots.Take();
        if (!slot && num_pools < MaxPools) {
            const vk::QueryPoolCreateInfo info = {
                .queryType = vk::QueryType::eOcclusion,
                .queryCount = PoolSize,
            };
            const auto [result, pool] = device.createQueryPool(info);
            if (result != vk::Result::eSuccess) {
                return std::nullopt;
            }
            device.resetQueryPool(pool, 0, PoolSize);
            pools[num_pools++] = pool;
            slots.Grow(PoolSize);
            slot = slots.Take();
        }
        if (!slot) {
            return std::nullopt;
        }
        return std::pair{*slot, pools[*slot / PoolSize]};
    }

    /// Priority thread, once the GPU finished the interval's last command buffer: sums its
    /// queries, frees those no other interval reads, and writes the guest's results.
    void Collect(const RncOcclusion::Interval& interval, u32 pairs, bool write,
                 std::chrono::steady_clock::time_point ended) {
        u64 count = 0;
        {
            std::scoped_lock lk{mutex};
            for (const u32 slot : interval.slots) {
                const vk::QueryPool pool = pools[slot / PoolSize];
                const u32 index = slot % PoolSize;
                u64 value = 0;
                // No wait flag: the command buffer is done, and a query that never ended must not
                // hang this thread (the presenter's readbacks wait behind it).
                const vk::Result result =
                    device.getQueryPoolResults(pool, index, 1, sizeof(value), &value, sizeof(value),
                                               vk::QueryResultFlagBits::e64);
                if (result == vk::Result::eSuccess) {
                    count += value;
                } else {
                    unread.fetch_add(1, std::memory_order_relaxed);
                }
                if (slots.Unref(slot)) {
                    device.resetQueryPool(pool, index, 1);
                    slots.Give(slot);
                }
            }
            if (interval.address != 0 && pairs != 0 && mode == RncOcclusion::Mode::Lagged) {
                if (last_counts.size() >= MaxLastCounts) {
                    last_counts.clear();
                }
                last_counts[interval.address] = count;
            }
        }
        if (interval.address == 0 || pairs == 0) {
            return; // a dropped query or a stray Vulkan query: nothing to report
        }
        queries.fetch_add(1, std::memory_order_relaxed);
        visible.fetch_add(count != 0, std::memory_order_relaxed);
        Record(interval, count); // priority thread only
        if (write) {
            WriteResults(interval.address, pairs, count);
            written.fetch_add(1, std::memory_order_relaxed);
            latency_ns.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now() - ended)
                                     .count(),
                                 std::memory_order_relaxed);
        }
        Report();
    }

    /// RNC_DEBUG=1: the first 64 queries of each report window, in end order (R&C's glows: the
    /// area query, depth test off, then the visible one), with the last draw each one counted.
    void Record(const RncOcclusion::Interval& interval, u64 count) {
        static const bool on = rnc_debug_mode() != 0;
        if (!on || records >= 64) {
            return;
        }
        ++records;
        const auto& n = interval.note;
        std::printf("GPU: occlusion query %#llx: %llu samples, %u draws; last draw: %u samples "
                    "(depth attachment %s %u, guest depth %u), %u colour, pixel shader %s, "
                    "Vulkan depth test %s op %u, vs %08x\n",
                    static_cast<unsigned long long>(interval.address),
                    static_cast<unsigned long long>(count), interval.draws, n.samples,
                    n.depth_attached ? "yes" : "no", n.depth_samples, n.guest_samples, n.colors,
                    n.pixel_shader ? "yes" : "no", n.depth_test ? "on" : "off", n.depth_func, n.vs);
    }

    /// RNC_DEBUG=1: per-frame rates every 5 s (priority thread).
    void Report() {
        static const bool on = rnc_debug_mode() != 0;
        if (!on) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now - report_time < std::chrono::seconds(5)) {
            return;
        }
        const u64 frame = RncStats::gpu_frames.load(std::memory_order_relaxed);
        const double frames = double(std::max<u64>(frame - report_frame, 1));
        const u64 q = queries.exchange(0), w = written.exchange(0), s = segments.exchange(0),
                  v = visible.exchange(0), u = unread.exchange(0), l = lagged.exchange(0),
                  ns = latency_ns.exchange(0);
        std::printf("GPU: occlusion %.1f queries/frame, %.1f written/frame (%.1f lagged), "
                    "%.2f Vulkan queries/query, %.1f visible/frame, result %.2f ms after the end "
                    "dump, %llu unread\n",
                    q / frames, w / frames, l / frames, q ? double(s) / q : 0.0, v / frames,
                    w ? ns / 1e6 / w : 0.0, static_cast<unsigned long long>(u));
        records = 0;
        report_frame = frame;
        report_time = now;
    }
};

RncOcclusion::Mode OcclusionQueries::ChooseMode(const Instance& instance) {
    auto mode = RncOcclusion::ParseMode(std::getenv("RNC_OCCLUSION"));
    const char* why = "RNC_OCCLUSION=0";
    if (mode != RncOcclusion::Mode::Fake && !instance.IsHostQueryResetSupported()) {
        mode = RncOcclusion::Mode::Fake; // query slots are reset from the host after reading
        why = "no hostQueryReset";
    }
    const bool precise = instance.IsOcclusionQueryPreciseSupported();
    switch (mode) {
    case RncOcclusion::Mode::Fake:
        std::printf("GPU: occlusion queries fake (%s): every query reads as visible\n", why);
        break;
    case RncOcclusion::Mode::Exact:
        std::printf("GPU: occlusion queries exact (%s counts)\n", precise ? "precise" : "approximate");
        break;
    case RncOcclusion::Mode::Lagged:
        std::printf("GPU: occlusion queries lagged (%s counts, RNC_OCCLUSION=2)\n",
                    precise ? "precise" : "approximate");
        break;
    }
    return mode;
}

OcclusionQueries::OcclusionQueries(const Instance& instance, Scheduler& scheduler_,
                                   RncOcclusion::Mode mode_)
    : scheduler{scheduler_}, mode{mode_}, precise{instance.IsOcclusionQueryPreciseSupported()},
      shared{std::make_shared<Shared>()} {
    shared->device = instance.GetDevice();
    shared->mode = mode;
    debug = rnc_debug_mode() != 0;
}

OcclusionQueries::~OcclusionQueries() = default;

OcclusionQueries::Packet OcclusionQueries::OnDump(VAddr address, u32 pairs) {
    Packet packet{address, pairs, 1};
    const auto dumped = cp_tracker.Dump(address);
    if (!dumped.end) {
        return packet;
    }
    if (mode == RncOcclusion::Mode::Lagged) {
        std::optional<u64> last;
        {
            std::scoped_lock lk{shared->mutex};
            const auto it = shared->last_counts.find(address - 8);
            if (it != shared->last_counts.end()) {
                last = it->second;
            }
        }
        if (last) {
            // The game clears the results before the begin, so they can be written now.
            WriteResults(address - 8, pairs, *last);
            shared->lagged.fetch_add(1, std::memory_order_relaxed);
            shared->written.fetch_add(1, std::memory_order_relaxed);
            packet.write = 0;
            return packet;
        }
    }
    flush_wanted = true;
    return packet;
}

void OcclusionQueries::Dump(const Packet& packet) {
    EndSegment();
    auto dumped = tracker.Dump(packet.address);
    for (auto& dropped : dumped.dropped) {
        Retire(std::move(dropped), 0, false);
    }
    if (dumped.closed) {
        Retire(std::move(*dumped.closed), packet.pairs, packet.write != 0);
    }
}

void OcclusionQueries::BeginSegment() {
    const auto taken = shared->Take();
    if (!taken) {
        if (!out_of_slots_logged) {
            out_of_slots_logged = true;
            std::printf("GPU: occlusion queries: no free query; open queries miss draws\n");
        }
        return;
    }
    const auto [slot, pool] = *taken;
    tracker.BeginSegment(slot);
    shared->segments.fetch_add(1, std::memory_order_relaxed);
    const vk::QueryControlFlags flags =
        precise ? vk::QueryControlFlagBits::ePrecise : vk::QueryControlFlags{};
    scheduler.Record([pool, index = slot % PoolSize, flags](vk::CommandBuffer cmdbuf) {
        cmdbuf.beginQuery(pool, index, flags);
    });
}

void OcclusionQueries::EndSegment() {
    const auto ended = tracker.EndSegment();
    if (!ended) {
        return;
    }
    const auto [slot, readers] = *ended;
    const vk::QueryPool pool = shared->pools[slot / PoolSize]; // set before the slot was taken
    scheduler.Record([pool, index = slot % PoolSize](vk::CommandBuffer cmdbuf) {
        cmdbuf.endQuery(pool, index);
    });
    {
        std::scoped_lock lk{shared->mutex};
        shared->slots.Ref(slot, std::max<u32>(readers, 1));
    }
    if (readers == 0) {
        Retire({0, {slot}}, 0, false); // no open query: only freed
    }
}

void OcclusionQueries::Retire(RncOcclusion::Interval interval, u32 pairs, bool write) {
    // The command buffer recording now holds the interval's last query: the priority thread waits
    // for its tick, then reads (Scheduler::DeferPriorityOperation). Nothing waits here.
    scheduler.DeferPriorityOperation(
        [shared = shared, interval = std::move(interval), pairs, write,
         ended = std::chrono::steady_clock::now()] { shared->Collect(interval, pairs, write, ended); });
}

} // namespace Vulkan
