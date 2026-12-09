#include "flasher.hpp"

#include <openssl/evp.h>
#include <zlib.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

#include "serial.hpp"

namespace c5::pc {

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Millis = std::chrono::milliseconds;

// ROM loader commands (esptool loader.py ESP_CMDS).
constexpr uint8_t kSync = 0x08;
constexpr uint8_t kWriteReg = 0x09;
constexpr uint8_t kReadReg = 0x0A;
constexpr uint8_t kSpiSetParams = 0x0B;
constexpr uint8_t kSpiAttach = 0x0D;
constexpr uint8_t kDeflBegin = 0x10;
constexpr uint8_t kDeflData = 0x11;
constexpr uint8_t kFlashMd5 = 0x13;
constexpr uint8_t kSecurityInfo = 0x14;

constexpr uint32_t kBlock = 0x400;             // the ROM loader's flash write block
constexpr uint32_t kChipIdC5 = 23;             // esptool targets/esp32c5.py IMAGE_CHIP_ID

// LP watchdogs (esptool targets/esp32c6.py, used by the C5 too).
constexpr uint32_t kWdtBase = 0x600B1C00;
constexpr uint32_t kWdtConfig0 = kWdtBase + 0x00;
constexpr uint32_t kWdtConfig1 = kWdtBase + 0x04;
constexpr uint32_t kWdtProtect = kWdtBase + 0x18;
constexpr uint32_t kSwdConfig = kWdtBase + 0x1C;
constexpr uint32_t kSwdProtect = kWdtBase + 0x20;
constexpr uint32_t kWdtKey = 0x50D83AA1;
constexpr uint32_t kSwdAutoFeed = 1u << 18;

void put32(std::vector<uint8_t> &v, uint32_t x)
{
    for (int i = 0; i < 4; i++) {
        v.push_back(static_cast<uint8_t>(x >> (8 * i)));
    }
}

uint32_t get32(const uint8_t *p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

// Time for a command that works through size bytes at per_mb seconds per megabyte.
Millis per_mb(double seconds, size_t size)
{
    return std::max<Millis>(3s, Millis(static_cast<int64_t>(seconds * 1000 * size / 1e6)));
}

std::string md5_hex(const std::vector<uint8_t> &data)
{
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int n = 0;
    EVP_Digest(data.data(), data.size(), md, &n, EVP_md5(), nullptr);
    std::string hex;
    for (unsigned i = 0; i < n; i++) {
        char b[3];
        std::snprintf(b, sizeof(b), "%02x", md[i]);
        hex += b;
    }
    return hex;
}

class RomLoader {
public:
    explicit RomLoader(const std::string &port) : name_(port) {}

    // Reset into the ROM loader and synchronise with it. A C5 without firmware restarts
    // every 4 s and its port is gone for a moment each time, so the port is opened again
    // when it was lost.
    void connect()
    {
        std::vector<uint8_t> sync = {0x07, 0x07, 0x12, 0x20};
        sync.insert(sync.end(), 32, 0x55);
        for (int attempt = 0; attempt < 5; attempt++) {
            try {
                open_port();
                reset_into_loader();
                for (int i = 0; i < 5; i++) {
                    try {
                        command(kSync, sync, 0, 100ms);
                        std::vector<uint8_t> p;
                        while (packet(p, Clock::now() + 100ms)) {   // 7 further SYNC answers
                        }
                        return;
                    } catch (const PortLost &) {
                        throw;
                    } catch (const FlashError &) {
                    }
                }
            } catch (const PortLost &) {
                port_.close();
                std::this_thread::sleep_for(200ms);
            }
        }
        throw FlashError("the chip's ROM loader does not answer");
    }

    // Response value of op; resp, if given, gets resp_len bytes of response data.
    uint32_t command(uint8_t op, const std::vector<uint8_t> &data, uint32_t chk, Millis timeout,
                     size_t resp_len = 0, std::vector<uint8_t> *resp = nullptr)
    {
        send(op, data, chk);
        const auto deadline = Clock::now() + timeout;
        std::vector<uint8_t> p;
        while (packet(p, deadline)) {
            if (p.size() < 8 || p[0] != 1 || p[1] != op) {
                continue;                       // e.g. a late SYNC answer
            }
            // Response data, then status (0: ok) and error code, then 2 reserved bytes.
            if (p.size() < 8 + resp_len + 2) {
                throw FlashError(name(op) + ": short answer");
            }
            if (p[8 + resp_len] != 0) {
                char e[64];
                std::snprintf(e, sizeof(e), ": error 0x%02x", p[9 + resp_len]);
                throw FlashError(name(op) + e);
            }
            if (resp) {
                resp->assign(p.begin() + 8, p.begin() + 8 + static_cast<ptrdiff_t>(resp_len));
            }
            return get32(&p[4]);
        }
        throw FlashError(name(op) + ": no answer");
    }

    uint32_t read_reg(uint32_t addr)
    {
        std::vector<uint8_t> d;
        put32(d, addr);
        return command(kReadReg, d, 0, 3s);
    }

    void write_reg(uint32_t addr, uint32_t value)
    {
        std::vector<uint8_t> d;
        for (uint32_t x : {addr, value, 0xFFFFFFFFu, 0u}) {   // address, value, mask, delay
            put32(d, x);
        }
        command(kWriteReg, d, 0, 3s);
    }

    uint32_t chip_id()
    {
        std::vector<uint8_t> info;
        command(kSecurityInfo, {}, 0, 3s, 20, &info);
        return get32(&info[12]);
    }

    // Restart into the chip's own firmware with the reset line (esptool HardReset over
    // USB).
    void start_firmware()
    {
        port_.set_dtr(false);
        port_.set_rts(true);
        std::this_thread::sleep_for(200ms);
        port_.set_rts(false);
        std::this_thread::sleep_for(200ms);
    }

private:
    class PortLost : public FlashError {
    public:
        using FlashError::FlashError;
    };

    // Open the port, waiting up to 5 s for it to appear.
    void open_port()
    {
        const auto deadline = Clock::now() + 5s;
        while (!port_.is_open() && !port_.open(name_)) {
            if (Clock::now() > deadline) {
                throw FlashError("cannot open " + name_);
            }
            std::this_thread::sleep_for(100ms);
        }
    }

    // esptool reset.py USBJTAGSerialReset. Windows passes DTR on only when RTS is set.
    void reset_into_loader()
    {
        port_.set_rts(false);
        port_.set_dtr(false);
        std::this_thread::sleep_for(100ms);
        port_.set_dtr(true);                    // boot pin low: download mode
        port_.set_rts(false);
        std::this_thread::sleep_for(100ms);
        port_.set_rts(true);                    // reset
        port_.set_dtr(false);
        port_.set_rts(true);
        std::this_thread::sleep_for(100ms);
        port_.set_dtr(false);                   // out of reset
        port_.set_rts(false);
        rx_.clear();
        pos_ = 0;
        in_packet_ = false;
    }

    void send(uint8_t op, const std::vector<uint8_t> &data, uint32_t chk)
    {
        std::vector<uint8_t> pkt = {0x00, op, static_cast<uint8_t>(data.size()),
                                    static_cast<uint8_t>(data.size() >> 8)};
        put32(pkt, chk);
        pkt.insert(pkt.end(), data.begin(), data.end());
        std::vector<uint8_t> slip = {0xC0};
        for (uint8_t b : pkt) {
            if (b == 0xC0) {
                slip.insert(slip.end(), {0xDB, 0xDC});
            } else if (b == 0xDB) {
                slip.insert(slip.end(), {0xDB, 0xDD});
            } else {
                slip.push_back(b);
            }
        }
        slip.push_back(0xC0);
        if (!port_.write(slip.data(), slip.size())) {
            throw PortLost("writing to the port failed");
        }
    }

    // Next SLIP packet before deadline; bytes outside packets (the boot log) are skipped.
    bool packet(std::vector<uint8_t> &out, Clock::time_point deadline)
    {
        for (;;) {
            while (pos_ < rx_.size()) {
                const uint8_t b = rx_[pos_++];
                if (!in_packet_) {
                    if (b == 0xC0) {
                        in_packet_ = true;
                        escape_ = false;
                        cur_.clear();
                    }
                } else if (b == 0xC0) {
                    if (!cur_.empty()) {        // an empty one was an end taken for a start
                        in_packet_ = false;
                        out.swap(cur_);
                        return true;
                    }
                } else if (escape_) {
                    escape_ = false;
                    cur_.push_back(b == 0xDC ? 0xC0 : b == 0xDD ? 0xDB : b);
                } else if (b == 0xDB) {
                    escape_ = true;
                } else {
                    cur_.push_back(b);
                }
            }
            const auto left = std::chrono::duration_cast<Millis>(deadline - Clock::now());
            if (left <= 0ms) {
                return false;
            }
            uint8_t buf[1024];
            const int n = port_.read(buf, sizeof(buf), static_cast<uint32_t>(left.count()));
            if (n < 0) {
                throw PortLost("the port was lost");
            }
            rx_.assign(buf, buf + n);
            pos_ = 0;
        }
    }

    static std::string name(uint8_t op)
    {
        char b[32];
        std::snprintf(b, sizeof(b), "ROM command 0x%02x", op);
        return b;
    }

    std::string name_;
    SerialPort port_;
    std::vector<uint8_t> rx_;                   // last bytes read
    size_t pos_ = 0;                            // first byte of rx_ not yet parsed
    std::vector<uint8_t> cur_;                  // packet being parsed
    bool in_packet_ = false;
    bool escape_ = false;
};

}  // namespace

// Chips with USB Serial/JTAG by their ROM chip ID (esptool targets/*.py IMAGE_CHIP_ID).
std::string chip_name(uint32_t id)
{
    switch (id) {
    case 5: return "ESP32-C3";
    case 9: return "ESP32-S3";
    case 12: return "ESP32-C2";
    case 13: return "ESP32-C6";
    case 16: return "ESP32-H2";
    case 18: return "ESP32-P4";
    case 20: return "ESP32-C61";
    case 23: return "ESP32-C5";
    case 25: return "ESP32-H21";
    case 28: return "ESP32-H4";
    default: return "ESP32 (chip ID " + std::to_string(id) + ")";
    }
}

void flash_firmware(const std::string &port, const FirmwarePackage &pkg,
                    const std::function<void(uint64_t done, uint64_t total)> &progress)
{
    // Each part padded to 4 bytes and compressed, as esptool sends it.
    struct Job {
        uint32_t offset;
        std::vector<uint8_t> data;
        std::vector<uint8_t> packed;
    };
    std::vector<Job> jobs;
    uint64_t total = 0;
    for (const auto &part : pkg.parts) {
        Job j{part.offset, part.data, {}};
        j.data.resize((j.data.size() + 3) / 4 * 4, 0xFF);
        uLongf n = compressBound(static_cast<uLong>(j.data.size()));
        j.packed.resize(n);
        compress2(j.packed.data(), &n, j.data.data(), static_cast<uLong>(j.data.size()), 9);
        j.packed.resize(n);
        total += n;
        jobs.push_back(std::move(j));
    }

    RomLoader rom(port);
    rom.connect();
    if (const uint32_t id = rom.chip_id(); id != kChipIdC5) {
        rom.start_firmware();                   // leave the board as it was
        throw WrongChip(chip_name(id));
    }

    // The watchdogs keep running in the ROM loader when it is reached over USB
    // Serial/JTAG and would reset the chip while it writes (esptool esp32c3.py).
    rom.write_reg(kWdtProtect, kWdtKey);
    rom.write_reg(kWdtConfig0, 0);
    rom.write_reg(kWdtProtect, 0);
    rom.write_reg(kSwdProtect, kWdtKey);
    rom.write_reg(kSwdConfig, rom.read_reg(kSwdConfig) | kSwdAutoFeed);
    rom.write_reg(kSwdProtect, 0);

    std::vector<uint8_t> d;
    put32(d, 0);                                // default SPI flash pins
    put32(d, 0);                                // not legacy
    rom.command(kSpiAttach, d, 0, 3s);
    d.clear();
    // id, total size, block, sector, page, status mask
    for (uint32_t x : {0u, pkg.flash_size, 64u * 1024, 4u * 1024, 256u, 0xFFFFu}) {
        put32(d, x);
    }
    rom.command(kSpiSetParams, d, 0, 3s);

    uint64_t done = 0;
    for (const Job &j : jobs) {
        const uint32_t blocks = static_cast<uint32_t>((j.packed.size() + kBlock - 1) / kBlock);
        const uint32_t erase = static_cast<uint32_t>((j.data.size() + kBlock - 1) / kBlock * kBlock);
        d.clear();
        for (uint32_t x : {erase, blocks, kBlock, j.offset, 0u}) {   // last: not encrypted
            put32(d, x);
        }
        rom.command(kDeflBegin, d, 0, per_mb(30, erase));            // erases first
        for (uint32_t seq = 0; seq < blocks; seq++) {
            const size_t from = static_cast<size_t>(seq) * kBlock;
            const size_t len = std::min<size_t>(kBlock, j.packed.size() - from);
            d.clear();
            for (uint32_t x : {static_cast<uint32_t>(len), seq, 0u, 0u}) {
                put32(d, x);
            }
            d.insert(d.end(), j.packed.begin() + static_cast<ptrdiff_t>(from),
                     j.packed.begin() + static_cast<ptrdiff_t>(from + len));
            uint32_t chk = 0xEF;
            for (size_t i = from; i < from + len; i++) {
                chk ^= j.packed[i];
            }
            rom.command(kDeflData, d, chk, 10s);   // the ROM writes the block, then answers
            done += len;
            if (progress) {
                progress(done, total);
            }
        }
        d.clear();
        for (uint32_t x : {j.offset, static_cast<uint32_t>(j.data.size()), 0u, 0u}) {
            put32(d, x);
        }
        std::vector<uint8_t> md5;
        rom.command(kFlashMd5, d, 0, per_mb(8, j.data.size()), 32, &md5);
        if (std::string(md5.begin(), md5.end()) != md5_hex(j.data)) {
            char e[64];
            std::snprintf(e, sizeof(e), "verifying 0x%x failed", j.offset);
            throw FlashError(e);
        }
    }

    // Restart through the watchdog (esptool watchdog_reset); the RTS reset once left the
    // port hanging (lessons.md, "restart after flashing through the watchdog").
    rom.write_reg(kWdtProtect, kWdtKey);
    rom.write_reg(kWdtConfig1, 2000);
    rom.write_reg(kWdtConfig0, (1u << 31) | (5u << 28) | (1u << 8) | 2);
    try {
        rom.write_reg(kWdtProtect, 0);
    } catch (const FlashError &) {              // the chip may already be restarting
    }
}

std::string identify_chip(const std::string &port)
{
    RomLoader rom(port);
    rom.connect();
    const uint32_t id = rom.chip_id();
    rom.start_firmware();
    return chip_name(id);
}

}  // namespace c5::pc
