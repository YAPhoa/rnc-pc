// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: shader prebuild. For each shader permutation it builds, the cache records the guest data
// its translation read (`.rec` blobs): the user data, the flattened resource descriptors, the
// parsed vertex fetch layout with its V#s and the tessellation constants, never shader code.
// tools/rnc_pipeline_list.py ships those records with the pipeline keys (assets/pipelines), in
// sections: the start of the game (section 0) and each level (its LevelEnum). At the first start
// of a cache, Prebuild builds section 0: it finds each listed shader's GCN code in the player's
// own dump by its OrbShdr hash, translates it with its record and writes it to the cache as a
// build at draw time would; the warm-up then builds the pipelines. When the game starts loading a
// level (src/runtime_levels.c), LevelLoading builds that level's section the same way on worker
// threads, and the background warm-up builds and publishes its pipelines while the loading screen
// is up. A section is built once per cache (a marker blob per section names the list).

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csetjmp>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <fmt/format.h>
#include <xxhash.h>
#ifdef _WIN32
#include <windows.h>
#endif

#include "rnc_dump_shaders.h"
#include "rnc_prebuild.h"
#include "rnc_settings.h"
#include "rnc_threads.h"
#include "rnc_toggles.h"
#include "common/elf_info.h"
#include "common/hash.h"
#include "common/thread.h"
#include "common/serdes.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/backend/spirv/emit_spirv_quad_rect.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/specialization.h"
#include "video_core/amdgpu/regs_shader.h"
#include "video_core/cache_storage.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_pipeline_serialization.h"

extern thread_local bool rnc_assert_throws; // gpu/shim/common/assert.cpp

namespace RncPrebuild {
namespace {
std::string game_dir, update_dir;
}

void SetGameDir(const char* dir, const char* update) {
    if (dir && dir[0]) {
        game_dir = dir;
    } else if (const char* env = std::getenv("RNC_GAME_DIR"); env && env[0]) {
        game_dir = env;
    }
    if (update && update[0]) {
        update_dir = update;
    } else if (const char* env = std::getenv("RNC_UPDATE_DIR"); !dir && env && env[0] &&
                                                                  std::string_view{env} != "none") {
        update_dir = env;
    }
}

const std::string& GameDir() {
    return game_dir;
}

const std::string& UpdateDir() {
    return update_dir;
}

} // namespace RncPrebuild

namespace Vulkan {

namespace {

namespace fs = std::filesystem;
using Shader::HwStage;
using Shader::SwStage;

constexpr u32 RecordMagic = 0x52434e52; // "RNCR"
constexpr u32 RecordVersion = 2; // 2: tessellation constants also when their V# is user data
constexpr char ListMagic[8] = {'R', 'N', 'C', 'P', 'I', 'P', 'E', 'S'};
constexpr u32 ListVersion = 2; // 2: sections (the start, levels), zlib body
// tools/rnc_pipeline_list.py parses records with these sizes.
static_assert(sizeof(Shader::TessellationDataConstantBuffer) == 36);
static_assert(sizeof(AmdGpu::Buffer) == 16);
static_assert(sizeof(Shader::Backend::Bindings) == 12);

// Bytes of a graphics pipeline key blob before its auxiliary tessellation shaders (SPIR-V, made
// here again: the shipped list holds none).
u32 KeyFixedSize() {
    using Support = GraphicsPipeline::SerializationSupport;
    return u32(2 * sizeof(u32) + sizeof(GraphicsPipelineKey) + sizeof(Support::vertex_attributes) +
               sizeof(Support::vertex_bindings) + sizeof(Support::divisors) +
               sizeof(Support::multisampling));
}

struct Writer {
    std::vector<u8> out;
    void Bytes(const void* data, size_t size) {
        const auto* p = static_cast<const u8*>(data);
        out.insert(out.end(), p, p + size);
    }
    template <typename T>
    void Put(const T& value) {
        Bytes(&value, sizeof(T));
    }
};

struct Reader {
    std::span<const u8> in;
    size_t at = 0;
    void Bytes(void* data, size_t size) {
        if (size > in.size() - at) {
            throw std::runtime_error("truncated");
        }
        std::memcpy(data, in.data() + at, size);
        at += size;
    }
    template <typename T>
    T Get() {
        T value;
        Bytes(&value, sizeof(T));
        return value;
    }
    std::span<const u8> Span(size_t size) {
        if (size > in.size() - at) {
            throw std::runtime_error("truncated");
        }
        at += size;
        return in.subspan(at - size, size);
    }
};

/// One permutation's record (RecordPermutation writes it, Prebuild reads it).
struct Record {
    u64 hash{};
    u32 perm_idx{};
    HwStage hw_stage{};
    SwStage sw_stage{};
    u32 code_dwords{};
    u64 code_hash{};
    VAddr pgm_base{};
    std::array<u32, Shader::ShaderParams::NumShaderUserData> user_data{};
    std::vector<u32> flat;
    Shader::RuntimeInfo runtime{};
    Shader::Backend::Bindings start{};
    std::optional<Shader::Gcn::FetchShaderData> fetch;
    std::vector<AmdGpu::Buffer> buffers;
    std::optional<Shader::TessellationDataConstantBuffer> tess;

