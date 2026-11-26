// Upload bodies: DvZip and gzip around odc and newc cpio, in any chunking, and safe paths.
#include <zlib.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "check.h"
#include "paths.hpp"
#include "upload.hpp"

using namespace c5::pc;
namespace fs = std::filesystem;
using Files = std::vector<std::pair<std::string, std::vector<uint8_t>>>;

namespace {

fs::path fresh_dir(const char *name)
{
    const fs::path d = fs::temp_directory_path() / "c5pc-tests" / name;
    fs::remove_all(d);
    fs::create_directories(d);
    return d;
}

std::vector<uint8_t> read_file(const fs::path &p)
{
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
}

Files sample()
{
    std::mt19937 rng(7);
    std::vector<uint8_t> big(300 * 1024);               // spans three DvZip records
    for (auto &b : big) {
        b = static_cast<uint8_t>(rng() % 16);
    }
    return {{"photo.jpg", big},
            {"Gr\xc3\xbc\xc3\x9f" "e.txt", {'h', 'i'}},
            {"empty.bin", {}},
            {"._photo.jpg", {'m', 'e', 't', 'a'}}};     // AppleDouble: skipped
}

void feed_in_steps(UploadDecoder &d, const std::vector<uint8_t> &body, size_t step)
{
    for (size_t pos = 0; pos < body.size() && !d.done(); pos += step) {
        d.feed({body.data() + pos, std::min(step, body.size() - pos)});
    }
}

void check_saved(const fs::path &dir, const Files &files)
{
    CHECK(read_file(dir / "photo.jpg") == files[0].second);
    CHECK(read_file(dir / utf8_path("Gr\xc3\xbc\xc3\x9f" "e.txt")) == files[1].second);
    CHECK(fs::exists(dir / "empty.bin") && fs::file_size(dir / "empty.bin") == 0);
    CHECK(!fs::exists(dir / "._photo.jpg"));
}

void test_dvzip(size_t step)
{
    const fs::path dir = fresh_dir("dvzip");
    const Files files = sample();
    UploadDecoder d(dir);
    feed_in_steps(d, pack_dvzip(files), step);
    CHECK(d.done());
    CHECK(d.finish());
    CHECK_EQ(d.saved().size(), 3);
    check_saved(dir, files);
}

// newc cpio, gzip-compressed, as older senders use.
std::vector<uint8_t> newc_gzip(const Files &files)
{
    std::vector<uint8_t> cpio;
    auto entry = [&](const std::string &name, uint32_t mode, const std::vector<uint8_t> &data) {
        char h[111];
        std::snprintf(h, sizeof(h), "070701%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x",
                      1u, mode, 0u, 0u, 1u, 0u, static_cast<unsigned>(data.size()), 0u, 0u, 0u,
                      0u, static_cast<unsigned>(name.size() + 1), 0u);
        cpio.insert(cpio.end(), h, h + 110);
        cpio.insert(cpio.end(), name.begin(), name.end());
        cpio.push_back(0);
        while (cpio.size() % 4) {
            cpio.push_back(0);
        }
        cpio.insert(cpio.end(), data.begin(), data.end());
        while (cpio.size() % 4) {
            cpio.push_back(0);
        }
    };
    entry(".", 040755, {});
    for (const auto &[name, data] : files) {
        entry("./" + name, 0100644, data);
    }
    entry("TRAILER!!!", 0, {});
    z_stream z{};
    deflateInit2(&z, 6, Z_DEFLATED, 31, 8, Z_DEFAULT_STRATEGY);
    std::vector<uint8_t> out(deflateBound(&z, static_cast<uLong>(cpio.size())));
    z.next_in = cpio.data();
    z.avail_in = static_cast<uInt>(cpio.size());
    z.next_out = out.data();
    z.avail_out = static_cast<uInt>(out.size());
    deflate(&z, Z_FINISH);
    out.resize(z.total_out);
    deflateEnd(&z);
    return out;
}

void test_gzip_newc(size_t step)
{
    const fs::path dir = fresh_dir("gzip");
    const Files files = sample();
    UploadDecoder d(dir);
    try {
        feed_in_steps(d, newc_gzip(files), step);
    } catch (const UploadError &e) {
        std::fprintf(stderr, "gzip, step %zu: %s\n", step, e.what());
    }
    CHECK(d.done());
    check_saved(dir, files);
}

void test_incomplete()
{
    const fs::path dir = fresh_dir("incomplete");
    const auto body = pack_dvzip(sample());
    UploadDecoder d(dir);
    d.feed({body.data(), body.size() / 2});
    CHECK(!d.done());
    CHECK(!d.finish());
}

void test_safe_target()
{
    const fs::path dir = fresh_dir("safe");
    std::map<std::string, fs::path> placed;
    CHECK(safe_target(dir, "../../evil.txt", placed) == dir / "evil.txt");
    CHECK(safe_target(dir, "/abs/x.txt", placed) == dir / "abs" / "x.txt");
    CHECK(safe_target(dir, "C:\\Windows\\x.txt", placed) == dir / "Windows" / "x.txt");
    CHECK(safe_target(dir, "IMG.pvt/IMG.HEIC", placed) == dir / "IMG.HEIC");
    CHECK(safe_target(dir, "PHMediaFormatConversionRequest-32D4/IMG_5474.pvt/IMG_5474.jpg", placed) ==
          dir / "IMG_5474.jpg");
    CHECK(safe_target(dir, "Urlaub.pvt", placed) == dir / "Urlaub.pvt");     // a file of that name
    std::ofstream(dir / "taken.txt") << "x";
    CHECK(safe_target(dir, "taken.txt", placed) == dir / "taken (1).txt");
    // an iPhone's temporary folder is dropped; a folder of that name alone is kept
    CHECK(safe_target(dir, "./NSIRD_AirDrop_g9uFAN/IMG.MOV", placed) == dir / "IMG.MOV");
    std::ofstream(dir / "IMG.MOV") << "x";
    CHECK(safe_target(dir, "./NSIRD_AirDrop_y6dVkn/IMG.MOV", placed) == dir / "IMG (1).MOV");
    CHECK(safe_target(dir, "NSIRD_x", placed) == dir / "NSIRD_x");
}

// A converted Live Photo arrives as its photo and video, without the iPhone's folders.
void test_live_photo()
{
    const fs::path dir = fresh_dir("live");
    UploadDecoder d(dir);
    d.feed(pack_dvzip({{"PHMediaFormatConversionRequest-3FA5/IMG_5475.pvt/IMG_5475.MOV", {'v'}},
                       {"PHMediaFormatConversionRequest-3FA5/IMG_5475.pvt/IMG_5475.jpg", {'p'}},
                       {"PHMediaFormatConversionRequest-3FA5/IMG_5475.pvt/metadata.plist", {'m'}}}));
    CHECK(d.finish());
    CHECK(read_file(dir / "IMG_5475.jpg") == std::vector<uint8_t>{'p'});
    CHECK(read_file(dir / "IMG_5475.MOV") == std::vector<uint8_t>{'v'});
    CHECK(!fs::exists(dir / "metadata.plist"));
    CHECK(std::distance(fs::directory_iterator(dir), fs::directory_iterator{}) == 2);
}

// A folder sent twice arrives as "Folder" and "Folder (1)", each with all its files.
void test_folder_twice()
{
    const fs::path dir = fresh_dir("twice");
    const auto folder = [] {
        return pack_dvzip({{"Ordner/a.txt", {'1'}}, {"Ordner/Unter/b.txt", {'2'}}});
    };
    for (int i = 0; i < 2; i++) {
        UploadDecoder d(dir);
        const auto body = folder();
        d.feed(body);
        CHECK(d.finish());
    }
    CHECK(read_file(dir / "Ordner" / "a.txt") == std::vector<uint8_t>{'1'});
    CHECK(read_file(dir / "Ordner (1)" / "a.txt") == std::vector<uint8_t>{'1'});
    CHECK(read_file(dir / "Ordner (1)" / "Unter" / "b.txt") == std::vector<uint8_t>{'2'});
    CHECK(!fs::exists(dir / "Ordner" / "a (1).txt"));
}

}  // namespace

int main()
{
    for (size_t step : {size_t{1}, size_t{4093}, size_t{1} << 20}) {
        test_dvzip(step);
        test_gzip_newc(step);
    }
    test_incomplete();
    test_safe_target();
    test_live_photo();
    test_folder_twice();
    return check_summary("upload");
}
