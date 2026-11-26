// Binary plist layout: "bplist00", the objects, a table with the offset of each object,
// and a 32-byte trailer (offset size, reference size, object count, top object, table
// offset). Each object starts with a marker byte: high nibble type, low nibble size
// (0xF: the size follows as an integer object). Numbers are big-endian.
#include "plist.hpp"

#include <cstring>

namespace c5::pc {

const Plist *Plist::get(const std::string &key) const
{
    if (const PlistDict *d = dict()) {
        for (const auto &[k, val] : *d) {
            if (k == key) {
                return &val;
            }
        }
    }
    return nullptr;
}

std::optional<int64_t> Plist::integer() const
{
    if (const int64_t *i = std::get_if<int64_t>(&v)) {
        return *i;
    }
    return std::nullopt;
}

std::optional<bool> Plist::boolean() const
{
    if (const bool *b = std::get_if<bool>(&v)) {
        return *b;
    }
    return std::nullopt;
}

// ---- reading ---------------------------------------------------------------------------

namespace {

uint64_t be(const uint8_t *p, size_t n)
{
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        v = (v << 8) | p[i];
    }
    return v;
}

void append_utf8(std::string &out, uint32_t c)
{
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

class Reader {
public:
    explicit Reader(std::span<const uint8_t> b) : b_(b) {}

    std::optional<Plist> run()
    {
        if (b_.size() < 8 + 32 || std::memcmp(b_.data(), "bplist00", 8) != 0) {
            return std::nullopt;
        }
        const uint8_t *t = b_.data() + b_.size() - 32;
        off_size_ = t[6];
        ref_size_ = t[7];
        count_ = be(t + 8, 8);
        const uint64_t top = be(t + 16, 8);
        table_ = be(t + 24, 8);
        if (off_size_ < 1 || off_size_ > 8 || ref_size_ < 1 || ref_size_ > 8 ||
            top >= count_ || table_ + count_ * off_size_ > b_.size() - 32) {
            return std::nullopt;
        }
        return object(top, 0);
    }

private:
    // Offset of object i, or 0 if out of range.
    uint64_t offset(uint64_t i) const
    {
        if (i >= count_) {
            return 0;
        }
        const uint64_t o = be(b_.data() + table_ + i * off_size_, off_size_);
        return o >= 8 && o < table_ ? o : 0;
    }

    // Size from the marker's low nibble, or from the integer that follows it.
    bool size(uint64_t &pos, uint8_t low, uint64_t &n) const
    {
        if (low != 0xF) {
            n = low;
            return true;
        }
        if (pos >= table_ || (b_[pos] & 0xF0) != 0x10) {
            return false;
        }
        const size_t len = size_t{1} << (b_[pos] & 0x0F);
        if (len > 8 || pos + 1 + len > table_) {
            return false;
        }
        n = be(b_.data() + pos + 1, len);
        pos += 1 + len;
        return true;
    }

    std::optional<Plist> object(uint64_t i, int depth)
    {
        uint64_t pos = offset(i);
        if (!pos || depth > 32) {
            return std::nullopt;
        }
        const uint8_t m = b_[pos++];
        const uint8_t hi = m >> 4, low = m & 0x0F;
        uint64_t n = 0;
        switch (hi) {
        case 0x0:
            if (m == 0x08 || m == 0x09) {
                return Plist(m == 0x09);
            }
            return Plist();
        case 0x1: {
            const size_t len = size_t{1} << low;
            if (len > 8 || pos + len > table_) {
                return std::nullopt;
            }
            return Plist(static_cast<int64_t>(be(b_.data() + pos, len)));
        }
        case 0x2: {
            const size_t len = size_t{1} << low;
            if (pos + len > table_ || (len != 4 && len != 8)) {
                return std::nullopt;
            }
            Plist p;
            if (len == 8) {
                const uint64_t bits = be(b_.data() + pos, 8);
                double d;
                std::memcpy(&d, &bits, 8);
                p.v = d;
            } else {
                const uint32_t bits = static_cast<uint32_t>(be(b_.data() + pos, 4));
                float f;
                std::memcpy(&f, &bits, 4);
                p.v = static_cast<double>(f);
            }
            return p;
        }
        case 0x4:
            if (!size(pos, low, n) || pos + n > table_) {
                return std::nullopt;
            }
            return Plist(PlistData(b_.begin() + pos, b_.begin() + pos + n));
        case 0x5:
            if (!size(pos, low, n) || pos + n > table_) {
                return std::nullopt;
            }
            return Plist(std::string(reinterpret_cast<const char *>(b_.data() + pos), n));
        case 0x6: {
            if (!size(pos, low, n) || pos + 2 * n > table_) {
                return std::nullopt;
            }
            std::string s;
            for (uint64_t k = 0; k < n; k++) {
                uint32_t c = static_cast<uint32_t>(be(b_.data() + pos + 2 * k, 2));
                if (c >= 0xD800 && c < 0xDC00 && k + 1 < n) {       // surrogate pair
                    const uint32_t lo = static_cast<uint32_t>(be(b_.data() + pos + 2 * k + 2, 2));
                    c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                    k++;
                }
                append_utf8(s, c);
            }
            return Plist(std::move(s));
        }
        case 0xA: {
            if (!size(pos, low, n) || pos + n * ref_size_ > table_) {
                return std::nullopt;
            }
            PlistArray a;
            for (uint64_t k = 0; k < n; k++) {
                auto e = object(be(b_.data() + pos + k * ref_size_, ref_size_), depth + 1);
                if (!e) {
                    return std::nullopt;
                }
                a.push_back(std::move(*e));
            }
            return Plist(std::move(a));
        }
        case 0xD: {
            if (!size(pos, low, n) || pos + 2 * n * ref_size_ > table_) {
                return std::nullopt;
            }
            PlistDict d;
            for (uint64_t k = 0; k < n; k++) {
                auto key = object(be(b_.data() + pos + k * ref_size_, ref_size_), depth + 1);
                auto val = object(be(b_.data() + pos + (n + k) * ref_size_, ref_size_),
                                  depth + 1);
                if (!key || !key->str() || !val) {
                    return std::nullopt;
                }
                d.emplace_back(*key->str(), std::move(*val));
            }
            return Plist(std::move(d));
        }
        default:                                // date, UID, set: not used by AirDrop
            return Plist();
        }
    }

    std::span<const uint8_t> b_;
    uint8_t off_size_ = 0, ref_size_ = 0;
    uint64_t count_ = 0, table_ = 0;
};

// ---- writing ---------------------------------------------------------------------------

void put_be(std::vector<uint8_t> &out, uint64_t v, size_t n)
{
    for (size_t i = n; i-- > 0;) {
        out.push_back(static_cast<uint8_t>(v >> (8 * i)));
    }
}

size_t bytes_for(uint64_t v)
{
    return v < 0x100 ? 1 : v < 0x10000 ? 2 : v < 0x100000000ull ? 4 : 8;
}

// UTF-16 code units of a UTF-8 string, or empty if it is plain ASCII.
std::vector<uint16_t> utf16_if_needed(const std::string &s)
{
    bool ascii = true;
    for (unsigned char c : s) {
        ascii &= c < 0x80;
    }
    std::vector<uint16_t> out;
    if (ascii) {
        return out;
    }
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        uint32_t cp;
        size_t len;
        if (c < 0x80) {
            cp = c, len = 1;
        } else if ((c & 0xE0) == 0xC0) {
            cp = c & 0x1F, len = 2;
        } else if ((c & 0xF0) == 0xE0) {
            cp = c & 0x0F, len = 3;
        } else {
            cp = c & 0x07, len = 4;
        }
        for (size_t k = 1; k < len && i + k < s.size(); k++) {
            cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
        }
        i += len;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out.push_back(static_cast<uint16_t>(0xD800 + (cp >> 10)));
            out.push_back(static_cast<uint16_t>(0xDC00 + (cp & 0x3FF)));
        } else {
            out.push_back(static_cast<uint16_t>(cp));
        }
    }
    return out;
}

