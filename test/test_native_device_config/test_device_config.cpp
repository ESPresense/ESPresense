// Device config store (DeviceConfigStore.h), its JSON parse (DeviceConfigJson.h) and the IRK
// table (IrkTable.h): the retained configs every node gets on each reconnect.
#include <unity.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "../../main/DeviceConfigJson.h"
#include "../../main/DeviceConfigStore.h"
#include "../../main/IrkTable.h"
#include "../../main/defaults.h"

// Counts heap allocations, to prove the paths that run on every reconnect don't allocate.
// Every allocation in the process (operator new included) goes through this malloc.
extern "C" void* __libc_malloc(size_t);
static size_t allocations = 0;
extern "C" void* malloc(size_t n) noexcept {
    ++allocations;
    return __libc_malloc(n);
}

namespace {

using Put = DeviceConfigStore::Put;
using Fields = DeviceConfigStore::Fields;

struct Config {
    std::string id, alias, name;
    rssi1m_t calRssi = NO_RSSI;
    bool allowConnect = false;
};

const char* const NODE = "iBeacon:e5ca1ade-f007-ba11-0000-000000000000-";

std::string nodeId(int major, int minor) { return NODE + std::to_string(major) + "-" + std::to_string(minor); }

void test_add_then_find_round_trips_every_field(void) {
    uint8_t buf[512];
    DeviceConfigStore s(buf, sizeof(buf));
    TEST_ASSERT_TRUE(Put::Added == s.put({"tile:c19526aa1209", "keys:front", "Front Keys", -58, true}));
    Config c;
    TEST_ASSERT_TRUE(s.find("tile:c19526aa1209", c));
    TEST_ASSERT_EQUAL_STRING("tile:c19526aa1209", c.id.c_str());
    TEST_ASSERT_EQUAL_STRING("keys:front", c.alias.c_str());
    TEST_ASSERT_EQUAL_STRING("Front Keys", c.name.c_str());
    TEST_ASSERT_EQUAL_INT(-58, c.calRssi);
    TEST_ASSERT_TRUE(c.allowConnect);
    TEST_ASSERT_EQUAL_UINT(1, s.count());
    TEST_ASSERT_FALSE(s.find("tile:c19526aa120", c));  // a prefix of a stored id isn't a match
    TEST_ASSERT_FALSE(s.find("tile:c19526aa12090", c));
}

void test_no_rssi_and_extremes_round_trip(void) {
    uint8_t buf[256];
    DeviceConfigStore s(buf, sizeof(buf));
    s.put({"a", "", "", NO_RSSI, false});
    s.put({"b", "", "", INT16_MAX, false});
    s.put({"c", "", "", -1, false});
    Config c;
    TEST_ASSERT_TRUE(s.find("a", c));
    TEST_ASSERT_EQUAL_INT(NO_RSSI, c.calRssi);
    TEST_ASSERT_TRUE(c.alias.empty() && c.name.empty() && !c.allowConnect);
    TEST_ASSERT_TRUE(s.find("b", c));
    TEST_ASSERT_EQUAL_INT(INT16_MAX, c.calRssi);
    TEST_ASSERT_TRUE(s.find("c", c));
    TEST_ASSERT_EQUAL_INT(-1, c.calRssi);
}

// Each node's own beacon id is 45 bytes of shared prefix; it's stored as one byte.
void test_common_prefixes_are_not_stored(void) {
    uint8_t buf[512];
    DeviceConfigStore s(buf, sizeof(buf));
    auto id = nodeId(116, 19380);
    s.put({id, "node:laundry", "Laundry", NO_RSSI, false});
    TEST_ASSERT_EQUAL_UINT(DeviceConfigStore::kHeader + std::strlen("116-19380") + std::strlen("laundry") + std::strlen("Laundry"), s.used());
    Config c;
    TEST_ASSERT_TRUE(s.find(id, c));
    TEST_ASSERT_EQUAL_STRING(id.c_str(), c.id.c_str());
    TEST_ASSERT_EQUAL_STRING("node:laundry", c.alias.c_str());
    // Shorter prefixes, and an id that is only a prefix.
    s.put({"iBeacon:426c7565-4368-6172-6d42-6561636f6e73-3838-4949", "", "Pantry", NO_RSSI, false});
    s.put({"irk:", "", "", NO_RSSI, false});
    TEST_ASSERT_TRUE(s.find("iBeacon:426c7565-4368-6172-6d42-6561636f6e73-3838-4949", c));
    TEST_ASSERT_EQUAL_STRING("Pantry", c.name.c_str());
    TEST_ASSERT_TRUE(s.find("irk:", c));
    TEST_ASSERT_EQUAL_STRING("irk:", c.id.c_str());
    TEST_ASSERT_FALSE(s.find("irk", c));
}

void test_unchanged_replay_writes_and_allocates_nothing(void) {
    uint8_t buf[512];
    DeviceConfigStore s(buf, sizeof(buf));
    auto id = nodeId(84, 22196);
    s.put({id, "node:5456b4", "5456b4", NO_RSSI, false});
    s.put({"irk:70f7ce8e814b3e629b25a94dbf6152ee", "phone:test", "Test Phone", -60, false});
    uint8_t before[sizeof(buf)];
    std::memcpy(before, buf, sizeof(buf));
    size_t const used = s.used();

    size_t const a = allocations;
    TEST_ASSERT_TRUE(Put::Unchanged == s.put({id, "node:5456b4", "5456b4", NO_RSSI, false}));
    char taken[DeviceConfigStore::kMaxField + 1];
    TEST_ASSERT_TRUE(Put::Unchanged == s.put({"irk:70f7ce8e814b3e629b25a94dbf6152ee", "phone:test", "Test Phone", -60, false}, taken));
    TEST_ASSERT_EQUAL_STRING("", taken);
    TEST_ASSERT_EQUAL_UINT(a, allocations);
    TEST_ASSERT_EQUAL_UINT(used, s.used());
    TEST_ASSERT_EQUAL_MEMORY(before, buf, sizeof(buf));
}

void test_replace_keeps_position_whatever_the_new_size(void) {
    uint8_t buf[512];
    DeviceConfigStore s(buf, sizeof(buf));
    s.put({"a", "alias:a", "A", NO_RSSI, false});
    s.put({"b", "alias:b", "B", NO_RSSI, false});
    s.put({"c", "alias:c", "C", NO_RSSI, false});
    size_t const a = allocations;
    TEST_ASSERT_TRUE(Put::Replaced == s.put({"b", "alias:b", "B", -70, false}));  // same size
    TEST_ASSERT_TRUE(Put::Replaced == s.put({"b", "alias:bigger", "Bigger name", -70, true}));
    TEST_ASSERT_EQUAL_UINT(a, allocations);
    Config c;
    TEST_ASSERT_TRUE(s.at(1, c));
    TEST_ASSERT_EQUAL_STRING("b", c.id.c_str());
    TEST_ASSERT_EQUAL_STRING("alias:bigger", c.alias.c_str());
    TEST_ASSERT_EQUAL_STRING("Bigger name", c.name.c_str());
    TEST_ASSERT_TRUE(c.allowConnect);
    TEST_ASSERT_TRUE(Put::Replaced == s.put({"b", "", "", NO_RSSI, false}));  // smaller
    TEST_ASSERT_TRUE(s.at(2, c));
    TEST_ASSERT_EQUAL_STRING("c", c.id.c_str());
    TEST_ASSERT_EQUAL_STRING("alias:c", c.alias.c_str());
    TEST_ASSERT_FALSE(s.at(3, c));
    TEST_ASSERT_EQUAL_UINT(3, s.count());
}

void test_delete(void) {
    uint8_t buf[512];
    DeviceConfigStore s(buf, sizeof(buf));
    s.put({"a", "", "A", NO_RSSI, false});
    s.put({"b", "", "B", NO_RSSI, false});
    s.put({"c", "", "C", NO_RSSI, false});
    TEST_ASSERT_TRUE(s.erase("b"));
    TEST_ASSERT_FALSE(s.erase("b"));
    TEST_ASSERT_FALSE(s.erase("missing"));
    Config c;
    TEST_ASSERT_FALSE(s.find("b", c));
    TEST_ASSERT_TRUE(s.find("c", c));
    TEST_ASSERT_EQUAL_STRING("C", c.name.c_str());
    TEST_ASSERT_EQUAL_UINT(2, s.count());
    TEST_ASSERT_TRUE(s.erase("a"));
    TEST_ASSERT_TRUE(s.erase("c"));
    TEST_ASSERT_EQUAL_UINT(0, s.used());
    TEST_ASSERT_FALSE(s.at(0, c));
}

void test_full_refuses_without_changing_anything(void) {
    uint8_t buf[64];
    DeviceConfigStore s(buf, sizeof(buf));
    // 7 + 10 + 0 + 10 = 27 bytes each: two fit in 64, a third doesn't.
    TEST_ASSERT_TRUE(Put::Added == s.put({"0123456789", "", "0123456789", NO_RSSI, false}));
    TEST_ASSERT_TRUE(Put::Added == s.put({"abcdefghij", "", "0123456789", NO_RSSI, false}));
    uint8_t before[sizeof(buf)];
    std::memcpy(before, buf, sizeof(buf));
    TEST_ASSERT_TRUE(Put::Full == s.put({"ABCDEFGHIJ", "", "0123456789", NO_RSSI, false}));
    // Growing an existing one past the end is refused too, and it keeps its old value.
    TEST_ASSERT_TRUE(Put::Full == s.put({"abcdefghij", "", "0123456789-and-much-longer", NO_RSSI, false}));
    TEST_ASSERT_EQUAL_MEMORY(before, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_UINT(2, s.count());
    Config c;
    TEST_ASSERT_TRUE(s.find("abcdefghij", c));
    TEST_ASSERT_EQUAL_STRING("0123456789", c.name.c_str());
    // Room again after a delete.
    TEST_ASSERT_TRUE(s.erase("0123456789"));
    TEST_ASSERT_TRUE(Put::Added == s.put({"ABCDEFGHIJ", "", "0123456789", NO_RSSI, false}));
}

void test_too_long_and_empty_id_are_refused(void) {
    uint8_t buf[1024];
    DeviceConfigStore s(buf, sizeof(buf));
    std::string const max(DeviceConfigStore::kMaxField, 'x'), over(DeviceConfigStore::kMaxField + 1, 'x');
    TEST_ASSERT_TRUE(Put::Added == s.put({max, max, max, NO_RSSI, false}));
    TEST_ASSERT_TRUE(Put::TooLong == s.put({over, "", "", NO_RSSI, false}));
    TEST_ASSERT_TRUE(Put::TooLong == s.put({"id", over, "", NO_RSSI, false}));
    TEST_ASSERT_TRUE(Put::TooLong == s.put({"id", "", over, NO_RSSI, false}));
    TEST_ASSERT_TRUE(Put::TooLong == s.put({"", "", "", NO_RSSI, false}));
    TEST_ASSERT_EQUAL_UINT(1, s.count());
    Config c;
    TEST_ASSERT_TRUE(s.find(max, c));
    TEST_ASSERT_EQUAL_STRING(max.c_str(), c.alias.c_str());
}

void test_alias_lookup_and_take(void) {
    uint8_t buf[512];
    DeviceConfigStore s(buf, sizeof(buf));
    s.put({"irk:11111111111111111111111111111111", "phone:old", "Old", NO_RSSI, false});
    s.put({"tile:aaaaaaaaaaaa", "keys:front", "Keys", NO_RSSI, false});
    s.put({"name:no-alias", "", "", NO_RSSI, false});
    Config c;
    TEST_ASSERT_TRUE(s.findByAlias("keys:front", c));
    TEST_ASSERT_EQUAL_STRING("tile:aaaaaaaaaaaa", c.id.c_str());
    TEST_ASSERT_FALSE(s.findByAlias("", c));  // an empty alias matches nothing
    TEST_ASSERT_FALSE(s.findByAlias("keys", c));

    // The same phone under a new key: the old id with that alias goes in the same step.
    char taken[DeviceConfigStore::kMaxField + 1];
    TEST_ASSERT_TRUE(Put::Replaced == s.put({"irk:11111111111111111111111111111111", "phone:old", "Renamed", NO_RSSI, false}, taken));
    TEST_ASSERT_EQUAL_STRING("", taken);  // its own id isn't "another holder"
    TEST_ASSERT_TRUE(Put::Added == s.put({"irk:22222222222222222222222222222222", "phone:old", "New", NO_RSSI, false}, taken));
    TEST_ASSERT_EQUAL_STRING("irk:11111111111111111111111111111111", taken);
    TEST_ASSERT_FALSE(s.find("irk:11111111111111111111111111111111", c));
    TEST_ASSERT_TRUE(s.findByAlias("phone:old", c));
    TEST_ASSERT_EQUAL_STRING("irk:22222222222222222222222222222222", c.id.c_str());
    TEST_ASSERT_EQUAL_UINT(3, s.count());
    // An empty alias never takes anything.
    TEST_ASSERT_TRUE(Put::Added == s.put({"name:other", "", "", NO_RSSI, false}, taken));
    TEST_ASSERT_EQUAL_STRING("", taken);
}

// A takeover that doesn't fit changes nothing: the old holder stays stored and isn't reported
// for deletion from the broker.
void test_alias_takeover_that_does_not_fit_keeps_the_old_holder(void) {
    uint8_t buf[64];
    DeviceConfigStore s(buf, sizeof(buf));
    s.put({"a", "phone:x", "", NO_RSSI, false});                    // 7 + 1 + 7 = 15
    s.put({"filler", "", "0123456789012345678901234567890", NO_RSSI, false});  // 7 + 6 + 31 = 44
    uint8_t before[sizeof(buf)];
    std::memcpy(before, buf, sizeof(buf));
    char taken[DeviceConfigStore::kMaxField + 1];
    // 7 + 1 + 7 + 10 = 25: over 64 even with the holder's 15 freed (59 - 15 + 25 = 69).
    TEST_ASSERT_TRUE(Put::Full == s.put({"b", "phone:x", "0123456789", NO_RSSI, false}, taken));
    TEST_ASSERT_EQUAL_STRING("", taken);
    TEST_ASSERT_EQUAL_MEMORY(before, buf, sizeof(buf));
    Config c;
    TEST_ASSERT_TRUE(s.findByAlias("phone:x", c));
    TEST_ASSERT_EQUAL_STRING("a", c.id.c_str());
}

// ...and one that fits only once the old holder's bytes are counted as freed goes through.
void test_alias_takeover_counts_the_old_holders_bytes(void) {
    uint8_t buf[64];
    DeviceConfigStore s(buf, sizeof(buf));
    s.put({"a", "phone:x", "", NO_RSSI, false});                    // 15
    s.put({"filler", "", "0123456789012345678901234567890", NO_RSSI, false});  // 44, 59 used
    char taken[DeviceConfigStore::kMaxField + 1];
    // 7 + 1 + 7 + 5 = 20: 59 + 20 > 64, but 59 - 15 + 20 = 64 fits.
    TEST_ASSERT_TRUE(Put::Added == s.put({"b", "phone:x", "01234", NO_RSSI, false}, taken));
    TEST_ASSERT_EQUAL_STRING("a", taken);
    TEST_ASSERT_EQUAL_UINT(64, s.used());
    Config c;
    TEST_ASSERT_TRUE(s.findByAlias("phone:x", c));
    TEST_ASSERT_EQUAL_STRING("b", c.id.c_str());
}

// /json/configs reads a copy taken in one step, through a read-only view.
void test_snapshot_copy_reads_back_the_same_list(void) {
    uint8_t buf[256];
    DeviceConfigStore s(buf, sizeof(buf));
    s.put({"a", "alias:a", "A", -50, true});
    s.put({"b", "", "B", NO_RSSI, false});
    s.put({"c", "alias:c", "", -70, false});
    uint8_t copy[256];
    uint8_t tooSmall[8];
    TEST_ASSERT_EQUAL_UINT(0, s.copyTo(tooSmall, sizeof(tooSmall)));
    size_t const used = s.copyTo(copy, sizeof(copy));
    TEST_ASSERT_EQUAL_UINT(s.used(), used);
    s.erase("a");  // a later change to the store doesn't touch the copy
    DeviceConfigStore const view(copy, used, 3);
    Config c;
    const char* ids[] = {"a", "b", "c"};
    for (size_t i = 0; i < 3; i++) {
        TEST_ASSERT_TRUE(view.at(i, c));
        TEST_ASSERT_EQUAL_STRING(ids[i], c.id.c_str());
    }
    TEST_ASSERT_FALSE(view.at(3, c));
    TEST_ASSERT_TRUE(view.find("a", c));
    TEST_ASSERT_EQUAL_STRING("alias:a", c.alias.c_str());
    TEST_ASSERT_TRUE(c.allowConnect);
}

// A house like the HIL one: a beacon config per node, plus phones, watches, tiles and named
// devices. Every node holds all of them.
void test_a_fifty_config_house_fits_and_replays_free(void) {
    std::vector<std::string> ids, aliases, names;
    for (int i = 0; i < 32; i++) {
        ids.push_back(nodeId(20 + i * 7, 10000 + i * 1543));
        aliases.push_back("node:room_" + std::to_string(i));
        names.push_back("Room " + std::to_string(i));
    }
    for (int i = 0; i < 7; i++) {
        char hex[33];
        std::snprintf(hex, sizeof(hex), "%08x%08x%08x%08x", 0x70f7ce8eu + i, 0x814b3e62u, 0x9b25a94du, 0xbf6152eeu);
        ids.push_back(std::string("irk:") + hex);
        aliases.push_back("phone:person-" + std::to_string(i));
        names.push_back("Person " + std::to_string(i) + "'s iPhone 15 Pro");
    }
    for (int i = 0; i < 6; i++) {
        ids.push_back("tile:c19526aa12" + std::to_string(10 + i));
        aliases.push_back("keys:set-" + std::to_string(i));
        names.push_back("Key Set " + std::to_string(i));
    }
    for (int i = 0; i < 5; i++) {
        ids.push_back("name:device-" + std::to_string(i));
        aliases.push_back("");
        names.push_back("");
    }
    uint8_t buf[DEVICE_CONFIG_BYTES];
    DeviceConfigStore s(buf, sizeof(buf));
    for (size_t i = 0; i < ids.size(); i++) TEST_ASSERT_TRUE(Put::Added == s.put({ids[i], aliases[i], names[i], -60, false}));
    std::printf("%u configs: %u of %u bytes\n", (unsigned)s.count(), (unsigned)s.used(), (unsigned)s.capacity());
    TEST_ASSERT_EQUAL_UINT(50, s.count());

    size_t const a = allocations;
    for (int replay = 0; replay < 3; replay++)
        for (size_t i = 0; i < ids.size(); i++) TEST_ASSERT_TRUE(Put::Unchanged == s.put({ids[i], aliases[i], names[i], -60, false}));
    TEST_ASSERT_EQUAL_UINT(a, allocations);
}

// The shipped size holds 50 configs of 51 bytes (27% over the HIL house's 40.2 average), and
// refuses the 51st without disturbing the 50.
void test_shipped_size_holds_fifty_heavier_than_measured_configs(void) {
    uint8_t buf[DEVICE_CONFIG_BYTES];
    DeviceConfigStore s(buf, sizeof(buf));
    char id[32];
    std::string const name(24, 'n');
    for (int i = 0; i < 50; i++) {
        std::snprintf(id, sizeof(id), "md:%017d", i);  // 20 bytes, no stored prefix
        Fields const f{id, "", name, NO_RSSI, false};
        TEST_ASSERT_EQUAL_UINT(51, DeviceConfigStore::recordSize(f));
        TEST_ASSERT_TRUE(Put::Added == s.put(f));
    }
    std::snprintf(id, sizeof(id), "md:%017d", 50);
    TEST_ASSERT_TRUE(Put::Full == s.put({id, "", name, NO_RSSI, false}));
    TEST_ASSERT_EQUAL_UINT(50, s.count());
    Config c;
    TEST_ASSERT_TRUE(s.at(49, c));
    TEST_ASSERT_EQUAL_STRING("md:00000000000000049", c.id.c_str());
}

// The payload parse: the four keys read, the rest (x, y, z from the companion) ignored, and
// no heap.
void test_parse_reads_the_four_keys_without_allocating(void) {
    DeviceConfigDoc doc;
    Fields f;
    std::string const json = R"({"id":"tv:family","name":"Family TV","rssi@1m":-63,"x":2.7,"y":4.9,"z":1.5,"connect":true})";
    size_t const a = allocations;
    TEST_ASSERT_TRUE(parseDeviceConfig("md:012d:28", json, doc, f));
    TEST_ASSERT_EQUAL_UINT(a, allocations);
    TEST_ASSERT_TRUE(f.id == "md:012d:28");
    TEST_ASSERT_TRUE(f.alias == "tv:family");
    TEST_ASSERT_TRUE(f.name == "Family TV");
    TEST_ASSERT_EQUAL_INT(-63, f.calRssi);
    TEST_ASSERT_TRUE(f.allowConnect);
}

void test_parse_alias_equal_to_id_is_no_alias(void) {
    DeviceConfigDoc doc;
    Fields f;
    TEST_ASSERT_TRUE(parseDeviceConfig("name:quest-2", R"({"id":"name:quest-2","rssi@1m":-67})", doc, f));
    TEST_ASSERT_TRUE(f.alias.empty());
    TEST_ASSERT_TRUE(f.name.empty());
    TEST_ASSERT_EQUAL_INT(-67, f.calRssi);
    TEST_ASSERT_FALSE(f.allowConnect);
    TEST_ASSERT_TRUE(parseDeviceConfig("name:meta-quest-2", R"({"rssi@1m":-59})", doc, f));
    TEST_ASSERT_TRUE(f.alias.empty());
    // "connect" that isn't a bool is ignored, as before.
    TEST_ASSERT_TRUE(parseDeviceConfig("x", R"({"connect":"yes"})", doc, f));
    TEST_ASSERT_FALSE(f.allowConnect);
}

// An escaped NUL inside a string keeps the rest of the string.
void test_parse_keeps_strings_with_an_escaped_nul_whole(void) {
    DeviceConfigDoc doc;
    Fields f;
    TEST_ASSERT_TRUE(parseDeviceConfig("x", R"({"id":"phone:a\u0000tail","name":"A\u0000tail"})", doc, f));
    TEST_ASSERT_EQUAL_UINT(12, f.alias.size());
    TEST_ASSERT_EQUAL_UINT(6, f.name.size());
    TEST_ASSERT_TRUE(f.alias == std::string_view("phone:a\0tail", 12));
    uint8_t buf[128];
    DeviceConfigStore s(buf, sizeof(buf));
    s.put(f);
    Config c;
    TEST_ASSERT_TRUE(s.find("x", c));
    TEST_ASSERT_EQUAL_UINT(12, c.alias.size());
    TEST_ASSERT_EQUAL_UINT(6, c.name.size());
}

void test_parse_malformed_reads_as_far_as_it_goes(void) {
    DeviceConfigDoc doc;
    Fields f;
    TEST_ASSERT_TRUE(parseDeviceConfig("x", "not json", doc, f));
    TEST_ASSERT_TRUE(f.id == "x" && f.alias.empty() && f.name.empty() && f.calRssi == NO_RSSI);
}

void test_parse_longest_fields_fit_and_longer_are_refused(void) {
    DeviceConfigDoc doc;
    Fields f;
    std::string const max(DeviceConfigStore::kMaxField, 'a');
    std::string json = R"({"id":")" + max + R"(","name":")" + max + R"(","rssi@1m":-60,"connect":false,"x":1.5,"note":")" + std::string(500, 'n') + R"("})";
    TEST_ASSERT_TRUE(parseDeviceConfig("id", json, doc, f));
    TEST_ASSERT_EQUAL_UINT(DeviceConfigStore::kMaxField, f.alias.size());
    TEST_ASSERT_EQUAL_UINT(DeviceConfigStore::kMaxField, f.name.size());
    TEST_ASSERT_TRUE(DeviceConfigStore::fits(f));
    // A name far past the limit runs the document out of room: refused, not truncated.
    json = R"({"id":"a","name":")" + std::string(400, 'n') + R"("})";
    TEST_ASSERT_FALSE(parseDeviceConfig("id", json, doc, f));
}

void test_irk_table_adds_once_and_stops_when_full(void) {
    IrkTable<3> t;
    uint8_t k[4][16];
    for (int i = 0; i < 4; i++) std::memset(k[i], 0x10 + i, 16);
    TEST_ASSERT_TRUE(IrkTable<3>::Add::Added == t.add(k[0]));
    TEST_ASSERT_TRUE(IrkTable<3>::Add::Present == t.add(k[0]));  // re-adding a deleted config's key
    TEST_ASSERT_TRUE(IrkTable<3>::Add::Added == t.add(k[1]));
    TEST_ASSERT_TRUE(IrkTable<3>::Add::Added == t.add(k[2]));
    TEST_ASSERT_TRUE(IrkTable<3>::Add::Full == t.add(k[3]));
    TEST_ASSERT_TRUE(IrkTable<3>::Add::Present == t.add(k[1]));
    TEST_ASSERT_EQUAL_UINT(3, t.size());

    // The resolve loop in BleFingerprint::fingerprintAddress, unchanged.
    const auto& knownIrks = t;
    auto it = std::find_if(knownIrks.begin(), knownIrks.end(), [&](uint8_t* irk) { return irk[0] == 0x12; });
    TEST_ASSERT_TRUE(it != knownIrks.end());
    TEST_ASSERT_EQUAL_MEMORY(k[2], *it, 16);
    it = std::find_if(knownIrks.begin(), knownIrks.end(), [&](uint8_t* irk) { return irk[0] == 0x13; });
    TEST_ASSERT_TRUE(it == knownIrks.end());
    size_t n = 0;
    for (uint8_t* key : t) n += key != nullptr;
    TEST_ASSERT_EQUAL_UINT(3, n);
}


// A config stored while the fingerprints couldn't be updated (low memory) is marked pending, so
// its next replay asks for the update again instead of reading as unchanged.
void test_pending_mark_survives_until_cleared_or_replaced(void) {
    uint8_t buf[256];
    DeviceConfigStore s(buf, sizeof(buf));
    s.put({"irk:aa", "phone:a", "A", -60, true});
    TEST_ASSERT_TRUE(s.setPending("irk:aa", true));
    TEST_ASSERT_FALSE(s.setPending("missing", true));
    TEST_ASSERT_TRUE(Put::Pending == s.put({"irk:aa", "phone:a", "A", -60, true}));
    TEST_ASSERT_TRUE(Put::Pending == s.put({"irk:aa", "phone:a", "A", -60, true}));
    Config c;
    TEST_ASSERT_TRUE(s.find("irk:aa", c));
    TEST_ASSERT_TRUE(c.allowConnect);  // the mark isn't read back as connect
    s.setPending("irk:aa", false);
    TEST_ASSERT_TRUE(Put::Unchanged == s.put({"irk:aa", "phone:a", "A", -60, true}));
    s.setPending("irk:aa", true);
    TEST_ASSERT_TRUE(Put::Replaced == s.put({"irk:aa", "phone:a", "A", -61, true}));
    TEST_ASSERT_TRUE(Put::Unchanged == s.put({"irk:aa", "phone:a", "A", -61, true}));
}

// fingerprintAddress calls end() twice: find_if(begin(), end()) then != end(). A key added
// between the two must not turn a miss into a hit on a key that was never checked.
void test_irk_key_added_between_find_and_compare_is_not_a_match(void) {
    IrkTable<4> t;
    uint8_t k[2][16];
    std::memset(k[0], 0xAA, 16);
    std::memset(k[1], 0xBB, 16);
    t.add(k[0]);
    const auto& knownIrks = t;
    auto it = std::find_if(knownIrks.begin(), knownIrks.end(), [](uint8_t*) { return false; });
    t.add(k[1]);  // the MQTT task, mid-lookup
    TEST_ASSERT_TRUE(it == knownIrks.end());
    TEST_ASSERT_FALSE(it != knownIrks.end());
    TEST_ASSERT_TRUE(knownIrks.begin() != knownIrks.end());
    IrkTable<4> empty;
    TEST_ASSERT_TRUE(empty.begin() == empty.end());
}

}  // namespace

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_add_then_find_round_trips_every_field);
    RUN_TEST(test_no_rssi_and_extremes_round_trip);
    RUN_TEST(test_common_prefixes_are_not_stored);
    RUN_TEST(test_unchanged_replay_writes_and_allocates_nothing);
    RUN_TEST(test_replace_keeps_position_whatever_the_new_size);
    RUN_TEST(test_delete);
    RUN_TEST(test_full_refuses_without_changing_anything);
    RUN_TEST(test_too_long_and_empty_id_are_refused);
    RUN_TEST(test_alias_lookup_and_take);
    RUN_TEST(test_alias_takeover_that_does_not_fit_keeps_the_old_holder);
    RUN_TEST(test_alias_takeover_counts_the_old_holders_bytes);
    RUN_TEST(test_snapshot_copy_reads_back_the_same_list);
    RUN_TEST(test_a_fifty_config_house_fits_and_replays_free);
    RUN_TEST(test_shipped_size_holds_fifty_heavier_than_measured_configs);
    RUN_TEST(test_parse_reads_the_four_keys_without_allocating);
    RUN_TEST(test_parse_alias_equal_to_id_is_no_alias);
    RUN_TEST(test_parse_keeps_strings_with_an_escaped_nul_whole);
    RUN_TEST(test_parse_malformed_reads_as_far_as_it_goes);
    RUN_TEST(test_parse_longest_fields_fit_and_longer_are_refused);
    RUN_TEST(test_irk_table_adds_once_and_stops_when_full);
    RUN_TEST(test_pending_mark_survives_until_cleared_or_replaced);
    RUN_TEST(test_irk_key_added_between_find_and_compare_is_not_a_match);
    return UNITY_END();
}
