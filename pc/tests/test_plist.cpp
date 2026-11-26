// Binary plist: read a file written by Python's plistlib, and read back what we write.
#include <cstring>
#include <fstream>
#include <iterator>
#include <vector>

#include "check.h"
#include "plist.hpp"

using namespace c5::pc;

namespace {

// plistlib.dumps({'SenderComputerName': 'Marcus iPhone 16', 'Name': 'Grüße',
//   'FileSize': 6144380, 'Big': 2**40, 'Yes': True, 'No': False, 'Icon': bytes(range(20)),
//   'Files': [{'FileName': 'Ä.txt', 'FileIsDirectory': False}], 'Long': 'x' * 20},
//   fmt=plistlib.FMT_BINARY)
const uint8_t kPython[] = {
    0x62, 0x70, 0x6c, 0x69, 0x73, 0x74, 0x30, 0x30, 0xd9, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06,
    0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x12, 0x13, 0x14, 0x10, 0x15, 0x16, 0x53, 0x42, 0x69,
    0x67, 0x58, 0x46, 0x69, 0x6c, 0x65, 0x53, 0x69, 0x7a, 0x65, 0x55, 0x46, 0x69, 0x6c, 0x65,
    0x73, 0x54, 0x49, 0x63, 0x6f, 0x6e, 0x54, 0x4c, 0x6f, 0x6e, 0x67, 0x54, 0x4e, 0x61, 0x6d,
    0x65, 0x52, 0x4e, 0x6f, 0x5f, 0x10, 0x12, 0x53, 0x65, 0x6e, 0x64, 0x65, 0x72, 0x43, 0x6f,
    0x6d, 0x70, 0x75, 0x74, 0x65, 0x72, 0x4e, 0x61, 0x6d, 0x65, 0x53, 0x59, 0x65, 0x73, 0x13,
    0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x12, 0x00, 0x5d, 0xc1, 0x7c, 0xa1, 0x0d,
    0xd2, 0x0e, 0x0f, 0x10, 0x11, 0x5f, 0x10, 0x0f, 0x46, 0x69, 0x6c, 0x65, 0x49, 0x73, 0x44,
    0x69, 0x72, 0x65, 0x63, 0x74, 0x6f, 0x72, 0x79, 0x58, 0x46, 0x69, 0x6c, 0x65, 0x4e, 0x61,
    0x6d, 0x65, 0x08, 0x65, 0x00, 0xc4, 0x00, 0x2e, 0x00, 0x74, 0x00, 0x78, 0x00, 0x74, 0x4f,
    0x10, 0x14, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c,
    0x0d, 0x0e, 0x0f, 0x10, 0x11, 0x12, 0x13, 0x5f, 0x10, 0x14, 0x78, 0x78, 0x78, 0x78, 0x78,
    0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78, 0x78,
    0x65, 0x00, 0x47, 0x00, 0x72, 0x00, 0xfc, 0x00, 0xdf, 0x00, 0x65, 0x5f, 0x10, 0x10, 0x4d,
    0x61, 0x72, 0x63, 0x75, 0x73, 0x20, 0x69, 0x50, 0x68, 0x6f, 0x6e, 0x65, 0x20, 0x31, 0x36,
    0x09, 0x08, 0x1b, 0x1f, 0x28, 0x2e, 0x33, 0x38, 0x3d, 0x40, 0x55, 0x59, 0x62, 0x67, 0x69,
    0x6e, 0x80, 0x89, 0x8a, 0x95, 0xac, 0xc3, 0xce, 0xe1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xe2,
};

bool str_is(const Plist *p, const char *s)
{
    return p && p->str() && *p->str() == s;
}

void test_read_python()
{
    const auto p = plist_read(kPython);
    CHECK(p.has_value());
    if (!p) {
        return;
    }
    CHECK(str_is(p->get("SenderComputerName"), "Marcus iPhone 16"));
    CHECK(str_is(p->get("Name"), "Gr\xc3\xbc\xc3\x9f" "e"));          // UTF-16 in the file
    CHECK(str_is(p->get("Long"), "xxxxxxxxxxxxxxxxxxxx"));             // length after 0xF
    CHECK_EQ(p->get("FileSize")->integer().value_or(0), 6144380);
    CHECK(p->get("Big")->integer().value_or(0) == (int64_t{1} << 40));
    CHECK(p->get("Yes")->boolean().value_or(false));
    CHECK(!p->get("No")->boolean().value_or(true));
    const PlistData *icon = p->get("Icon")->data();
    CHECK(icon && icon->size() == 20 && (*icon)[19] == 19);
    const PlistArray *files = p->get("Files")->array();
    CHECK(files && files->size() == 1);
    if (files && !files->empty()) {
        CHECK(str_is((*files)[0].get("FileName"), "\xc3\x84.txt"));
        CHECK(!(*files)[0].get("FileIsDirectory")->boolean().value_or(true));
    }
    CHECK(p->get("Missing") == nullptr);
}

void test_round_trip()
{
    PlistArray many;
    for (int i = 0; i < 300; i++) {                     // more than 255 objects: 2-byte refs
        many.push_back(Plist(int64_t{i * 1000}));
    }
    const Plist in(PlistDict{
        {"ReceiverComputerName", "Büro-PC"},
        {"ReceiverModelName", "C5"},
        {"Caps", PlistData{'{', '}'}},
        {"Flag", true},
        {"Neg", int64_t{-5}},
        {"Many", std::move(many)},
    });
    const auto bytes = plist_write(in);
    const auto out = plist_read(bytes);
    CHECK(out.has_value());
    if (!out) {
        return;
    }
    CHECK(str_is(out->get("ReceiverComputerName"), "B\xc3\xbcro-PC"));
    CHECK(str_is(out->get("ReceiverModelName"), "C5"));
    CHECK(out->get("Caps")->data()->size() == 2);
    CHECK(out->get("Flag")->boolean().value_or(false));
    CHECK_EQ(out->get("Neg")->integer().value_or(0), -5);
    const PlistArray *m = out->get("Many")->array();
    CHECK(m && m->size() == 300 && (*m)[299].integer().value_or(0) == 299000);
}

// A real /Ask body from an iPhone (iOS 26), recorded by the receiver. The preview image,
// SenderRecordData, SenderIdentityAuthTag, SenderID and the device name were overwritten
// in place with zeros or a placeholder of the same length.
void test_real_ask(const char *path)
{
    std::ifstream f(path, std::ios::binary);
    CHECK(f.good());
    const std::vector<uint8_t> body(std::istreambuf_iterator<char>(f), {});
    const auto p = plist_read(body);
    CHECK(p.has_value());
    if (!p) {
        return;
    }
    CHECK(str_is(p->get("SenderComputerName"), "Sample iPhone 16"));
    CHECK(str_is(p->get("SenderModelName"), "iPhone"));
    CHECK(str_is(p->get("BundleID"), "com.apple.mobileslideshow"));
    CHECK(p->get("FileIcon")->data()->size() == 42784);
    CHECK(p->get("SenderRecordData")->data()->size() == 3970);
    CHECK(str_is(p->get("TransferID")->get("id"), "FBEB5C0E-A4CF-4FBD-9AC0-3975F74C1FC3"));
    const PlistArray *files = p->get("Files")->array();
    CHECK(files && files->size() == 1);
    if (files && !files->empty()) {
        const Plist &file = (*files)[0];
        CHECK(str_is(file.get("FileName"), "EB04B3BF-7B59-4D86-9A2A-D49EDB3D399C.MP4"));
        CHECK(str_is(file.get("FileType"), "public.mpeg-4"));
        CHECK_EQ(file.get("FileSize")->integer().value_or(0), 6144380);
        CHECK(!file.get("FileIsDirectory")->boolean().value_or(true));
    }
}

void test_malformed()
{
    CHECK(!plist_read({}).has_value());
    uint8_t cut[sizeof(kPython)];
    std::memcpy(cut, kPython, sizeof(cut));
    cut[sizeof(cut) - 1] = 0xff;                        // table offset beyond the end
    CHECK(!plist_read(cut).has_value());
    const uint8_t garbage[64] = {'b', 'p', 'l', 'i', 's', 't', '0', '0'};
    CHECK(!plist_read(garbage).has_value());
}

}  // namespace

int main(int argc, char **argv)
{
    test_read_python();
    test_round_trip();
    test_real_ask(argc > 1 ? argv[1] : "tests/data/ask-iphone.bin");
    test_malformed();
    return check_summary("plist");
}
