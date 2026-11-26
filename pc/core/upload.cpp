#include "upload.hpp"

#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "paths.hpp"

namespace c5::pc {

namespace fs = std::filesystem;

struct UploadDecoder::Inflater {
    z_stream z{};
    bool open = false;
    ~Inflater()
    {
        if (open) {
            inflateEnd(&z);
        }
    }
};

UploadDecoder::UploadDecoder(fs::path dir) : dir_(std::move(dir)) {}

UploadDecoder::~UploadDecoder()
{
    finish();
}

// Inflate in completely; with gzip the stream continues over several calls.
void UploadDecoder::inflate_into(std::span<const uint8_t> in, bool gzip)
{
    Inflater local;
    Inflater &f = gzip ? *gz_ : local;
    if (!f.open) {
        if (inflateInit2(&f.z, gzip ? 31 : 15) != Z_OK) {
            throw UploadError("zlib init failed");
        }
        f.open = true;
    }
    f.z.next_in = const_cast<Bytef *>(in.data());
    f.z.avail_in = static_cast<uInt>(in.size());
    uint8_t out[65536];
    for (;;) {
        f.z.next_out = out;
        f.z.avail_out = sizeof(out);
        const int r = inflate(&f.z, Z_NO_FLUSH);
        buf_.insert(buf_.end(), out, out + (sizeof(out) - f.z.avail_out));
        if (r == Z_STREAM_END) {
            return;
        }
        if (r != Z_OK && r != Z_BUF_ERROR) {
            throw UploadError("corrupt zlib data");
        }
        if (f.z.avail_in == 0 && f.z.avail_out != 0) {
            if (!gzip) {
                throw UploadError("DvZip record ends inside its zlib stream");
            }
            return;                             // gzip: wait for more input
        }
    }
}

void UploadDecoder::feed(std::span<const uint8_t> bytes)
{
    if (done_ || bytes.empty()) {
        return;
    }
    if (mode_ == Mode::Unknown) {
        // The first two bytes tell gzip (1f 8b) from DvZip; keep them until both are here.
        raw_.insert(raw_.end(), bytes.begin(), bytes.end());
        if (raw_.size() < 2) {
            return;
        }
        mode_ = raw_[0] == 0x1f && raw_[1] == 0x8b ? Mode::Gzip : Mode::DvZip;
        std::vector<uint8_t> first;
        first.swap(raw_);
        if (mode_ == Mode::Gzip) {
            gz_ = std::make_unique<Inflater>();
        }
        feed(first);
        return;
    }
    if (mode_ == Mode::Gzip) {
        inflate_into(bytes, true);
    } else {
        raw_.insert(raw_.end(), bytes.begin(), bytes.end());
        size_t pos = 0;
        while (raw_.size() - pos >= 4) {
            const uint32_t hdr = static_cast<uint32_t>(raw_[pos]) << 24 | raw_[pos + 1] << 16 |
                                 raw_[pos + 2] << 8 | raw_[pos + 3];
            const uint32_t n = hdr & 0x7fffffff;
            if (raw_.size() - pos - 4 < n) {
                break;
            }
            const std::span<const uint8_t> payload(raw_.data() + pos + 4, n);
            pos += 4 + n;
            if (n == 0) {
                continue;                       // explicit end record
            }
            if (hdr & 0x80000000) {
                buf_.insert(buf_.end(), payload.begin(), payload.end());
            } else {
                inflate_into(payload, false);
            }
        }
        raw_.erase(raw_.begin(), raw_.begin() + static_cast<ptrdiff_t>(pos));
    }
    consume();
}

void UploadDecoder::consume()
{
    while (!done_) {
        const size_t avail = buf_.size() - buf_pos_;
        if (left_) {
            const size_t take = static_cast<size_t>(std::min<uint64_t>(left_, avail));
            if (!take) {
                break;
            }
            if (file_.is_open()) {
                file_.write(reinterpret_cast<const char *>(buf_.data() + buf_pos_),
                            static_cast<std::streamsize>(take));
                if (!file_) {
                    throw UploadError("cannot write " + path_utf8(path_));
                }
            }
            written_ += take;
            buf_pos_ += take;
            left_ -= take;
            if (!left_) {
                close_file();
            }
        } else if (pad_) {
            const size_t take = static_cast<size_t>(std::min<uint64_t>(pad_, avail));
            if (!take) {
                break;
            }
            buf_pos_ += take;
            pad_ -= take;
        } else if (!start_entry()) {
            break;
        }
    }
    if (buf_pos_ > 65536 || buf_pos_ == buf_.size()) {
        buf_.erase(buf_.begin(), buf_.begin() + static_cast<ptrdiff_t>(buf_pos_));
        buf_pos_ = 0;
    }
}

namespace {

uint64_t parse_num(const uint8_t *p, size_t n, int base)
{
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        const char c = static_cast<char>(p[i]);
        int d;
        if (c >= '0' && c <= '9') {
            d = c - '0';
        } else if (base == 16 && c >= 'a' && c <= 'f') {
            d = c - 'a' + 10;
        } else if (base == 16 && c >= 'A' && c <= 'F') {
            d = c - 'A' + 10;
        } else {
            throw UploadError("bad number in a cpio header");
        }
        if (d >= base) {
            throw UploadError("bad number in a cpio header");
        }
        v = v * static_cast<uint64_t>(base) + static_cast<uint64_t>(d);
    }
    return v;
}

// Whether a folder name is a Live Photo's, "IMG_5474.pvt" (any case).
bool is_live_photo(const fs::path &folder)
{
    std::string ext = path_utf8(folder.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".pvt";
}

}  // namespace

// Parse the next cpio header; false if more bytes are needed.
bool UploadDecoder::start_entry()
{
    const uint8_t *b = buf_.data() + buf_pos_;
    const size_t avail = buf_.size() - buf_pos_;
    if (avail < 6) {
        return false;
    }
    uint64_t mode, namesize, size, name_start, hdr_len, pad;
    if (std::memcmp(b, "070707", 6) == 0) {
        if (avail < 76) {
            return false;
        }
        mode = parse_num(b + 18, 6, 8);
        namesize = parse_num(b + 59, 6, 8);
        size = parse_num(b + 65, 11, 8);
        name_start = 76;
        hdr_len = 76 + namesize;
        pad = 0;
    } else if (std::memcmp(b, "070701", 6) == 0 || std::memcmp(b, "070702", 6) == 0) {
        if (avail < 110) {
            return false;
        }
        mode = parse_num(b + 14, 8, 16);
        size = parse_num(b + 54, 8, 16);
        namesize = parse_num(b + 94, 8, 16);
        name_start = 110;
        hdr_len = (110 + namesize + 3) & ~uint64_t{3};
        pad = (4 - (size & 3)) & 3;
    } else {
        throw UploadError("unknown cpio header");
    }
    if (namesize > 4096) {
        throw UploadError("cpio name too long");
    }
    if (avail < hdr_len) {
        return false;
    }
    std::string name(reinterpret_cast<const char *>(b + name_start), namesize);
    name.erase(name.find('\0') == std::string::npos ? name.size() : name.find('\0'));
    buf_pos_ += hdr_len;
    if (name == "TRAILER!!!") {
        done_ = true;
        return true;
    }
    name_ = path_utf8(utf8_path(name).filename());
    size_ = left_ = size;
    pad_ = pad;
    // Regular files only; "._" entries are AppleDouble metadata, not user data, and a Live
    // Photo's metadata.plist only pairs its photo and video for Apple's Photos.
    const bool live_metadata = name_ == "metadata.plist" && is_live_photo(utf8_path(name).parent_path().filename());
    if ((mode & 0170000) == 0100000 && name_.rfind("._", 0) != 0 && !live_metadata) {
        path_ = safe_target(dir_, name, placed_);
        fs::create_directories(path_.parent_path());
        file_.open(path_, std::ios::binary);
        if (!file_) {
            throw UploadError("cannot create " + path_utf8(path_));
        }
    }
    if (!left_) {
        close_file();
    }
    return true;
}

void UploadDecoder::close_file()
{
    if (file_.is_open()) {
        file_.close();
        saved_.push_back(path_);
    }
}

bool UploadDecoder::finish()
{
    if (file_.is_open()) {
        file_.close();                          // incomplete; kept so the user sees it
        return false;
    }
    return done_;
}

fs::path safe_target(const fs::path &dir, const std::string &name,
                     std::map<std::string, fs::path> &placed)
{
    // Split at '/' and '\' ourselves, so no part can carry a drive or root.
    fs::path rel;
    std::string part;
    auto add = [&] {
        if (!part.empty() && part != "." && part != ".." && part.find(':') == std::string::npos) {
            rel /= utf8_path(part);
        }
        part.clear();
    };
    for (char c : name) {
        if (c == '/' || c == '\\') {
            add();
        } else {
            part += c;
        }
    }
    add();
    // An iPhone puts each file in a temporary folder of its own: "NSIRD_AirDrop_g9uFAN/"
    // when sending originals, "PHMediaFormatConversionRequest-<UUID>/" when converting. A
    // Live Photo is a folder "IMG.pvt/" holding the photo and the video; on Windows the
    // two files stand side by side, as an import from an iPhone gives them.
    auto drop_first = [&rel] {
        fs::path rest;
        for (auto p = std::next(rel.begin()); p != rel.end(); ++p) {
            rest /= *p;
        }
        rel = rest;
    };
    while (std::distance(rel.begin(), rel.end()) > 1) {
        const std::string first = path_utf8(*rel.begin());
        if (first.rfind("NSIRD_", 0) == 0 || first.rfind("PHMediaFormatConversionRequest-", 0) == 0 ||
            is_live_photo(*rel.begin())) {
            drop_first();
        } else {
            break;
        }
    }
    if (rel.empty()) {
        rel = "unnamed";
    }
    // A file gets a free name of its own; a folder is placed once, and all later entries
    // under it follow.
    const fs::path first = *rel.begin();
    const bool folder = std::next(rel.begin()) != rel.end();
    auto it = folder ? placed.find(path_utf8(first)) : placed.end();
    if (it == placed.end()) {
        fs::path top = dir / first;
        const fs::path stem = top.stem(), ext = top.extension();
        for (int i = 1; fs::exists(top); i++) {
            fs::path next = stem;
            next += " (" + std::to_string(i) + ")";
            next += ext;
            top.replace_filename(next);
        }
        if (!folder) {
            return top;
        }
        it = placed.emplace(path_utf8(first), top).first;
    }
    fs::path target = it->second;
    for (auto p = std::next(rel.begin()); p != rel.end(); ++p) {
        target /= *p;
    }
    return target;
}

// ---- packing ---------------------------------------------------------------------------

std::vector<uint8_t> cpio_odc_header(const std::string &name, uint32_t mode, uint64_t size,
                                     uint32_t ino, uint64_t mtime)
{
    char h[77];
    std::snprintf(h, sizeof(h), "070707%06o%06o%06o%06o%06o%06o%06o%011llo%06o%011llo", 0u,
                  ino, mode, 0u, 0u, 1u, 0u, static_cast<unsigned long long>(mtime),
                  static_cast<unsigned>(name.size() + 1), static_cast<unsigned long long>(size));
    std::vector<uint8_t> out(h, h + 76);
    out.insert(out.end(), name.begin(), name.end());
    out.push_back(0);
    return out;
}

void DvZipWriter::write(std::span<const uint8_t> bytes)
{
    buf_.insert(buf_.end(), bytes.begin(), bytes.end());
    while (buf_.size() >= kDvZipGrain) {
        emit(kDvZipGrain);
    }
}

void DvZipWriter::finish()
{
    if (!buf_.empty()) {
        emit(buf_.size());
    }
    const uint8_t end[4] = {0, 0, 0, 0};        // explicit end record
    out_({end, 4});
}

// One record: 4-byte big-endian length, then a zlib stream of n buffered bytes. Level 1, as
// the Python sender: the stick's rate, not the compression, limits a transfer.
void DvZipWriter::emit(size_t n)
{
    uLongf len = compressBound(static_cast<uLong>(n));
    std::vector<uint8_t> rec(4 + len);
    compress2(rec.data() + 4, &len, buf_.data(), static_cast<uLong>(n), 1);
    for (int i = 0; i < 4; i++) {
        rec[i] = static_cast<uint8_t>(len >> (24 - 8 * i));
    }
    rec.resize(4 + len);
    buf_.erase(buf_.begin(), buf_.begin() + static_cast<ptrdiff_t>(n));
    out_(rec);
}

std::vector<uint8_t> pack_dvzip(
    const std::vector<std::pair<std::string, std::vector<uint8_t>>> &files)
{
    std::vector<uint8_t> out;
    DvZipWriter w([&](std::span<const uint8_t> rec) { out.insert(out.end(), rec.begin(), rec.end()); });
    uint32_t ino = 1;
    for (const auto &[name, data] : files) {
        w.write(cpio_odc_header("./" + name, 0100644, data.size(), ino++));
        w.write(data);
    }
    w.write(cpio_odc_header("TRAILER!!!", 0, 0, 0));
    w.finish();
    return out;
}

}  // namespace c5::pc