    u64 PermHash() const {
        return HashCombine(hash, u64(perm_idx));
    }
};

void WriteHeader(Writer& w) {
    const auto versions = CacheFormatVersions();
    w.Put(RecordMagic);
    w.Put(RecordVersion);
    for (const u32 v : versions) {
        w.Put(v);
    }
    w.Put(KeyFixedSize());
}

Record ParseRecord(std::span<const u8> bytes) {
    Reader r{bytes};
    std::vector<u32> header(6);
    for (auto& v : header) {
        v = r.Get<u32>();
    }
    const auto versions = CacheFormatVersions();
    if (header[0] != RecordMagic || header[1] != RecordVersion || header[2] != versions[0] ||
        header[3] != versions[1] || header[4] != versions[2] || header[5] != KeyFixedSize()) {
        throw std::runtime_error("record of another version");
    }
    Record rec;
    rec.hash = r.Get<u64>();
    rec.perm_idx = r.Get<u32>();
    rec.hw_stage = HwStage(r.Get<u32>());
    rec.sw_stage = SwStage(r.Get<u32>());
    rec.code_dwords = r.Get<u32>();
    rec.code_hash = r.Get<u64>();
    rec.pgm_base = r.Get<u64>();
    for (auto& v : rec.user_data) {
        v = r.Get<u32>();
    }
    rec.flat.resize(r.Get<u32>());
    r.Bytes(rec.flat.data(), rec.flat.size() * sizeof(u32));
    if (r.Get<u32>() != sizeof(Shader::RuntimeInfo)) {
        throw std::runtime_error("runtime info of another layout");
    }
    r.Bytes(&rec.runtime, sizeof(rec.runtime));
    rec.start.unified = r.Get<u32>();
    rec.start.buffer = r.Get<u32>();
    rec.start.user_data = r.Get<u32>();
    if (r.Get<u32>()) {
        auto& fetch = rec.fetch.emplace();
        fetch.size = r.Get<u32>();
        fetch.vertex_offset_sgpr = r.Get<s8>();
        fetch.instance_offset_sgpr = r.Get<s8>();
        fetch.attributes.resize(r.Get<u16>());
        for (auto& a : fetch.attributes) {
            a.semantic = r.Get<u8>();
            a.dest_vgpr = r.Get<u8>();
            a.num_elements = r.Get<u8>();
            a.sgpr_base = r.Get<u8>();
            a.dword_offset = r.Get<u8>();
            a.instance_data = r.Get<u8>();
            a.inst_offset = r.Get<u8>();
            a.data_format = r.Get<u8>();
            a.num_format = r.Get<u8>();
        }
        rec.buffers.resize(r.Get<u32>());
        if (rec.buffers.size() != fetch.attributes.size()) {
            throw std::runtime_error("fetch buffers do not match the attributes");
        }
        r.Bytes(rec.buffers.data(), rec.buffers.size() * sizeof(AmdGpu::Buffer));
    }
    if (r.Get<u32>()) {
        r.Bytes(&rec.tess.emplace(), sizeof(Shader::TessellationDataConstantBuffer));
    }
    if (r.at != bytes.size()) {
        throw std::runtime_error("trailing bytes");
    }
    return rec;
}

fs::path ExecutableDir() {
#ifdef _WIN32
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    return n && n < MAX_PATH ? fs::path{path}.parent_path() : fs::path{};
#else
    std::error_code ec;
    return fs::read_symlink("/proc/self/exe", ec).parent_path();
#endif
}

// The shipped list: RNC_PIPELINE_LIST, else assets/pipelines/<serial>.bin beside the exe (a
// release) or one folder up (out/ in the repository).
std::optional<fs::path> ListPath(std::string_view serial) {
    if (const char* env = std::getenv("RNC_PIPELINE_LIST"); env && env[0]) {
        return fs::path{env};
    }
    const fs::path exe = ExecutableDir();
    const fs::path name = fs::path{"assets"} / "pipelines" / (std::string{serial} + ".bin");
    for (const auto& dir : {exe, exe.parent_path()}) {
        std::error_code ec;
        if (!dir.empty() && fs::is_regular_file(dir / name, ec)) {
            return dir / name;
        }
    }
    return std::nullopt;
}

} // namespace

/// The shipped list (tools/rnc_pipeline_list.py): records and keys once, and the sections that
/// list them: 0 at the start of a cache, a LevelEnum on that level's loading screen.
struct RncPipelineList {
    struct Section {
        std::vector<u32> records, keys;
    };
    std::vector<Record> records;
    std::vector<std::vector<u8>> keys; ///< stripped key blobs (no auxiliary tessellation SPIR-V)
    std::map<u32, Section> sections;
    std::unordered_map<u64, std::vector<u32>> by_shader; ///< every record of a shader, list order
    u64 hash{};                                          ///< XXH3 of the file: the cache markers
    std::string path;
};

namespace {

constexpr u32 MaxLevel = 18; // LevelEnum: 1 Veldin ... 18 Museum

std::shared_ptr<RncPipelineList> ParseList(std::span<const u8> bytes) {
    Reader r{bytes};
    char magic[8];
    r.Bytes(magic, sizeof(magic));
    const auto versions = CacheFormatVersions();
    if (std::memcmp(magic, ListMagic, sizeof(magic)) != 0 || r.Get<u32>() != ListVersion ||
        r.Get<u32>() != RecordVersion || r.Get<u32>() != versions[0] ||
        r.Get<u32>() != versions[1] || r.Get<u32>() != versions[2] ||
        r.Get<u32>() != KeyFixedSize()) {
        throw std::runtime_error("made for other cache versions");
    }
    auto list = std::make_shared<RncPipelineList>();
    list->records.resize(r.Get<u32>());
    list->keys.resize(r.Get<u32>());
    const u32 sections = r.Get<u32>();
    std::vector<u8> body(r.Get<u32>());
    const auto packed = r.Span(bytes.size() - r.at);
    mz_ulong size = mz_ulong(body.size());
    if (mz_uncompress(body.data(), &size, packed.data(), mz_ulong(packed.size())) != MZ_OK ||
        size != body.size()) {
        throw std::runtime_error("damaged");
    }
    Reader b{body};
    for (auto& rec : list->records) {
        rec = ParseRecord(b.Span(b.Get<u32>()));
    }
    for (auto& key : list->keys) {
        const auto blob = b.Span(b.Get<u32>());
        key.assign(blob.begin(), blob.end());
    }
    for (u32 s = 0; s < sections; ++s) {
        const u32 level = b.Get<u32>();
        auto& section = list->sections[level];
        section.records.resize(b.Get<u32>());
        section.keys.resize(b.Get<u32>());
        for (auto& i : section.records) {
            if ((i = b.Get<u32>()) >= list->records.size()) {
                throw std::runtime_error("a section lists a record the list lacks");
            }
        }
        for (auto& i : section.keys) {
            if ((i = b.Get<u32>()) >= list->keys.size()) {
                throw std::runtime_error("a section lists a key the list lacks");
            }
        }
    }
    if (b.at != body.size() || !list->sections.contains(0)) {
        throw std::runtime_error("trailing bytes or no start section");
    }
    for (u32 i = 0; i < list->records.size(); ++i) {
        list->by_shader[list->records[i].hash].push_back(i);
    }
    return list;
}

/// The permutation hashes a key blob's pipeline uses (0 for unused stages); empty if malformed.
std::vector<u64> KeyStages(std::span<const u8> blob) {
    Reader r{blob};
    try {
        if (r.Get<u32>() != CacheFormatVersions()[2]) {
            return {};
        }
        if (r.Get<u32>()) {
            return {r.Get<u64>()}; // compute: the value is the permutation hash
        }
        std::vector<u64> stages(MaxShaderStages);
        for (auto& s : stages) {
            s = r.Get<u64>(); // GraphicsPipelineKey::stage_hashes comes first
        }
        return stages;
    } catch (...) {
        return {};
    }
}

struct InstallReplay {
    const Shader::Info::Replay* previous;
    explicit InstallReplay(const Shader::Info::Replay* replay) : previous{Shader::Info::replay} {
        Shader::Info::replay = replay;
    }
    ~InstallReplay() {
        Shader::Info::replay = previous;
    }
};

struct Built {
    const Record* record;
    std::vector<u32> spv;
    Shader::Info info;
    Shader::StageSpecialization spec;
};

// Translates a recorded permutation as GetProgram would, with the record in place of guest memory.
std::optional<Built> Translate(const Record& rec, std::span<const u32> code, Shader::Pools& pools,
                               const Shader::Profile& profile, std::string& reason) {
    if (XXH3_64bits(code.data(), code.size_bytes()) != rec.code_hash) {
        reason = "the dump's code differs from the recorded one";
        return std::nullopt;
    }
    try {
        const Shader::ShaderParams params{
            .user_data = std::span<const u32, Shader::ShaderParams::NumShaderUserData>{rec.user_data},
            .code = code,
            .hash = rec.hash,
        };
        Built built{.record = &rec, .info = Shader::Info{rec.hw_stage, rec.sw_stage, params}};
        auto& info = built.info;
        info.pgm_base = rec.pgm_base;
        Shader::Gcn::FetchShaderSnapshot fetch;
        fetch.info = &info;
        fetch.fetch = rec.fetch;
        fetch.buffers = rec.buffers;
        const Shader::Info::Replay replay{&info, rec.flat, rec.tess ? &*rec.tess : nullptr};
        InstallReplay installed{&replay};
        Shader::Gcn::ScopedFetchShaderSnapshot snapshot{fetch};
        auto runtime = rec.runtime;
        {
            auto program = Shader::TranslateProgram(code, pools, info, runtime, profile);
            info.RefreshFlatBuf(); // the recorded descriptors, also for programs that walk none
            built.spec = Shader::StageSpecialization(info, runtime, profile, rec.start);
            auto binding = rec.start;
            built.spv = Shader::Backend::SPIRV::EmitSPIRV(profile, runtime, program, binding);
        }
        pools.ReleaseContents();
        built.spec.info = &info; // fixed up again by the caller once `built` has its final place
        return built;
    } catch (const std::exception& e) {
        reason = e.what();
    } catch (...) {
        reason = "unknown error";
    }
    pools.ReleaseContents();
    return std::nullopt;
}

} // namespace

namespace {

// The shared state of a section build: the workers keep it alive if the caller stops waiting.
// A job is one program. A program the cache lacks is built whole, from every record of it the list
// has (all sections): its permutations that translate alike are one, numbered in list order. Of a
// program the cache has, the section's records are translated only to find the cache's
// permutation each one is (a program is never extended: the game may number one at the same time).
struct SectionState {
    struct Job {
        u64 hash;
        bool fresh;               ///< the cache lacks the program: written here
        std::vector<u32> records; ///< list indices
        std::vector<u32> saved;   ///< the cache's permutation indices (not fresh)
    };
    std::shared_ptr<const RncPipelineList> list;
    std::vector<Job> jobs;
    RncDumpShaders::Finder shaders;
    std::function<bool(u64)> in_use; ///< the game has the program (it numbers its permutations)
    std::vector<u64> canonical;      ///< list record -> the cache's permutation hash, 0 none
    bool classify = false;           ///< ClassifyList: number the translations, write nothing
    std::vector<s32> classes;        ///< classify: list record -> its translation's index, -1 none
    std::vector<std::pair<u64, std::vector<u32>>> written; ///< programs written, their indices
    std::atomic<size_t> next{0};
    std::atomic<u32> done{0}, built{0}, matched{0}, missing{0}, failed{0}, taken{0};
    std::atomic<bool> stop{false}, finished{false};
    std::mutex mutex;
    std::vector<std::string> failures; ///< the first few, for the log

