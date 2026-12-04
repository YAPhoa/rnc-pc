// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <chrono>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <shared_mutex>
#include <variant>
#include <boost/container/static_vector.hpp>
#include <tsl/robin_map.h>
#include "shader_recompiler/profile.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/specialization.h"
#include "video_core/renderer_vulkan/vk_compute_pipeline.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_resource_pool.h"
#include "video_core/renderer_vulkan/vk_async_compiler.h"

template <>
struct std::hash<vk::ShaderModule> {
    std::size_t operator()(const vk::ShaderModule& module) const noexcept {
        return std::hash<size_t>{}(reinterpret_cast<size_t>((VkShaderModule)module));
    }
};

namespace AmdGpu {
class Liverpool;
}

namespace Serialization {
struct Archive;
}

namespace Shader {
struct Info;
}

namespace Vulkan {

class Instance;
class Scheduler;
class ShaderCache;
struct AsyncShaderCompilation;
struct AsyncGraphicsCompilation;
struct AsyncComputeCompilation;
struct RncPipelineList; // rnc: rnc_prebuild.cpp

struct Program {
    struct Module {
        vk::ShaderModule module;
        Shader::StageSpecialization spec;
    };
    static constexpr size_t MaxPermutations = 8;
    using ModuleList = boost::container::small_vector<Module, MaxPermutations>;

    Shader::Info info;
    ModuleList modules{};
    size_t last_used = 0; ///< rnc: permutation of the previous lookup, compared first
    /// rnc: `info` as translated, for draw-preparation workers (they must not read `info`,
    /// whose user data the GPU thread rewrites every draw). Guarded by programs_mutex.
    std::unique_ptr<Shader::Info> info_template;
    /// rnc: async builds in flight: the initial one alone, then permutations side by side,
    /// each at its own index.
    boost::container::small_vector<std::shared_ptr<AsyncShaderCompilation>, 2> pending;
    bool compilation_failed = false;
    std::vector<Shader::StageSpecialization> failed_permutations;
    /// rnc: an async build failed; the next lookup builds it once on the GPU thread.
    bool retry_initial = false;
    std::vector<Shader::StageSpecialization> retry_permutations;
    /// rnc: GPU frame of the first draw skipped because no build could be queued.
    u64 skipped_since = ~u64{};
    /// rnc: permutations (bit = index) whose rebuild record is saved (RecordPermutation).
    mutable std::atomic<u64> recorded{0};

    Program() = default;
    Program(Shader::HwStage stage, Shader::SwStage l_stage, Shader::ShaderParams params)
        : info{stage, l_stage, params} {}

    void AddPermut(vk::ShaderModule module, Shader::StageSpecialization&& spec) {
        modules.emplace_back(module, std::move(spec));
    }

    void InsertPermut(vk::ShaderModule module, Shader::StageSpecialization&& spec,
                      size_t perm_idx) {
        modules.resize(std::max(modules.size(), perm_idx + 1)); // <-- beware of realloc
        modules[perm_idx] = {module, std::move(spec)};
    }
};

struct DrawIndirectParams {
    u16 vertex_sgpr_offset;
    u32 instance_sgpr_offset;
};

} // namespace Vulkan

namespace AmdGpu {
union Regs;
}