class Writer {
public:
    std::vector<uint8_t> run(const Plist &top)
    {
        count(top);
        ref_size_ = bytes_for(total_);
        out_.assign({'b', 'p', 'l', 'i', 's', 't', '0', '0'});
        emit(top);
        const uint64_t table = out_.size();
        const size_t off_size = bytes_for(table);
        for (uint64_t o : offsets_) {
            put_be(out_, o, off_size);
        }
        out_.insert(out_.end(), 6, 0);
        out_.push_back(static_cast<uint8_t>(off_size));
        out_.push_back(static_cast<uint8_t>(ref_size_));
        put_be(out_, offsets_.size(), 8);
        put_be(out_, 0, 8);                     // the top object comes first
        put_be(out_, table, 8);
        return std::move(out_);
    }

private:
    // Objects are numbered depth-first: a container, then its keys, then its values.
    void count(const Plist &p)
    {
        total_++;
        if (const PlistArray *a = p.array()) {
            for (const auto &e : *a) {
                count(e);
            }
        } else if (const PlistDict *d = p.dict()) {
            total_ += d->size();
            for (const auto &[k, val] : *d) {
                count(val);
            }
        }
    }

    void marker(uint8_t type, uint64_t n)
    {
        if (n < 15) {
            out_.push_back(static_cast<uint8_t>(type << 4 | n));
            return;
        }
        out_.push_back(static_cast<uint8_t>(type << 4 | 0x0F));
        const size_t len = bytes_for(n);
        out_.push_back(static_cast<uint8_t>(0x10 | (len == 1 ? 0 : len == 2 ? 1 : len == 4 ? 2 : 3)));
        put_be(out_, n, len);
    }

