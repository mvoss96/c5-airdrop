// Apple's binary property list ("bplist00"): the body format of AirDrop requests and
// answers. Reads the types AirDrop uses and writes dictionaries of them.
#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace c5::pc {

struct Plist;
using PlistArray = std::vector<Plist>;
using PlistDict = std::vector<std::pair<std::string, Plist>>;     // in file order
using PlistData = std::vector<uint8_t>;

// One value. Dates and UIDs are not used by AirDrop and are read as null.
struct Plist {
    std::variant<std::monostate, bool, int64_t, double, std::string, PlistData, PlistArray,
                 PlistDict>
        v;

    Plist() = default;
    Plist(bool b) : v(b) {}
    Plist(int64_t i) : v(i) {}
    Plist(std::string s) : v(std::move(s)) {}
    Plist(const char *s) : v(std::string(s)) {}
    Plist(PlistData d) : v(std::move(d)) {}
    Plist(PlistArray a) : v(std::move(a)) {}
    Plist(PlistDict d) : v(std::move(d)) {}

    // The value of key in a dictionary, or nullptr.
    const Plist *get(const std::string &key) const;
    const std::string *str() const { return std::get_if<std::string>(&v); }
    const PlistData *data() const { return std::get_if<PlistData>(&v); }
    const PlistArray *array() const { return std::get_if<PlistArray>(&v); }
    const PlistDict *dict() const { return std::get_if<PlistDict>(&v); }
    std::optional<int64_t> integer() const;
    std::optional<bool> boolean() const;
};

// Parse a binary plist; nullopt if it is malformed.
std::optional<Plist> plist_read(std::span<const uint8_t> bytes);
// Encode a value as a binary plist.
std::vector<uint8_t> plist_write(const Plist &value);

}  // namespace c5::pc