namespace Vulkan {

/// rnc: state of one graphics/compute pipeline selection. The GPU thread owns one
/// (PipelineCache::sel); draw-preparation workers use their own with their register copies.
struct PipelineSelection {
    const AmdGpu::Regs* regs{};
    std::array<Shader::RuntimeInfo, MaxShaderStages> runtime_infos{};
    std::array<const Shader::Info*, MaxShaderStages> infos{};
    std::array<vk::ShaderModule, MaxShaderStages> modules{};
    std::optional<Shader::Gcn::FetchShaderData> fetch_shader{};
    GraphicsPipelineKey graphics_key{};
    bool compilation_pending = false;
    DrawIndirectParams draw_indirect_params{};
    struct PrepWorker* worker{}; ///< set: read-only selection for a draw-preparation worker
};

/// rnc: a draw-preparation worker's own program state (see vk_draw_prep.h).
struct PrepWorker {
    struct Stage {
        const Program* program;
        u64 hash;
        Shader::HwStage hw_stage;
        VAddr pgm_base;
        const std::vector<u32>* flat;
    };
    // Node-based: stages keep pointers to these Infos while later stages are inserted.
    std::unordered_map<const Program*, Shader::Info> infos;
    boost::container::static_vector<Stage, MaxShaderStages> stages;
    bool failed = false;
};

struct PreparedDraw;

class PipelineCache {
public:
    explicit PipelineCache(const Instance& instance, Scheduler& scheduler,
                           AmdGpu::Liverpool* liverpool, u32 sparse_page_shift);
    ~PipelineCache();

    /// Loads the pipelines of earlier sessions. rnc: called by the presenter once the window
    /// can show a loading screen; `progress(done, total)` follows the pipelines read.
    void WarmUp(const std::function<void(u32 done, u32 total)>& progress = {});
    /// rnc: the same load on low-priority threads while the game runs; the GPU thread takes
    /// the results a few at a time (PumpWarmUp). False when it cannot (zip archive store).
    bool StartBackgroundWarmUp();
    void StartOnDemand();
    /// rnc: before the warm-up: translates the shaders of the shipped pipeline list
    /// (rnc_prebuild.cpp) that this cache lacks, from the player's dump, into the cache.
    /// `progress(done, total)` follows the shaders; the number of shaders built is returned.
    u32 Prebuild(const std::function<void(u32 done, u32 total)>& progress = {});
    /// rnc: level `level` (the game's LevelEnum) starts loading: its section of the shipped
    /// pipeline list builds on worker threads (rnc_prebuild.cpp), then its pipelines load in the
    /// background. Any thread. True when something is left to build for it.
    bool LevelLoading(u32 level);
    /// rnc: whether nothing of `level`'s section is left to build or load. Any thread.
    [[nodiscard]] bool LevelReady(u32 level) const;
    void Sync();
    void ReportCompilerStats();

    bool LoadComputePipeline(Serialization::Archive& ar);
    bool LoadGraphicsPipeline(Serialization::Archive& ar);
    bool LoadPipelineStage(Serialization::Archive& ar, size_t stage);

    /// rnc: with `no_skip` the draw waits for a pipeline still building instead of being
    /// skipped (async_shaders_skip_frames).
    const GraphicsPipeline* GetGraphicsPipeline(const DrawIndirectParams params = {},
                                                const PreparedDraw* prepared = nullptr,
                                                bool no_skip = false);

    /// rnc: worker side of draw preparation: selects the pipeline key for `sel.regs` without
    /// creating anything. False when a program or permutation does not exist yet.
    bool PrepareGraphicsPipeline(PipelineSelection& sel);

    /// rnc: GPU-thread side: the pipeline for a prepared draw after checking that registers
    /// and flattened user data match; null to take the regular path.
    const GraphicsPipeline* TryPreparedPipeline(const PreparedDraw& prepared);

    /// rnc: the prepared draw the last GetGraphicsPipeline used, or null (regular path).
    [[nodiscard]] const PreparedDraw* UsedPrepared() const noexcept {
        return used_prepared;
    }

    /// rnc: why the last GetGraphicsPipeline returned null (frame capture).
    [[nodiscard]] const char* MissReason() const noexcept {
        return miss_reason;
    }

    /// rnc: null when the dispatch is not run: its program failed, or (async_compute) its
    /// shader or pipeline builds; then SkippedDispatch() describes it.
    const ComputePipeline* GetComputePipeline();

    /// rnc: the dispatch the last GetComputePipeline skipped while its build is pending or
    /// failed, with this dispatch's user data (valid until the next lookup); null otherwise.
    [[nodiscard]] const Shader::Info* SkippedDispatch() const noexcept {
        return skipped_dispatch;
    }

