// Sending AirDrop through the stick (lessons.md, "AirDrop protocol: sending"): wake nearby
// devices, ask each for its name, then ask one to accept files and upload them.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "link.hpp"
#include "tls.hpp"

namespace c5::pc {

// A device that accepts files from us.
struct Peer {
    link::Mac mac{};
    std::string name;                           // e.g. "Marcus iPhone 16"
    std::string model;                          // e.g. "iPhone", may be empty
};

// The fe80:: address an Apple device uses on AWDL: the EUI-64 of its AWDL MAC.
link::Ipv6 link_local(const link::Mac &mac);

// The uniform type of a file, from its extension ("public.jpeg"; "public.data" if unknown).
std::string uniform_type(const std::filesystem::path &file);

// What sending a path transfers: a file's size, or the size of the files a folder holds.
uint64_t send_size(const std::filesystem::path &path);

class Sender {
public:
    // name: shown on the receiving device.
    Sender(Link &link, const TlsContext &tls, std::string name);

    // Wake nearby devices and ask each new one for its name, all at once, for duration or
    // until stop is set. found() is called (from worker threads) for each that accepts
    // files from us. Devices that have not answered by then are given up.
    void discover(const std::function<void(const Peer &)> &found, Millis duration,
                  const std::atomic<bool> &stop);

    enum class Result { Sent, Declined, Failed };
    enum class Phase { Asking, Uploading };
    // Ask peer to accept files and upload them. progress(phase, done, total) in file bytes.
    // On Failed, error says why.
    Result send(const Peer &peer, const std::vector<std::filesystem::path> &files,
                const std::function<void(Phase, uint64_t, uint64_t)> &progress,
                std::string &error);

private:
    Link &link_;
    const TlsContext &tls_;
    std::string name_;
    std::string sender_id_;                     // our AWDL MAC in hex, as our mDNS name
};

}  // namespace c5::pc
