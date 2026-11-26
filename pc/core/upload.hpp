// Unpacks an AirDrop /Upload body while it arrives and writes each file as its bytes come.
//
// Body: DvZip records (4-byte big-endian header, then the payload; bit 31 set means
// stored, otherwise a zlib stream; the low 31 bits are the length), or gzip on older
// senders. Either way the result is an odc (070707) or newc (070701/2) cpio archive.
#pragma once
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace c5::pc {

class UploadError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class UploadDecoder {
public:
    explicit UploadDecoder(std::filesystem::path dir);
    ~UploadDecoder();

    // Feed body bytes in any chunking. Throws UploadError on malformed data.
    void feed(std::span<const uint8_t> bytes);
    // The archive's trailer arrived: everything is written.
    bool done() const { return done_; }
    // Close a file left open by an incomplete archive; returns false if incomplete.
    bool finish();

    const std::vector<std::filesystem::path> &saved() const { return saved_; }
    const std::string &current_name() const { return name_; }
    uint64_t current_size() const { return size_; }
    uint64_t current_left() const { return left_; }
    uint64_t written() const { return written_; }   // file bytes written so far, all files

private:
    struct Inflater;
    void inflate_into(std::span<const uint8_t> in, bool gzip);
    void consume();
    bool start_entry();
    void close_file();

    std::filesystem::path dir_;
    enum class Mode { Unknown, DvZip, Gzip } mode_ = Mode::Unknown;
    std::unique_ptr<Inflater> gz_;
    std::vector<uint8_t> raw_;                  // DvZip bytes not yet unpacked
    std::vector<uint8_t> buf_;                  // cpio bytes not yet consumed
    size_t buf_pos_ = 0;
    std::ofstream file_;
    std::filesystem::path path_;
    std::string name_;
    uint64_t size_ = 0, left_ = 0, pad_ = 0, written_ = 0;
    bool done_ = false;
    std::vector<std::filesystem::path> saved_;
    std::map<std::string, std::filesystem::path> placed_;   // see safe_target
};

// Map an archive path into dir: drop absolute and ".." parts, an iPhone's temporary
// folders ("NSIRD_...", "PHMediaFormatConversionRequest-...") and a Live Photo's ".pvt"
// folder around its photo and video. Its first part gets " (1)", " (2)" ... when that name is taken in
// dir; placed remembers where each folder went in this upload, so all entries of a
// folder land in the same new folder.
std::filesystem::path safe_target(const std::filesystem::path &dir, const std::string &name,
                                  std::map<std::string, std::filesystem::path> &placed);

// The odc cpio header of one entry, followed by its NUL-terminated name.
std::vector<uint8_t> cpio_odc_header(const std::string &name, uint32_t mode, uint64_t size,
                                     uint32_t ino, uint64_t mtime = 0);

// Archive bytes per DvZip record; receivers reject larger records (lessons.md).
constexpr size_t kDvZipGrain = 128 * 1024;

// Frames a byte stream as DvZip: one zlib stream per kDvZipGrain input bytes, then four
// zero bytes. Hands each finished record to out.
class DvZipWriter {
public:
    explicit DvZipWriter(std::function<void(std::span<const uint8_t>)> out) : out_(std::move(out)) {}
    void write(std::span<const uint8_t> bytes);
    void finish();

private:
    void emit(size_t n);
    std::function<void(std::span<const uint8_t>)> out_;
    std::vector<uint8_t> buf_;
};

// Pack files (in memory) into an odc cpio archive framed as DvZip.
std::vector<uint8_t> pack_dvzip(const std::vector<std::pair<std::string, std::vector<uint8_t>>> &files);

}  // namespace c5::pc
