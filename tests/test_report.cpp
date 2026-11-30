// rnc: F8 bug reports (gpu/shim/rnc_report.h): what the zip holds (pipeline records, not shaders),
// and the home folder redacted.
#undef NDEBUG
#include "rnc_report.h"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include <miniz.h>
#pragma GCC diagnostic pop

namespace fs = std::filesystem;

static void Put(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

static std::string Entry(mz_zip_archive& zip, const char* name) {
    size_t size = 0;
    void* data = mz_zip_reader_extract_file_to_heap(&zip, name, &size, 0);
    if (!data) return "<missing>";
    std::string text(static_cast<const char*>(data), size);
    mz_free(data);
    return text;
}

int main() {
    // Redact: every spelling of the home folder, never a bare root.
    assert(RncReport::Redact("game /home/ann/dump, /home/ann", "/home/ann") == "game ~/dump, ~");
    assert(RncReport::Redact(R"(C:\Users\ann\dump and C:/Users/ann/save)", R"(C:\Users\ann)") == R"(~\dump and ~/save)");
    assert(RncReport::Redact("/home/ann", "/") == "/home/ann" && RncReport::Redact("x", "") == "x");

    const fs::path root = fs::temp_directory_path() / "rnc-report-test";
    fs::remove_all(root);
    const fs::path save = root / "save";
    const std::string binary("\x00\x01\xff save", 7);
    Put(save / "savedata/1/CUSA01047/rcps4/rcps4.save", binary);
    Put(save / "savedata/1/CUSA01047/rcps4.sce_sys/param.bin", "param");
    Put(save / "log/rnc-pc.log", "Game folder /home/ann/Games/CUSA01047\n");
    for (const char* crash : {"crash-20261101-100000.log", "crash-20261102-100000.log", "crash-20261103-100000.log",
                              "crash-20261104-100000.log"})
        Put(save / "log" / crash, std::string(crash) + " at /home/ann");
    Put(root / "settings.ini", "language=auto\n");
    std::vector<std::uint8_t> rgba(64 * 32 * 4);
    for (size_t i = 0; i < rgba.size(); ++i) rgba[i] = std::uint8_t(i * 7);

    // The shader cache: its pipeline records go in, its compiled shaders don't.
    const fs::path cache = root / "cache" / "CUSA01047-01.09";
    Put(cache / "0x1.rec", "record");
    Put(cache / "g_0x2.key", "key");
    Put(cache / "0x1_0.spv", "spirv");
    Put(cache / "0x1.meta", "meta");

    std::string error;
    const fs::path zip_path = save / "reports" / "report.zip";
    assert(RncReport::WriteZip(zip_path, save, root / "settings.ini", rgba, 64, 32, "/home/ann", error, cache));
    mz_zip_archive zip{};
    assert(mz_zip_reader_init_file(&zip, zip_path.string().c_str(), 0));
    assert(Entry(zip, "screenshot.jpg").starts_with("\xff\xd8\xff")); // a JPEG
    assert(Entry(zip, "savedata/1/CUSA01047/rcps4/rcps4.save") == binary); // saves as they are
    assert(Entry(zip, "savedata/1/CUSA01047/rcps4.sce_sys/param.bin") == "param");
    assert(Entry(zip, "log/rnc-pc.log") == "Game folder ~/Games/CUSA01047\n");
    assert(Entry(zip, "log/crash-20261104-100000.log") == "crash-20261104-100000.log at ~");
    assert(Entry(zip, "log/crash-20261102-100000.log") != "<missing>");
    assert(Entry(zip, "log/crash-20261101-100000.log") == "<missing>"); // the three newest only
    assert(Entry(zip, "settings.ini") == "language=auto\n");
    assert(Entry(zip, "shaders/CUSA01047-01.09/0x1.rec") == "record");
    assert(Entry(zip, "shaders/CUSA01047-01.09/g_0x2.key") == "key");
    assert(Entry(zip, "shaders/CUSA01047-01.09/0x1_0.spv") == "<missing>");
    assert(Entry(zip, "shaders/CUSA01047-01.09/0x1.meta") == "<missing>");
    assert(mz_zip_reader_get_num_files(&zip) == 10);
    mz_zip_reader_end(&zip);

    // No picture (a frozen game), no log or saves yet: still a report.
    const fs::path empty = root / "empty";
    fs::create_directories(empty);
    assert(RncReport::WriteZip(empty / "reports/r.zip", empty, empty / "settings.ini", {}, 0, 0, "/home/ann", error));
    zip = {};
    assert(mz_zip_reader_init_file(&zip, (empty / "reports/r.zip").string().c_str(), 0));
    assert(mz_zip_reader_get_num_files(&zip) == 0);
    mz_zip_reader_end(&zip);

    // Trim: a long log keeps its first eighth and its end, and says what it left out.
    assert(RncReport::Trim("short", 8) == "short");
    assert(RncReport::Trim(std::string(8, 'a') + std::string(56, 'b') + std::string(8, 'c'), 16) ==
           "aa\n[... 56 bytes of the log left out ...]\nbbbbbbcccccccc");
    // A log far over the limit (an uncompressible one: random bytes) still gives a zip GitHub takes.
    std::string noise(40u << 20, 0);
    std::uint32_t x = 1;
    for (char& c : noise) c = char((x = x * 1664525u + 1013904223u) >> 24);
    Put(save / "log/rnc-pc.log", noise);
    assert(RncReport::WriteZip(zip_path, save, root / "settings.ini", rgba, 64, 32, "/home/ann", error));
    assert(fs::file_size(zip_path) <= RncReport::MaxBytes);
    // Records count too: shorter logs make room for them first (8 + 18 MB over, 2 + 18 MB under)...
    Put(cache / "0x3.rec", noise.substr(0, 18u << 20));
    assert(RncReport::WriteZip(zip_path, save, root / "settings.ini", rgba, 64, 32, "/home/ann", error, cache));
    assert(fs::file_size(zip_path) <= RncReport::MaxBytes);
    zip = {};
    assert(mz_zip_reader_init_file(&zip, zip_path.string().c_str(), 0));
    assert(Entry(zip, "shaders/CUSA01047-01.09/0x1.rec") == "record");
    assert(Entry(zip, "log/rnc-pc.log").size() < (3u << 20));
    mz_zip_reader_end(&zip);
    // ...and records that would not fit even then are left out; the log stays.
    Put(cache / "0x4.rec", noise.substr(18u << 20, 6u << 20));
    assert(RncReport::WriteZip(zip_path, save, root / "settings.ini", rgba, 64, 32, "/home/ann", error, cache));
    assert(fs::file_size(zip_path) <= RncReport::MaxBytes);
    zip = {};
    assert(mz_zip_reader_init_file(&zip, zip_path.string().c_str(), 0));
    assert(Entry(zip, "shaders/CUSA01047-01.09/0x1.rec") == "<missing>");
    assert(Entry(zip, "log/rnc-pc.log") != "<missing>");
    mz_zip_reader_end(&zip);

    fs::remove_all(root);
    std::puts("report tests passed");
    return 0;
}