    void Fail(const Record& rec, size_t perms, const std::string& reason) {
        failed += u32(perms);
        std::scoped_lock lock{mutex};
        if (failures.size() < 16) {
            failures.push_back(fmt::format("shader {:#x} permutation {} ({} stage {}) failed: {}",
                                           rec.hash, rec.perm_idx, u32(rec.hw_stage),
                                           u32(rec.sw_stage), reason));
        }
    }

    // A fresh program's distinct translations into the cache, numbered 0.. in list order.
    void Write(const Job& job, std::vector<Built>& program, const std::vector<u32>& translated) {
        std::vector<size_t> distinct;
        std::vector<u64> perms(program.size());
        for (size_t k = 0; k < program.size(); ++k) {
            size_t index = 0;
            while (index < distinct.size() && !(program[distinct[index]].spec == program[k].spec)) {
                ++index;
            }
            if (index == distinct.size()) {
                distinct.push_back(k);
            }
            perms[k] = HashCombine(job.hash, u64(index));
            if (classify) {
                classes[translated[k]] = s32(index);
            }
        }
        if (classify) {
            built += u32(distinct.size());
            return;
        }
        if (in_use(job.hash)) {
            taken += u32(program.size()); // the game started on it meanwhile: its numbering counts
            return;
        }
        std::vector<u32> indices;
        for (size_t index = 0; index < distinct.size(); ++index) {
            auto& b = program[distinct[index]];
            RegisterShaderMeta(b.info, b.spec.fetch_shader_data, b.spec,
                               HashCombine(job.hash, u64(index)), index);
            RegisterShaderBinary(std::move(b.spv), job.hash, index);
            indices.push_back(u32(index));
        }
        for (size_t k = 0; k < program.size(); ++k) {
            canonical[translated[k]] = perms[k];
        }
        built += u32(distinct.size());
        std::scoped_lock lock{mutex};
        written.emplace_back(job.hash, std::move(indices));
    }

