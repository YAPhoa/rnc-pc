// SPDX-License-Identifier: GPL-2.0-or-later
// rnc: bug reports (rnc_report.h).
#include "rnc_report.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>
#include <vector>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function" // miniz's zlib-named wrappers (static inline)
#include <miniz.h>
#pragma GCC diagnostic pop

// The report's JPEG: stb_image_write (third_party/stb, public domain), private to this file.
#pragma GCC diagnostic push
#if defined(__clang__)
#pragma clang diagnostic ignored "-Weverything"
#else
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define STBI_WRITE_NO_STDIO
#include "../../third_party/stb/stb_image_write.h"
#pragma GCC diagnostic pop

namespace RncReport {

namespace {

namespace fs = std::filesystem;

std::mutex config_mutex;
fs::path save_folder;
std::function<void(const std::string&)> show;
std::function<fs::path()> shader_folder;
// The waiting request's number (0: none). Its 3 s timer writes it only while it is still the one
// waiting, so a timer left from a request the presenter took never claims a newer one.
std::atomic<std::uint64_t> pending{0};
std::atomic<std::uint64_t> requests{0};

std::string Utf8(const fs::path& path) {
    const auto u8 = path.u8string();
    return std::string(u8.begin(), u8.end());
}

// With '/' on every system, as zip entry names are.
std::string GenericUtf8(const fs::path& path) {
    const auto u8 = path.generic_u8string();
    return std::string(u8.begin(), u8.end());
}

std::string ReadAll(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return file ? std::string(std::istreambuf_iterator<char>(file), {}) : std::string();
}

std::string Home() {
#ifdef _WIN32
    const char* home = std::getenv("USERPROFILE");
#else
    const char* home = std::getenv("HOME");
#endif
    return home ? home : "";
}

std::string Stamp() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char text[32];
    std::strftime(text, sizeof text, "%Y%m%d-%H%M%S", &local);
    return text;
}

// Quality 90: a 4K frame in 1-3 MB, still sharp enough to read text and see artifacts.
std::string Jpeg(std::span<const std::uint8_t> rgba, std::uint32_t width, std::uint32_t height) {
    if (rgba.size() < size_t(width) * height * 4 || !width || !height) {
        return {};
    }
    std::string out;
    stbi_write_jpg_to_func(
        [](void* context, void* data, int size) {
            static_cast<std::string*>(context)->append(static_cast<const char*>(data), size_t(size));
        },
        &out, int(width), int(height), 4, rgba.data(), 90);
    return out;
}

// How long the logs may be and whether the pipeline records go in: the first try, then the ones
// when the zip came out too big (shorter logs, then no records: a log says more about a bug).
struct Limits {
    size_t log, crash;
    int crashes;
    bool records;
};
constexpr Limits Tries[] = {
    {8u << 20, 2u << 20, 3, true}, {2u << 20, 256u << 10, 1, true}, {2u << 20, 256u << 10, 1, false}};

bool Pack(const Limits& limits, const fs::path& save_dir, const fs::path& settings, const std::string& jpeg,
          const std::string& home, const fs::path& shader_cache, void*& data, size_t& size) {
    mz_zip_archive zip{};
    if (!mz_zip_writer_init_heap(&zip, 0, 1 << 20)) {
        return false;
    }
    bool ok = true;
    const auto add = [&](const std::string& name, const std::string& bytes, bool text) {
        ok &= mz_zip_writer_add_mem(&zip, name.c_str(), bytes.data(), bytes.size(),
                                    text ? MZ_DEFAULT_LEVEL : MZ_NO_COMPRESSION) != 0;
    };
    if (!jpeg.empty()) {
        add("screenshot.jpg", jpeg, false);
    }
    std::error_code ec;
    const fs::path saves = save_dir / "savedata";
    if (fs::is_directory(saves, ec)) {
        for (auto it = fs::recursive_directory_iterator(saves, ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec)) {
            if (it->is_regular_file(ec)) {
                add("savedata/" + GenericUtf8(fs::relative(it->path(), saves, ec)), ReadAll(it->path()), true);
            }
        }
    }
    const fs::path logs = save_dir / "log";
    if (const fs::path log = logs / "rnc-pc.log"; fs::is_regular_file(log, ec)) {
        add("log/rnc-pc.log", Redact(Trim(ReadAll(log), limits.log), home), true);
    }
    std::vector<fs::path> crashes;
    for (auto it = fs::directory_iterator(logs, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const std::string name = Utf8(it->path().filename());
        if (name.starts_with("crash-") && name.ends_with(".log")) {
            crashes.push_back(it->path());
        }
    }
    std::sort(crashes.rbegin(), crashes.rend()); // crash-<date>-<time>: newest first
    crashes.resize(std::min<size_t>(crashes.size(), size_t(limits.crashes)));
    for (const fs::path& crash : crashes) {
        add("log/" + Utf8(crash.filename()), Redact(Trim(ReadAll(crash), limits.crash), home), true);
    }
    if (fs::is_regular_file(settings, ec)) {
        add("settings.ini", Redact(ReadAll(settings), home), true);
    }
    // The pipeline records only: the compiled shaders (.spv, .meta) and binaries stay out. The
    // cache is a folder (shadPS4's archived cache, <serial>.zip, is off in this port).
    if (limits.records && !shader_cache.empty() && fs::is_directory(shader_cache, ec)) {
        const std::string folder = "shaders/" + Utf8(shader_cache.filename()) + "/";
        for (auto it = fs::directory_iterator(shader_cache, ec); !ec && it != fs::directory_iterator();
             it.increment(ec)) {
            const fs::path& file = it->path();
            if (it->is_regular_file(ec) && (file.extension() == ".rec" || file.extension() == ".key")) {
                add(folder + Utf8(file.filename()), ReadAll(file), true);
            }
        }
    }
    ok = ok && mz_zip_writer_finalize_heap_archive(&zip, &data, &size);
    if (!ok) {
        mz_zip_writer_end(&zip);
        return false;
    }
    mz_zip_writer_end(&zip); // the finished archive (data) is the caller's: mz_free
    return true;
}

} // namespace

void Configure(const fs::path& save_dir, std::function<void(const std::string&)> notice) {
    std::scoped_lock lock{config_mutex};
    save_folder = save_dir;
    show = std::move(notice);
}

void SetShaderCache(std::function<fs::path()> folder) {
    std::scoped_lock lock{config_mutex};
    shader_folder = std::move(folder);
}

void Request() {
    const std::uint64_t id = requests.fetch_add(1) + 1;
    std::uint64_t none = 0;
    if (!pending.compare_exchange_strong(none, id)) {
        return; // one is on its way
    }
    std::printf("Report: requested (F8)\n");
    std::thread([id] {
        std::this_thread::sleep_for(std::chrono::seconds(3));
        std::uint64_t mine = id;
        if (pending.compare_exchange_strong(mine, 0)) {
            std::printf("Report: no frame shown in 3 s; written without the picture\n");
            Write({}, 0, 0);
        }
    }).detach();
}

bool TakeRequest() {
    return pending.load(std::memory_order_relaxed) && pending.exchange(0) != 0;
}

std::string Redact(std::string text, const std::string& home) {
    if (home.size() < 2) {
        return text; // "/" alone would turn every path into ~
    }
    std::string other = home;
    std::replace(other.begin(), other.end(), '\\', '\x01');
    std::replace(other.begin(), other.end(), '/', '\\');
    std::replace(other.begin(), other.end(), '\x01', '/');
    for (const std::string& from : {home, other}) {
        for (size_t at = 0; (at = text.find(from, at)) != std::string::npos; at += 1) {
            text.replace(at, from.size(), "~");
        }
    }
    return text;
}

std::string Trim(const std::string& text, size_t limit) {
    if (text.size() <= limit) {
        return text;
    }
    const size_t head = limit / 8, tail = limit - head;
    return text.substr(0, head) + "\n[... " + std::to_string(text.size() - head - tail) +
           " bytes of the log left out ...]\n" + text.substr(text.size() - tail);
}

bool WriteZip(const fs::path& zip_path, const fs::path& save_dir, const fs::path& settings,
              std::span<const std::uint8_t> rgba, std::uint32_t width, std::uint32_t height, const std::string& home,
              std::string& error, const fs::path& shader_cache) {
    const std::string jpeg = Jpeg(rgba, width, height);
    void* data = nullptr;
    size_t size = 0;
    for (const Limits& limits : Tries) {
        if (data) {
            mz_free(data);
            data = nullptr;
        }
        if (!Pack(limits, save_dir, settings, jpeg, home, shader_cache, data, size)) {
            error = "cannot pack the files";
            return false;
        }
        if (size <= MaxBytes) {
            break;
        }
    }
    std::error_code ec;
    fs::create_directories(zip_path.parent_path(), ec);
    std::ofstream out(zip_path, std::ios::binary);
    const bool ok = out && out.write(static_cast<const char*>(data), std::streamsize(size)) && (out.close(), !out.fail());
    mz_free(data);
    if (!ok) {
        error = "cannot write " + Utf8(zip_path);
    }
    return ok;
}

void Write(std::span<const std::uint8_t> rgba, std::uint32_t width, std::uint32_t height) {
    fs::path save_dir;
    std::function<void(const std::string&)> notice;
    std::function<fs::path()> shaders;
    {
        std::scoped_lock lock{config_mutex};
        save_dir = save_folder;
        notice = show;
        shaders = shader_folder;
    }
    if (save_dir.empty()) {
        return;
    }
    const char* config = std::getenv("RNC_CONFIG");
    const fs::path settings = config && *config ? fs::path(config) : save_dir / "settings.ini";
    // Two reports in the same second: the second gets -2 (and so on) instead of replacing the first.
    const std::string stamp = "report-" + Stamp();
    std::string name = stamp + ".zip";
    std::error_code exists;
    for (int n = 2; fs::exists(save_dir / "reports" / name, exists) && n < 100; ++n) {
        name = stamp + "-" + std::to_string(n) + ".zip";
    }
    const fs::path zip = save_dir / "reports" / name;
    std::fflush(stdout); // the log's lines up to now are in the report
    std::string error;
    if (WriteZip(zip, save_dir, settings, rgba, width, height, Home(), error, shaders ? shaders() : fs::path())) {
        std::printf("Report: %s\n", Redact(Utf8(zip), Home()).c_str());
        if (notice) notice("Bug report saved in your save folder: reports/" + name);
    } else {
        std::printf("Report: failed (%s)\n", error.c_str());
        if (notice) notice("Bug report failed: " + error);
    }
}

} // namespace RncReport