    /// rnc: whether a dispatch of `info` must run even while its pipeline builds: global data
    /// share counters (append/consume, ordered counts) carry over from dispatch to dispatch.
    [[nodiscard]] static bool DispatchMustRun(const Shader::Info& info);

    using Result = std::tuple<const Shader::Info*, vk::ShaderModule,
                              std::optional<Shader::Gcn::FetchShaderData>, u64>;
    Result GetProgram(PipelineSelection& sel, Shader::HwStage stage, Shader::SwStage l_stage,
                      const Shader::ShaderParams& params, Shader::Backend::Bindings& binding);

    std::optional<vk::ShaderModule> ReplaceShader(vk::ShaderModule module,
                                                  std::span<const u32> spv_code);

    static std::string GetShaderName(Shader::HwStage stage, u64 hash,
                                     std::optional<size_t> perm = {});

    auto& GetProfile() const {
        return profile;
    }

private:
    bool QueueShader(Program& program, Shader::HwStage stage, Shader::SwStage l_stage,
                     const Shader::ShaderParams& params, Shader::RuntimeInfo runtime_info,
                     Shader::Backend::Bindings binding, size_t permutation, bool initial,
                     std::optional<Shader::StageSpecialization> specialization = {});
    void PublishShaders(bool wait = false);
    void PublishGraphics(bool wait = false);
    void PublishCompute(bool wait = false);
    /// rnc: graphics or compute keys whose work is skipped: GPU frame of the first skip, and
    /// failures (1: the async build failed, the next lookup builds it here; 2: that failed too).
    struct PipelineMiss {
        u64 since = ~u64{};
        u8 failures = 0;
    };
    template <typename Key, typename Build>
    using PendingPipelines = tsl::robin_map<Key, std::shared_ptr<Build>>;
    template <typename Key>
    using PipelineMisses = tsl::robin_map<Key, PipelineMiss>;
    /// rnc: shared by graphics and compute: moves finished builds of `pending` to `done(key,
    /// build)`, failed ones to `misses`.
    template <typename Key, typename Build, typename Done>
    void PublishPipelines(PendingPipelines<Key, Build>& pending, PipelineMisses<Key>& misses,
                          bool wait, Done&& done);
    /// rnc: what a lookup that missed `built` does with async compilation: skip the work while
    /// the build queued by `queue` (null when it cannot) runs, within the skip budget; wait for
    /// it (`publish` then moves it to `built`); or build in place, after a failed async build
    /// with Retry. Failed: both builds failed, the work is dropped for the session.
    enum class MissAction : u8 { Skip, Failed, Ready, Build, Retry };
    template <typename Key, typename Build, typename Built, typename Queue, typename Publish>
    MissAction AsyncMiss(const Key& key, const Built& built, PendingPipelines<Key, Build>& pending,
                         PipelineMisses<Key>& misses, Queue&& queue, Publish&& publish);
    /// rnc: dispatch_info for the dispatch being looked up, from the translation of a build
    /// still pending (the program's own Info is filled once it is published).
    const Shader::Info& DispatchInfo(const Shader::Info& translated,
                                     const Shader::ShaderParams& params);
    /// rnc: true when the GPU thread is to stop skipping draws that need `build` of
    /// `program` (null: none could be queued): it then waits for the build and publishes it.
    bool BuildNow(Program& program, AsyncShaderCompilation* build);
    void FinishCompilations();
    void SeedWorkerCaches();
    bool CheckCacheProfile();
    struct BackgroundWarmup;
    struct WarmStage;
    using WarmStages = std::unordered_map<u64, std::shared_ptr<WarmStage>>;
    void ReadWarmEntry(BackgroundWarmup& warm, WarmStages& stages, std::vector<u8>&& data);
    /// rnc: the background warm-up's state, made on first use (startup or a level's pipelines).
    BackgroundWarmup& Background();
    /// rnc: GPU thread: queues the pipeline keys level builds wrote (TakeLevelBatches).
    void TakeLevelBatches();
    /// rnc: a level's shader list section (rnc_prebuild.cpp), on its own threads.
    struct RncSectionBuild;
    void BuildListSection(const std::shared_ptr<const RncPipelineList>& list, u32 level,
                          RncSectionBuild& out,
                          const std::function<void(u32 done, u32 total)>& progress);
    bool MergeWarmStage(WarmStage& stage);
    void PumpWarmUp();
    void StopWarmUp();
    bool AsyncCompilation() const;
    /// rnc: async compilation of compute programs and pipelines too (async_compute).
    bool ComputeAsync() const;
    bool RefreshGraphicsKey(PipelineSelection& sel);
    bool RefreshGraphicsStages(PipelineSelection& sel);
    bool RefreshComputeKey();