    // A program the cache has: each translation to the saved permutation it equals.
    void Match(const Job& job, const std::vector<Built>& program, const std::vector<u32>& translated) {
        struct Saved {
            u32 index;
            std::unique_ptr<Shader::Info> info;
            Shader::StageSpecialization spec;
        };
        std::vector<Saved> saved;
        auto& db = Storage::DataBase::Instance();
        for (const u32 index : job.saved) {
            std::vector<u8> blob;
            db.Load(Storage::BlobType::ShaderMeta,
                    fmt::format("{:#018x}", HashCombine(job.hash, u64(index))), blob);
            if (blob.empty()) {
                continue;
            }
            Saved s{index, std::make_unique<Shader::Info>()};
            try {
                Serialization::Archive ar{std::move(blob)};
                std::optional<Shader::Gcn::FetchShaderData> fetch;
                size_t perm_idx{};
                if (!LoadShaderMeta(ar, *s.info, fetch, s.spec, perm_idx) || perm_idx != index ||
                    s.info->pgm_hash != job.hash) {
                    continue;
                }
            } catch (...) {
                continue;
            }
            s.spec.info = s.info.get();
            saved.push_back(std::move(s));
        }
        for (size_t k = 0; k < program.size(); ++k) {
            for (const auto& s : saved) {
                if (s.spec == program[k].spec) {
                    canonical[translated[k]] = HashCombine(job.hash, u64(s.index));
                    ++matched;
                    break;
                }
            }
        }
    }

