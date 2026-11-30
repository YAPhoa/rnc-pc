// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: guest occlusion queries counted by Vulkan occlusion queries, so the game reads the
// samples its draws really passed instead of shadPS4's fake "every query visible" counts (which
// drew the fires' glow sprites through foliage). The PS4 contract and the bookkeeping are in
// gpu/shim/rnc_occlusion_state.h. RNC_OCCLUSION=0 keeps the fake, =2 the lagged mode.
//
// Threads: OnDump and TakeFlushWanted on the GPU command thread; Dump, BeforeDraw and
// EndSegment where the draws are recorded (the draw recording thread, in order with the draws, or
// the command thread); results are read and written to guest memory on the scheduler's priority
// thread once the GPU has finished the command buffer that counted them.

#pragma once

#include <atomic>
#include <memory>

#include "common/types.h"
#include "rnc_occlusion_state.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

class Instance;
class Scheduler;

class OcclusionQueries {
public:
    /// The mode for this run: RNC_OCCLUSION, or Fake when the device cannot reset queries from the
    /// host. Logs it once.
    static RncOcclusion::Mode ChooseMode(const Instance& instance);

    OcclusionQueries(const Instance& instance, Scheduler& scheduler, RncOcclusion::Mode mode);
    ~OcclusionQueries();

    /// A dump handed to the recording side (Rasterizer::RunInOrder).
    struct Packet {
        u64 address;
        u32 pairs; ///< RBs that write a pair: 8, 16 in PS4 Pro mode
        u32 write; ///< the result is written to the guest once counted (else it was written already)
    };

    /// Command thread: a ZPASS_DONE dump at `address`. In lagged mode an end dump whose query has a
    /// finished count writes that count now.
    Packet OnDump(VAddr address, u32 pairs);

    /// Command thread, after each guest submission: a query result waits for its command buffer
    /// to be submitted (the game spins on it until then).
    bool TakeFlushWanted() {
        const bool wanted = flush_wanted;
        flush_wanted = false;
        return wanted;
    }

    /// Recording side, in order with the draws: the dump OnDump classified.
    void Dump(const Packet& packet);

    /// Recording side: RNC_DEBUG=1 and a guest query is open, so BeforeDraw wants a DrawNote.
    [[nodiscard]] bool WantsNote() const noexcept {
        return debug && tracker.AnyOpen();
    }

    /// Recording side, after Scheduler::BeginRendering for a guest draw: a Vulkan query counts it
    /// when a guest query is open.
    void BeforeDraw(const RncOcclusion::DrawNote* note = nullptr) {
        if (!tracker.AnyOpen()) {
            return;
        }
        if (note) {
            tracker.NoteDraw(*note);
        }
        if (!tracker.SegmentActive()) {
            BeginSegment();
        }
    }

    /// Scheduler, before it ends a render pass (and before a dump changes the open queries).
    void EndSegment();

private:
    struct Shared;

    void BeginSegment();
    void Retire(RncOcclusion::Interval interval, u32 pairs, bool write);

    Scheduler& scheduler;
    RncOcclusion::Mode mode;
    bool precise = false;
    bool debug = false; ///< RNC_DEBUG=1: per-query records
    std::shared_ptr<Shared> shared; ///< also held by the pending result reads
    RncOcclusion::Tracker tracker;    ///< recording side
    RncOcclusion::Tracker cp_tracker; ///< command thread: tells begin from end dumps
    bool flush_wanted = false;        ///< command thread
    bool out_of_slots_logged = false;
};

} // namespace Vulkan