    void DumpShader(std::span<const u32> code, u64 hash, Shader::HwStage stage, size_t perm_idx,
                    std::string_view ext);
    std::optional<std::vector<u32>> GetShaderPatch(u64 hash, Shader::HwStage stage, size_t perm_idx,
                                                   std::string_view ext);
    vk::ShaderModule CompileModule(Shader::Info& info, Shader::RuntimeInfo& runtime_info,
                                   const std::span<const u32>& code, size_t perm_idx,
                                   Shader::Backend::Bindings& binding);
    const Shader::RuntimeInfo& BuildRuntimeInfo(PipelineSelection& sel, Shader::HwStage stage,
                                                Shader::SwStage l_stage);

    [[nodiscard]] bool IsPipelineCacheDirty() const {
        return num_new_pipelines > 0;
    }

private:
    const Instance& instance;
    Scheduler& scheduler;
    AmdGpu::Liverpool* liverpool;
    DescriptorHeap desc_heap;
    vk::UniquePipelineCache pipeline_cache;
    vk::UniquePipelineLayout pipeline_layout;
    Shader::Profile profile{};
    Shader::Pools pools;
    CompilerPool<Shader::Pools> compiler_pools{8};
    std::unique_ptr<AsyncCompiler> compiler, capture_compiler;
    std::vector<vk::UniquePipelineCache> worker_pipeline_caches;
    bool worker_caches_seeded = false;
    /// rnc: WarmUp builds the cached pipelines on these threads (none with RNC_PARALLEL_WARMUP=0).
    struct WarmupPool;
    WarmupPool* warmup_pool = nullptr;
    std::mutex warmup_results_mutex;
    std::vector<std::pair<GraphicsPipelineKey, std::unique_ptr<GraphicsPipeline>>> warmup_graphics;
    std::vector<std::pair<ComputePipelineKey, std::unique_ptr<ComputePipeline>>> warmup_compute;
    /// rnc: StartBackgroundWarmUp state; owned here, deleted by StopWarmUp.
    BackgroundWarmup* background = nullptr;
    /// rnc: level builds (rnc_prebuild.cpp): per LevelEnum, LevelState; their pipeline keys wait
    /// in level_inbox for the GPU thread.
    enum class LevelState : u8 { None, Building, Loading, Ready };
    std::array<std::atomic<LevelState>, 32> level_states{};
    struct LevelBatch {
        u32 level;
        std::vector<std::vector<u8>> keys;
        std::vector<std::pair<u64, std::vector<u32>>> programs; ///< written: hash, indices
        std::chrono::steady_clock::time_point started;
    };
    std::mutex level_mutex;
    std::vector<LevelBatch> level_inbox;
    std::atomic<bool> level_inbox_pending{false};
    PendingPipelines<GraphicsPipelineKey, AsyncGraphicsCompilation> pending_graphics;
    PipelineMisses<GraphicsPipelineKey> graphics_misses;
    /// rnc: async_compute: compute pipelines building, and keys whose dispatches are skipped.
    PendingPipelines<ComputePipelineKey, AsyncComputeCompilation> pending_compute;
    PipelineMisses<ComputePipelineKey> compute_misses;
    /// rnc: the dispatch being looked up while its program's first build is pending (its
    /// translation with this dispatch's user data), for DispatchMustRun and SkippedDispatch.
    Shader::Info dispatch_info{};
    const Shader::Info* skipped_dispatch = nullptr;
    tsl::robin_map<size_t, std::unique_ptr<Program>> program_cache;
    std::vector<std::shared_ptr<AsyncShaderCompilation>> pending_shaders;
    /// rnc: exclusive for program/permutation insertions, shared for worker lookups.
    std::shared_mutex programs_mutex;
    u64 prepared_hits = 0, prepared_misses = 0;
    const PreparedDraw* used_prepared = nullptr;
    const char* miss_reason = "";
    tsl::robin_map<ComputePipelineKey, std::unique_ptr<ComputePipeline>> compute_pipelines;
    tsl::robin_map<GraphicsPipelineKey, std::unique_ptr<GraphicsPipeline>> graphics_pipelines;
    PipelineSelection sel{}; ///< GPU thread selection state
    ComputePipelineKey compute_key{};
    u32 num_new_pipelines{}; // new pipelines added to the cache since the game start
    /// rnc (RncToggle::DiskShaders): with on-demand startup, a program missing from
    /// program_cache is first read from the store at its saved permutation indices, instead of
    /// being translated again (pop-in) and rewritten (antivirus scans every file).
    bool disk_shaders = false;
    bool disk_store_untrusted = false; ///< the bit went off live: marker reset to 0
    /// rnc: CheckCacheProfile made the store this session (none yet, or one for another GPU or
    /// build cleared): it holds only what this session wrote (the first start's prebuild).
    bool cache_made_now = false;
    std::unordered_map<u64, std::vector<u32>> disk_permutations; ///< pgm hash -> saved indices
    std::unordered_set<std::string> disk_pipeline_keys;          ///< "g_0x..."/"c_0x..." saved
    std::unordered_set<VkShaderModule> disk_modules_unused;      ///< loaded, not used yet
    struct DiskShaderStats {
        u64 programs, permutations, matched, compiled, keys_skipped, keys_written, load_ns;
    } disk_stats{}, disk_reported{};
    std::chrono::steady_clock::time_point disk_report{};
    [[nodiscard]] bool DiskShadersActive() const;
    void IndexDiskShaders();
    struct DiskPrefetch;
    DiskPrefetch* disk_prefetch = nullptr; ///< owned; deleted by StopDiskPrefetch
    void StartDiskPrefetch();
    void StopDiskPrefetch();
    struct BinaryConversion;
    BinaryConversion* binary_conversion = nullptr; ///< owned; deleted by StopBinaryConversion
    void StartBinaryConversion();
    void StopBinaryConversion();
    bool LoadDiskProgram(u64 hash);
    /// Index for a new permutation: a slot the store left empty, else the next one.
    [[nodiscard]] size_t NewPermutationIndex(const Program& program) const;
    /// False when this pipeline key is already in the store (nothing to write).
    bool NewPipelineKey(const std::string& name);
    void ReportDiskShaders();
    /// rnc: shader translations started (async and on the GPU thread), for the corner note.
    u64 compiles_started = 0, compiles_reported = 0;
    u64 build_waits = 0, build_waits_reported = 0; ///< BuildNow and graphics waits
    u32 pending_reported = 0;
    void ReportCompiles();
    /// rnc: saves what a rebuild of permutation `perm_idx` of `program` needs, once (the guest
    /// data `info` read for this draw); see rnc_prebuild.cpp.
    void RecordPermutation(const Program& program, const Shader::Info& info,
                           const Shader::ShaderParams& params, const Shader::RuntimeInfo& runtime,
                           Shader::Backend::Bindings start, size_t perm_idx);
    std::mutex record_mutex;
    std::unordered_set<u64> records_saved; ///< perm hashes with a record (store and session)
    bool records_listed = false;

    // Only if Config::collectShadersForDebug()
    tsl::robin_map<vk::ShaderModule,
                   std::vector<std::variant<GraphicsPipelineKey, ComputePipelineKey>>>
        module_related_pipelines;
};

} // namespace Vulkan