    // One worker: whole programs, until none is left or the caller gave up waiting.
    void Work(const Shader::Profile& profile) {
        rnc_assert_throws = true;
        Shader::Pools pools;
        bool faulted = false;
        for (size_t i = 0; !faulted && !stop && (i = next++) < jobs.size();) {
            const auto& job = jobs[i];
            const u32 count = u32(job.records.size());
            const auto code = shaders.found.find(job.hash);
            if (code == shaders.found.end()) {
                missing += count;
                done += count;
                continue;
            }
            std::vector<Built> program;
            std::vector<u32> translated;
            std::string reason;
            const Record* failed_rec = nullptr;
            for (const u32 index : job.records) {
                const Record& rec = list->records[index];
                // A fault (an unexpected guest read) returns here: the program is skipped and
                // this worker stops, as the jump left its thread's translation state behind.
                sigjmp_buf recover;
                if (sigsetjmp(recover, 0)) {
                    faulted = true;
                    failed_rec = &rec;
                    reason = "fault";
                    break;
                }
                runtime_fault_recover = &recover;
                auto built = Translate(rec, code->second, pools, profile, reason);
                runtime_fault_recover = nullptr;
                if (built) {
                    program.push_back(std::move(*built));
                    translated.push_back(index);
                } else if (job.fresh && !classify) {
                    failed_rec = &rec; // a fresh program is built whole or not at all
                    break;
                } else {
                    Fail(rec, 1, reason);
                }
            }
            if (failed_rec) {
                Fail(*failed_rec, count, reason);
                done += count;
                continue;
            }
            for (auto& b : program) {
                b.spec.info = &b.info;
            }
            if (job.fresh) {
                Write(job, program, translated);
            } else {
                Match(job, program, translated);
            }
            done += count;
        }
    }
};

// The list (RNC_PIPELINE_LIST or assets/pipelines/<serial>.bin), read once by the start's build.
std::mutex list_mutex;
std::shared_ptr<const RncPipelineList> session_list;
std::atomic<PipelineCache*> level_cache{nullptr};

std::shared_ptr<const RncPipelineList> ReadList() {
    const auto serial = Common::ElfInfo::Instance().GameSerial();
    auto path = ListPath(serial);
    if (!path && serial.size() >= 9 && !serial.starts_with("CUSA01047")) {
        // Another edition (Europe CUSA01073, Asia CUSA02020): the list made with the North American
        // one, for the same game version. Entries its shaders don't match are skipped.
        const std::string north_american = "CUSA01047" + std::string(serial.substr(9));
        std::printf("Shader prebuild: no list for %.*s; using %s's\n", int(serial.size()), serial.data(),
                    north_american.c_str());
        path = ListPath(north_american);
    }
    if (!path) {
        std::printf("Shader prebuild: no pipeline list for %.*s\n", int(serial.size()), serial.data());
        return nullptr;
    }
    const auto bytes = RncDumpShaders::ReadFile(*path);
    if (!bytes) {
        std::printf("Shader prebuild: cannot read %s\n", path->string().c_str());
        return nullptr;
    }
    try {
        auto list = ParseList(*bytes);
        list->hash = XXH3_64bits(bytes->data(), bytes->size());
        list->path = path->string();
        return list;
    } catch (const std::exception& e) {
        std::printf("Shader prebuild: %s ignored (%s)\n", path->string().c_str(), e.what());
        return nullptr;
    }
}

// The cache's marker of a section: the list it was last completed from.
std::string MarkerName(u32 level) {
    return level ? fmt::format("prebuild_level{}", level) : std::string{"prebuild"};
}

bool SectionComplete(const RncPipelineList& list, u32 level) {
    std::vector<u8> state;
    Storage::DataBase::Instance().Load(Storage::BlobType::PrebuildState, MarkerName(level), state);
    return state.size() == sizeof(list.hash) && std::memcmp(state.data(), &list.hash, 8) == 0;
}

void MarkComplete(const RncPipelineList& list, u32 level) {
    auto& db = Storage::DataBase::Instance();
    std::vector<u8> state(sizeof(list.hash));
    std::memcpy(state.data(), &list.hash, sizeof(list.hash));
    db.Save(Storage::BlobType::PrebuildState, MarkerName(level), std::move(state));
    db.Flush();
}

// The name BuildListSection saves a key blob under once its stages are the permutations `perms`
// (KeyStages order): c_<permutation> for compute, g_<hash of the GraphicsPipelineKey> for graphics.
// Empty if the blob does not parse.
std::string KeyName(std::span<const u8> blob, const std::vector<u64>& perms) {
    try {
        Serialization::Archive ar{std::vector<u8>{blob.begin(), blob.end()}};
        Serialization::Reader reader{ar};
        u32 version{}, kind{};
        reader.Read(version);
        reader.Read(kind);
        if (perms.size() != MaxShaderStages) {
            return fmt::format("c_{:#018x}", perms[0]);
        }
        GraphicsPipelineKey key{};
        key.Deserialize(ar);
        for (u32 i = 0; i < MaxShaderStages; ++i) {
            key.stage_hashes[i] = perms[i];
        }
        return fmt::format("g_{:#018x}", std::hash<GraphicsPipelineKey>{}(key));
    } catch (...) {
        return {};
    }
}

// RNC_PREBUILD_CLASSES=FILE, for tools/rnc_pipeline_list.py --dedupe. Translates every record of
// the list as the build of a fresh program does (each program whole, its records in list order:
// SectionState::Write) and numbers each program's distinct translations 0.. by StageSpecialization
// equality, writing nothing to the cache. FILE gets, per record, the index of its translation (-1:
// not in the dump, or it failed) and, per section key, the name BuildListSection would save it
// under with those translations as its stages ("-": a stage has none). Records of one translation
// and keys of one name are one entry to the runner: the tool keeps one of each.
void ClassifyList(const std::shared_ptr<const RncPipelineList>& list, const Shader::Profile& profile,
                  const char* path) {
    const auto started = std::chrono::steady_clock::now();
    const auto& game = RncPrebuild::GameDir();
    if (game.empty()) {
        std::printf("Shader prebuild: the dump folder is unknown; nothing classified\n");
        return;
    }
    auto state = std::make_shared<SectionState>();
    state->list = list;
    state->classify = true;
    state->classes.assign(list->records.size(), -1);
    state->in_use = [](u64) { return false; };
    for (const auto& rec : list->records) {
        if (state->shaders.wanted.emplace(rec.hash, rec.code_dwords).second) {
            state->jobs.push_back({rec.hash, true, list->by_shader.at(rec.hash), {}});
        }
    }
    const unsigned workers = std::max(1u, RncThreads::Available());
    RncDumpShaders::FindShaders(fs::path{game}, state->shaders, workers,
                                fs::path{RncPrebuild::UpdateDir()});
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < workers; ++t) {
        pool.emplace_back([&state, &profile] { state->Work(profile); });
    }
    for (auto& t : pool) {
        t.join();
    }
    for (const auto& reason : state->failures) {
        std::printf("Shader prebuild: %s\n", reason.c_str());
    }
    std::error_code ec;
    std::string text = fmt::format("rnc-prebuild-classes 1 {} {} {}\n", list->records.size(),
                                   list->keys.size(), fs::file_size(list->path, ec));
    for (size_t i = 0; i < list->records.size(); ++i) {
        const auto& rec = list->records[i];
        text += fmt::format("r {} {:#018x} {} {}\n", i, rec.hash, rec.perm_idx, state->classes[i]);
    }
    for (const auto& [level, section] : list->sections) {
        std::unordered_map<u64, u32> perm_record; // this section's permutations
        for (const u32 index : section.records) {
            perm_record.emplace(list->records[index].PermHash(), index);
        }
        for (const u32 key_index : section.keys) {
            auto perms = KeyStages(list->keys[key_index]);
            bool usable = !perms.empty();
            for (auto& perm : perms) {
                if (perm) {
                    const auto rec = perm_record.find(perm);
                    usable = usable && rec != perm_record.end() && state->classes[rec->second] >= 0;
                    perm = usable ? HashCombine(list->records[rec->second].hash,
                                                u64(state->classes[rec->second]))
                                  : 0;
                }
            }
            const auto name = usable ? KeyName(list->keys[key_index], perms) : std::string{};
            text += fmt::format("k {} {} {}\n", level, key_index, name.empty() ? "-" : name);
        }
    }
    std::ofstream{path, std::ios::binary}.write(text.data(), std::streamsize(text.size()));
    std::printf("Shader prebuild: %zu list records are %u translations (%u not in the dump, %u "
                "failed), in %.2f s (%u threads): classes written to %s\n",
                list->records.size(), state->built.load(), state->missing.load(),
                state->failed.load(),
                std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(),
                workers, path);
}

} // namespace