    void string(const std::string &s)
    {
        offsets_.push_back(out_.size());
        const auto u16 = utf16_if_needed(s);
        if (u16.empty()) {
            marker(0x5, s.size());
            out_.insert(out_.end(), s.begin(), s.end());
        } else {
            marker(0x6, u16.size());
            for (uint16_t c : u16) {
                put_be(out_, c, 2);
            }
        }
    }

    // Writes p and everything under it; returns p's object number.
    uint64_t emit(const Plist &p)
    {
        const uint64_t me = offsets_.size();
        if (const std::string *s = p.str()) {
            string(*s);
            return me;
        }
        offsets_.push_back(out_.size());
        if (const bool *b = std::get_if<bool>(&p.v)) {
            out_.push_back(*b ? 0x09 : 0x08);
        } else if (const int64_t *i = std::get_if<int64_t>(&p.v)) {
            const uint64_t u = static_cast<uint64_t>(*i);
            const size_t len = *i < 0 ? 8 : bytes_for(u);
            out_.push_back(static_cast<uint8_t>(0x10 | (len == 1 ? 0 : len == 2 ? 1 : len == 4 ? 2 : 3)));
            put_be(out_, u, len);
        } else if (const double *d = std::get_if<double>(&p.v)) {
            uint64_t bits;
            std::memcpy(&bits, d, 8);
            out_.push_back(0x23);
            put_be(out_, bits, 8);
        } else if (const PlistData *data = p.data()) {
            marker(0x4, data->size());
            out_.insert(out_.end(), data->begin(), data->end());
        } else if (const PlistArray *a = p.array()) {
            marker(0xA, a->size());
            const size_t refs = out_.size();
            out_.insert(out_.end(), a->size() * ref_size_, 0);
            for (size_t k = 0; k < a->size(); k++) {
                set_ref(refs + k * ref_size_, emit((*a)[k]));
            }
        } else if (const PlistDict *dict = p.dict()) {
            marker(0xD, dict->size());
            const size_t refs = out_.size();
            out_.insert(out_.end(), 2 * dict->size() * ref_size_, 0);
            for (size_t k = 0; k < dict->size(); k++) {
                set_ref(refs + k * ref_size_, offsets_.size());
                string((*dict)[k].first);
            }
            for (size_t k = 0; k < dict->size(); k++) {
                set_ref(refs + (dict->size() + k) * ref_size_, emit((*dict)[k].second));
            }
        } else {
            out_.push_back(0x00);               // null
        }
        return me;
    }

    void set_ref(size_t at, uint64_t ref)
    {
        for (size_t i = 0; i < ref_size_; i++) {
            out_[at + i] = static_cast<uint8_t>(ref >> (8 * (ref_size_ - 1 - i)));
        }
    }

    std::vector<uint8_t> out_;
    std::vector<uint64_t> offsets_;
    uint64_t total_ = 0;
    size_t ref_size_ = 1;
};

}  // namespace

std::optional<Plist> plist_read(std::span<const uint8_t> bytes)
{
    return Reader(bytes).run();
}

std::vector<uint8_t> plist_write(const Plist &value)
{
    return Writer().run(value);
}

}  // namespace c5::pc