void PipelineCache::RecordPermutation(const Program& program, const Shader::Info& info,
                                      const Shader::ShaderParams& params,
                                      const Shader::RuntimeInfo& runtime,
                                      Shader::Backend::Bindings start, size_t perm_idx) {
    if (perm_idx >= 64) {
        return;
    }
    const u64 bit = u64{1} << perm_idx;
    if (program.recorded.load(std::memory_order_relaxed) & bit) {
        return;
    }
    auto& db = Storage::DataBase::Instance();
    // A geometry stage's copy shader is code the record cannot carry.
    if (!db.IsOpened() || !db.ConcurrentReads() || info.hw_stage == HwStage::Geometry) {
        program.recorded.fetch_or(bit, std::memory_order_relaxed);
        return;
    }
    const u64 perm_hash = HashCombine(params.hash, u64(perm_idx));
    {
        std::scoped_lock lock{record_mutex};
        if (!records_listed) {
            for (const auto& name : db.ListBlobs(Storage::BlobType::ShaderRecord)) {
                records_saved.insert(std::strtoull(name.c_str(), nullptr, 16));
            }
            records_listed = true;
        }
        if (records_saved.contains(perm_hash)) {
            program.recorded.fetch_or(bit, std::memory_order_relaxed);
            return;
        }
    }
    // Guest reads (the fetch shader and its V#s, tessellation constants) happen outside the
    // lock: on a draw-preparation worker a fault jumps out of this function.
    Shader::Gcn::FetchShaderSnapshot fetch;
    fetch.Capture(info);
    std::optional<Shader::TessellationDataConstantBuffer> tess;
    // ptr_base Max: the V# is in the user data itself (hull_shader_transform.cpp).
    if (info.tess_consts_dword_offset >= 0) {
        info.ReadTessConstantBuffer(tess.emplace());
    }
    Writer w;
    WriteHeader(w);
    w.Put(params.hash);
    w.Put(u32(perm_idx));
    w.Put(u32(info.hw_stage));
    w.Put(u32(info.sw_stage));
    w.Put(u32(params.code.size()));
    w.Put(u64{XXH3_64bits(params.code.data(), params.code.size_bytes())});
    w.Put(u64{info.pgm_base});
    for (const u32 v : params.user_data) {
        w.Put(v);
    }
    w.Put(u32(info.flattened_ud_buf.size()));
    w.Bytes(info.flattened_ud_buf.data(), info.flattened_ud_buf.size() * sizeof(u32));
    w.Put(u32{sizeof(Shader::RuntimeInfo)});
    w.Put(runtime);
    w.Put(start.unified);
    w.Put(start.buffer);
    w.Put(start.user_data);
    w.Put(u32{fetch.fetch.has_value()});
    if (fetch.fetch) {
        w.Put(fetch.fetch->size);
        w.Put(fetch.fetch->vertex_offset_sgpr);
        w.Put(fetch.fetch->instance_offset_sgpr);
        w.Put(u16(fetch.fetch->attributes.size()));
        for (const auto& a : fetch.fetch->attributes) {
            for (const u8 v : {a.semantic, a.dest_vgpr, a.num_elements, a.sgpr_base, a.dword_offset,
                               a.instance_data, a.inst_offset, a.data_format, a.num_format}) {
                w.Put(v);
            }
        }
        w.Put(u32(fetch.buffers.size()));
        w.Bytes(fetch.buffers.data(), fetch.buffers.size() * sizeof(AmdGpu::Buffer));
    }
    w.Put(u32{tess.has_value()});
    if (tess) {
        w.Put(*tess);
    }
    {
        std::scoped_lock lock{record_mutex};
        if (!records_saved.insert(perm_hash).second) {
            program.recorded.fetch_or(bit, std::memory_order_relaxed);
            return;
        }
    }
    db.Save(Storage::BlobType::ShaderRecord, fmt::format("{:#018x}", perm_hash), std::move(w.out));
    program.recorded.fetch_or(bit, std::memory_order_relaxed);
}

struct PipelineCache::RncSectionBuild {
    u32 shaders = 0;  ///< records translated
    u32 built = 0, matched = 0, missing = 0, failed = 0, taken = 0, in_use = 0;
    u32 keys_written = 0, keys_saved = 0, keys_skipped = 0;
    unsigned threads = 0;
    bool no_dump = false, stalled = false;
    std::vector<std::vector<u8>> keys; ///< the pipeline keys written, as the cache holds them
    std::vector<std::pair<u64, std::vector<u32>>> programs; ///< written: hash, indices
};

void PipelineCache::BuildListSection(const std::shared_ptr<const RncPipelineList>& list, u32 level,
                                     RncSectionBuild& out,
                                     const std::function<void(u32, u32)>& progress) {
    auto& db = Storage::DataBase::Instance();
    const auto& section = list->sections.at(level);

    // What the cache has: programs with their saved permutation indices, and pipeline keys.
    std::unordered_map<u64, std::vector<u32>> saved;
    for (const auto& name : db.ListBlobs(Storage::BlobType::ShaderBinary)) {
        const auto split = name.find('_');
        if (split != std::string::npos) {
            saved[std::strtoull(name.substr(0, split).c_str(), nullptr, 16)].push_back(
                u32(std::strtoul(name.c_str() + split + 1, nullptr, 10)));
        }
    }
    std::unordered_set<std::string> saved_keys;
    for (auto& name : db.ListBlobs(Storage::BlobType::PipelineKey)) {
        saved_keys.insert(std::move(name));
    }

    auto state = std::make_shared<SectionState>();
    state->list = list;
    state->canonical.assign(list->records.size(), 0);
    state->in_use = [this](u64 hash) {
        std::shared_lock lock{programs_mutex};
        return program_cache.contains(hash);
    };
    std::unordered_map<u64, size_t> job_of; // program -> its job, or SIZE_MAX: left alone
    for (const u32 index : section.records) {
        const u64 hash = list->records[index].hash;
        const auto [it, inserted] = job_of.try_emplace(hash, state->jobs.size());
        if (!inserted) {
            if (it->second != SIZE_MAX && !state->jobs[it->second].fresh) {
                state->jobs[it->second].records.push_back(index);
            }
            continue;
        }
        if (const auto found = saved.find(hash); found != saved.end()) {
            state->jobs.push_back({hash, false, {index}, found->second});
        } else if (state->in_use(hash)) {
            it->second = SIZE_MAX; // the game numbers it, not in the cache yet
            ++out.in_use;
        } else {
            state->jobs.push_back({hash, true, list->by_shader.at(hash), {}});
        }
    }
    for (const auto& job : state->jobs) {
        out.shaders += u32(job.records.size());
        state->shaders.wanted.emplace(job.hash, list->records[job.records.front()].code_dwords);
    }
    const auto& game = RncPrebuild::GameDir();
    if (out.shaders && game.empty()) {
        out.no_dump = true;
        return;
    }
    const unsigned threads = std::max(1u, RncThreads::Available());
    out.threads = std::min<unsigned>(threads, u32(std::max<size_t>(1, state->jobs.size())));
    if (progress && out.shaders) {
        progress(0, out.shaders);
    }

    // The dump scan and the builds run on their own threads (whole programs per worker); this
    // thread waits. When nothing moves for StallLimit, it stops waiting: they are told to stop
    // and left to end on their own, and the game goes on with what is in the cache. One shader
    // translates in milliseconds and the scan reads one asset at a time, so a stall of that
    // length is a hang, on any PC.
    constexpr auto StallLimit = std::chrono::seconds(30);
    const auto& update = RncPrebuild::UpdateDir();
    std::thread driver{[state, workers = out.threads, game, update, &profile = profile] {
        RncDumpShaders::FindShaders(fs::path{game}, state->shaders, workers, fs::path{update});
        std::vector<std::thread> pool;
        for (unsigned t = 0; t < workers; ++t) {
            pool.emplace_back([state, &profile] { state->Work(profile); });
        }
        for (auto& t : pool) {
            t.join();
        }
        state->finished = true;
    }};
    if (out.shaders) {
        u64 seen = ~u64{};
        auto moved = std::chrono::steady_clock::now();
        while (!state->finished) {
            std::this_thread::sleep_for(std::chrono::milliseconds(level ? 10 : 50));
            const u64 beat = state->shaders.scanned + state->done;
            const auto now = std::chrono::steady_clock::now();
            if (beat != seen) {
                seen = beat;
                moved = now;
            } else if (now - moved > StallLimit) {
                out.stalled = true;
                break;
            }
            if (progress) {
                progress(state->done, out.shaders);
            }
        }
    }
    if (out.stalled) {
        state->stop = true;
        state->shaders.remaining = 0;
        driver.detach();
        std::printf("Shader prebuild: no progress for %lld s, %u of %u shaders done: the rest is "
                    "left (stalled)\n",
                    (long long)StallLimit.count(), state->done.load(), out.shaders);
        return;
    }
    driver.join();
    if (progress && out.shaders) {
        progress(out.shaders, out.shaders);
    }
    out.built = state->built;
    out.matched = state->matched;
    out.missing = state->missing;
    out.failed = state->failed;
    out.taken = state->taken;
    out.programs = std::move(state->written);
    for (const auto& reason : state->failures) {
        std::printf("Shader prebuild: %s\n", reason.c_str());
    }

    // The section's pipeline keys whose stages all have a permutation in the cache now, with
    // the cache's permutation hashes. Graphics keys without dynamic vertex input state would
    // need this device's vertex formats, which the list does not have.
    std::unordered_map<u64, u32> perm_record; // this section's permutations
    for (const u32 index : section.records) {
        perm_record.emplace(list->records[index].PermHash(), index);
    }
    for (const u32 key_index : section.keys) {
        const auto& blob = list->keys[key_index];
        const auto stages = KeyStages(blob);
        std::vector<u64> perms(stages.size());
        bool usable = !stages.empty();
        for (size_t i = 0; i < stages.size() && usable; ++i) {
            if (stages[i]) {
                const auto rec = perm_record.find(stages[i]);
                usable = rec != perm_record.end() && (perms[i] = state->canonical[rec->second]);
            }
        }
        const bool graphics = stages.size() == MaxShaderStages;
        if (!usable || (graphics && !instance.IsVertexInputDynamicState())) {
            ++out.keys_skipped;
            continue;
        }
        try {
            Serialization::Archive ar{std::vector<u8>{blob}};
            Serialization::Reader reader{ar};
            u32 version{}, kind{};
            reader.Read(version);
            reader.Read(kind);
            Serialization::Archive key_ar;
            Serialization::Writer writer{key_ar};
            writer.Write(version);
            writer.Write(kind);
            std::string name;
            if (!graphics) {
                ComputePipelineKey compute{};
                compute.Deserialize(ar);
                compute.value = perms[0];
                name = fmt::format("c_{:#018x}", compute.value);
                ComputePipeline::SerializationSupport sdata{};
                compute.Serialize(key_ar);
                sdata.Serialize(key_ar);
            } else {
                GraphicsPipelineKey graphics_key{};
                graphics_key.Deserialize(ar);
                GraphicsPipeline::SerializationSupport sdata{};
                sdata.Deserialize(ar);
                for (u32 i = 0; i < MaxShaderStages; ++i) {
                    graphics_key.stage_hashes[i] = perms[i];
                }
                name = fmt::format("g_{:#018x}", std::hash<GraphicsPipelineKey>{}(graphics_key));
                // The auxiliary tessellation stages of rect and quad lists, made from the
                // fragment stage's runtime info as GraphicsPipeline does.
                const bool rect = graphics_key.prim_type == AmdGpu::PrimitiveType::RectList;
                const bool quad = graphics_key.prim_type == AmdGpu::PrimitiveType::QuadList;
                if (!saved_keys.contains(name) && (rect || quad) &&
                    !graphics_key.stage_hashes[u32(SwStage::TessellationControl)]) {
                    Shader::RuntimeInfo fs_runtime{};
                    fs_runtime.Initialize(HwStage::Fragment, SwStage::Fragment);
                    if (const u64 fs = stages[u32(SwStage::Fragment)]) {
                        fs_runtime = list->records[perm_record.at(fs)].runtime;
                    }
                    using Shader::Backend::SPIRV::AuxShaderType;
                    sdata.tcs = Shader::Backend::SPIRV::EmitAuxilaryTessShader(
                        quad ? AuxShaderType::QuadListTCS : AuxShaderType::RectListTCS, fs_runtime.hw.fs);
                    sdata.tes = Shader::Backend::SPIRV::EmitAuxilaryTessShader(
                        AuxShaderType::PassthroughTES, fs_runtime.hw.fs);
                }
                graphics_key.Serialize(key_ar);
                sdata.Serialize(key_ar);
            }
            if (!saved_keys.insert(name).second) {
                ++out.keys_saved;
                continue;
            }
            std::vector<u8> bytes{key_ar.TakeOff()};
            out.keys.push_back(bytes);
            db.Save(Storage::BlobType::PipelineKey, name, std::move(bytes));
            ++out.keys_written;
        } catch (...) {
            ++out.keys_skipped;
        }
    }
    db.Flush(); // the warm-up reads what was written
}

u32 PipelineCache::Prebuild(const std::function<void(u32, u32)>& progress) {
    level_cache = this;
    if (!RncSettings::Get().prebuild_shaders || !EmulatorSettings.IsPipelineCacheEnabled() ||
        EmulatorSettings.IsPipelineCacheArchived()) {
        return 0;
    }
    const auto started = std::chrono::steady_clock::now();
    const auto list = ReadList();
    if (!list) {
        return 0;
    }
    const bool throws = rnc_assert_throws;
    rnc_assert_throws = true;
    struct Restore {
        bool value;
        ~Restore() { rnc_assert_throws = value; }
    } restore{throws};
    CheckCacheProfile(); // opens the store, and clears it when made for another GPU or build
    {
        std::scoped_lock lock{list_mutex};
        session_list = list; // the levels' sections build on their loading screens
    }
    if (const char* classes = std::getenv("RNC_PREBUILD_CLASSES"); classes && classes[0]) {
        ClassifyList(list, profile, classes); // a list maker's run: the cache is left alone
        return 0;
    }
    if (SectionComplete(*list, 0)) {
        std::printf("Shader prebuild: cache complete for this list (%zu level sections)\n",
                    list->sections.size() - 1);
        return 0;
    }
    RncSectionBuild out;
    BuildListSection(list, 0, out, progress);
    if (out.no_dump) {
        std::printf("Shader prebuild: the dump folder is unknown; skipped\n");
        return 0;
    }
    MarkComplete(*list, 0);
    std::printf("Shader prebuild: %u shaders built from %u list records in %.2f s (%u threads): %u "
                "records matched the cache, "
                "%u not in the dump, %u failed; %u pipeline keys written, %u in the cache, %u skipped "
                "(%s, %zu level sections)\n",
                out.built, out.shaders,
                std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(),
                out.threads, out.matched, out.missing, out.failed, out.keys_written, out.keys_saved,
                out.keys_skipped, list->path.c_str(), list->sections.size() - 1);
    return out.built;
}

bool PipelineCache::LevelLoading(u32 level) {
    if (level == 0 || level > MaxLevel || level >= level_states.size()) {
        return false;
    }
    auto& state = level_states[level];
    auto expected = LevelState::None;
    if (!state.compare_exchange_strong(expected, LevelState::Building)) {
        return expected != LevelState::Ready; // known: already built, or building
    }
    std::shared_ptr<const RncPipelineList> list;
    {
        std::scoped_lock lock{list_mutex};
        list = session_list;
    }
    if (!list || !list->sections.contains(level) || !Storage::DataBase::Instance().ConcurrentReads()) {
        state = LevelState::Ready;
        return false;
    }
    if (SectionComplete(*list, level)) {
        std::printf("Shader prebuild: level %u: cache complete for this list\n", level);
        state = LevelState::Ready;
        return false;
    }
    std::printf("Shader prebuild: level %u: building its section (%zu shaders, %zu pipelines)\n",
                level, list->sections.at(level).records.size(), list->sections.at(level).keys.size());
    std::thread{[this, list, level] {
        Common::SetCurrentThreadName("rnc:LevelShaders");
        rnc_assert_throws = true;
        const auto started = std::chrono::steady_clock::now();
        RncSectionBuild out;
        BuildListSection(list, level, out, {});
        if (out.no_dump) {
            std::printf("Shader prebuild: level %u: the dump folder is unknown; skipped\n", level);
            level_states[level] = LevelState::Ready;
            return;
        }
        if (!out.stalled) {
            MarkComplete(*list, level);
        }
        std::printf("Shader prebuild: level %u: %u shaders built, %u of %u list records matched the "
                    "cache, %u not in the dump, %u failed, %u taken by the game; %u pipeline keys "
                    "written, %u in the cache, %u skipped, in %.2f s (%u threads)\n",
                    level, out.built, out.matched, out.shaders, out.missing, out.failed,
                    out.taken + out.in_use, out.keys_written, out.keys_saved, out.keys_skipped,
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(),
                    out.threads);
        if (out.keys.empty()) {
            level_states[level] = LevelState::Ready;
            return;
        }
        level_states[level] = LevelState::Loading;
        std::scoped_lock lock{level_mutex};
        level_inbox.push_back({level, std::move(out.keys), std::move(out.programs), started});
        level_inbox_pending.store(true, std::memory_order_release);
    }}.detach();
    return true;
}

bool PipelineCache::LevelReady(u32 level) const {
    return level >= level_states.size() ||
           (level_states[level] != LevelState::Building && level_states[level] != LevelState::Loading);
}

} // namespace Vulkan

// rnc: src/runtime_levels.c, on the game's level loads.
extern "C" int rnc_gpu_level_load(int level) {
    auto* cache = Vulkan::level_cache.load();
    return cache && level > 0 && cache->LevelLoading(u32(level));
}

extern "C" int rnc_gpu_level_ready(int level) {
    auto* cache = Vulkan::level_cache.load();
    return !cache || level <= 0 || cache->LevelReady(u32(level));
}
