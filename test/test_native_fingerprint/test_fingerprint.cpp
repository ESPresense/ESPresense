// The BLE advert path: BleFingerprintCollection::Seen() through BleFingerprint::seen(), compiled
// from the real sources (test/run.sh copies them out of main/ so the stubs/ headers win).
//
// Every allocation in the process goes through the counting malloc below, so a test can assert
// that handling an advert for a known fingerprint allocates nothing at all, and that a new one
// allocates only its RSSI filter. The ids are checked against the formats main has always built.
#include <unity.h>

#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#define VAR_DECLS
#include "globals.h"

#include "Ble.h"
#include "BleFingerprint.h"
#include "BleFingerprintCollection.h"
#include "MiFloraHandler.h"
#include "NameModelHandler.h"
#include "defaults.h"
#include "string_utils.h"

// --- counting allocator ------------------------------------------------------------------------

extern "C" void *__libc_malloc(size_t);
extern "C" void *__libc_calloc(size_t, size_t);
extern "C" void *__libc_realloc(void *, size_t);
extern "C" void *__libc_memalign(size_t, size_t);
extern "C" void __libc_free(void *);

static long allocs = 0;
static bool counting = false;
// Failures are injected here, in the C allocator the firmware calls (tryNew and
// heap_caps_aligned_alloc), not by replacing operator new: on the target new(std::nothrow)
// aborts instead of returning null, so a test that faked it returning null would prove nothing.
static size_t failMallocSize = 0;           // a malloc of exactly this size returns nullptr
static size_t failAlignedAbove = SIZE_MAX;  // an aligned_alloc above this returns nullptr

extern "C" void *malloc(size_t n) noexcept {
    if (counting) allocs++;
    if (failMallocSize != 0 && n == failMallocSize) return nullptr;
    return __libc_malloc(n);
}
extern "C" void *calloc(size_t a, size_t b) noexcept {
    if (counting) allocs++;
    return __libc_calloc(a, b);
}
extern "C" void *realloc(void *p, size_t n) noexcept {
    if (counting) allocs++;
    return __libc_realloc(p, n);
}
extern "C" void *aligned_alloc(size_t a, size_t n) noexcept {
    if (counting) allocs++;
    if (n > failAlignedAbove) return nullptr;
    return __libc_memalign(a, n);
}
extern "C" void free(void *p) noexcept { __libc_free(p); }

template <typename F>
static long allocationsDuring(F fn) {
    allocs = 0;
    counting = true;
    fn();
    counting = false;
    return allocs;
}

// --- host stand-ins for what the fingerprint code links against ---------------------------------

static int64_t nowUs = 1000000;
int64_t esp_timer_get_time(void) { return nowUs; }
uint64_t getNowMs() { return nowUs / 1000; }
static void advanceMs(unsigned ms) { nowUs += (int64_t)ms * 1000; }
void esp_restart(void) { TEST_FAIL_MESSAGE("esp_restart() called"); }

// The log goes to a fixed buffer, so logging inside a measured window allocates nothing.
static char logBuf[16384];
static size_t logLen = 0;
static void clearLog() { logLen = 0, logBuf[0] = 0; }
static bool logHas(const char *s) { return strstr(logBuf, s) != nullptr; }
Logger &Logger::instance() {
    static Logger l;
    return l;
}
Logger &Log = Logger::instance();
void Logger::write(const uint8_t *data, size_t len) {
    if (len > sizeof(logBuf) - 1 - logLen) len = sizeof(logBuf) - 1 - logLen;
    memcpy(logBuf + logLen, data, len);
    logLen += len;
    logBuf[logLen] = 0;
}
void Logger::print(const char *s) { write((const uint8_t *)s, strlen(s)); }
void Logger::printf(const char *fmt, ...) {  /* Flawfinder: ignore */
    char buf[256];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, args);  /* Flawfinder: ignore */
    va_end(args);
    if (n > 0) write((const uint8_t *)buf, (size_t)n < sizeof(buf) ? n : sizeof(buf) - 1);
}

static long maxFingerprintsSetting = 64;
namespace Settings {
std::string string(const std::string &, const std::string &init, const char *) { return init; }
long integer(const std::string &name, long, long, long init, const char *) { return name == "max_fingerprints" ? maxFingerprintsSetting : init; }
float floating(const std::string &, long, long, float init, const char *) { return init; }
}  // namespace Settings
bool spurt(const std::string &, const std::string &) { return true; }
bool deleteConfig(const std::string &) { return true; }

namespace Ble {
bool Client::connect(const ble_addr_t &, int) { return false; }
void Client::disconnect() {}
}  // namespace Ble
namespace MiFloraHandler {
bool requestData(Ble::Client &, BleFingerprint *) { return false; }
}  // namespace MiFloraHandler
namespace NameModelHandler {
bool requestData(Ble::Client &, BleFingerprint *) { return false; }
}  // namespace NameModelHandler

// --- adverts ------------------------------------------------------------------------------------

struct Adv {
    uint8_t buf[31] = {};
    uint8_t len = 0;
    ble_gap_disc_desc desc = {};

    // A static random address (top bits 11), f1:ad:<n>, like the HIL flood's.
    explicit Adv(uint32_t n, uint8_t type = BLE_ADDR_RANDOM) {
        desc.addr.type = type;
        uint8_t mac[6] = {0xf1, 0xad, (uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n};
        for (int i = 0; i < 6; i++) desc.addr.val[5 - i] = mac[i];
        desc.rssi = -60;
    }
    Adv &field(uint8_t type, const uint8_t *d, size_t n) {
        TEST_ASSERT_TRUE_MESSAGE(len + 2 + n <= sizeof(buf), "advert over 31 bytes");
        buf[len++] = (uint8_t)(n + 1);
        buf[len++] = type;
        memcpy(buf + len, d, n);
        len += n;
        return *this;
    }
    Adv &field(uint8_t type, std::initializer_list<uint8_t> d) { return field(type, d.begin(), d.size()); }
    Adv &name(const char *s) { return field(BLE_HS_ADV_TYPE_COMP_NAME, (const uint8_t *)s, strlen(s)); }
    Adv &tx(int8_t p) { return field(BLE_HS_ADV_TYPE_TX_PWR_LVL, {(uint8_t)p}); }
    std::string mac() const {
        char m[13];
        snprintf(m, sizeof m, "%02x%02x%02x%02x%02x%02x", desc.addr.val[5], desc.addr.val[4], desc.addr.val[3], desc.addr.val[2], desc.addr.val[1], desc.addr.val[0]);
        return m;
    }
    void seen() {
        desc.data = buf;
        desc.length_data = len;
        Ble::Advert a(desc);
        BleFingerprintCollection::Seen(&a);
    }
};

static const uint8_t beaconUuid[16] = {0xf1, 0xad, 0x00, 0x00, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc, 0xde, 0xf0, 0x01, 0x23, 0x45, 0x67};
static const char *beaconUuidText = "f1ad0000-1234-5678-9abc-def001234567";

static Adv iBeacon(uint32_t n, uint16_t major, uint16_t minor, int8_t rssi1m = -59) {
    Adv a(n);
    uint8_t md[25] = {0x4c, 0x00, 0x02, 0x15};
    memcpy(md + 4, beaconUuid, 16);
    md[20] = major >> 8, md[21] = major & 0xff, md[22] = minor >> 8, md[23] = minor & 0xff, md[24] = (uint8_t)rssi1m;
    a.field(BLE_HS_ADV_TYPE_MFG_DATA, md, sizeof md);
    return a;
}

static Adv named(uint32_t n) {
    Adv a(n);
    char s[20];
    snprintf(s, sizeof s, "HIL-%s", a.mac().c_str());
    a.field(BLE_HS_ADV_TYPE_FLAGS, {0x06}).name(s);
    return a;
}

// --- helpers ------------------------------------------------------------------------------------

static BleFingerprint *find(const Adv &a) {
    size_t cursor = 0;
    BleFingerprint *hit = nullptr;
    while (auto lease = BleFingerprintCollection::AcquireNext(cursor, false)) {
        if (Ble::addrEq(lease.fingerprint->getAddress(), a.desc.addr)) hit = lease.fingerprint;
        BleFingerprintCollection::Release(lease);
    }
    return hit;
}

static std::string idOf(Adv a) {
    a.seen();
    auto *f = find(a);
    TEST_ASSERT_NOT_NULL_MESSAGE(f, "no fingerprint for the advert");
    return f->getId().c_str();
}

static uint32_t nextAddr = 0x100;
static long filterAllocs = 0;
static int deleted = 0, added = 0;
static char lastDeleted[FINGERPRINT_TEXT_SIZE + 1];

// The old prefixExists(), kept as the reference for the in-place one.
static bool prefixExistsReference(const std::string &prefixes, const std::string &s) {
    auto lower = [](std::string v) {
        for (auto &c : v) c = (char)std::tolower((unsigned char)c);
        return v;
    };
    const std::string sLower = lower(s);
    size_t start = 0;
    while (start <= prefixes.size()) {
        size_t space = prefixes.find(' ', start);
        std::string sub = prefixes.substr(start, space == std::string::npos ? std::string::npos : space - start);
        if (!sub.empty() && sLower.compare(0, sub.size(), lower(sub)) == 0) return true;
        if (space == std::string::npos) break;
        start = space + 1;
    }
    return false;
}

// --- tests --------------------------------------------------------------------------------------

// main() asked for 64 with the allocator refusing that much, so the slab halved to 32.
static void slab_halves_when_max_fingerprints_does_not_fit(void) {
    TEST_ASSERT_EQUAL(32, BleFingerprintCollection::maxFingerprints);
    for (uint32_t i = 0; i < 40; i++) named(0x9000 + i).seen();
    TEST_ASSERT_EQUAL(32, BleFingerprintCollection::Size(false));
}

static void ids_match_the_formats_main_builds(void) {
    {
        Adv a(nextAddr++, BLE_ADDR_PUBLIC);
        TEST_ASSERT_EQUAL_STRING(a.mac().c_str(), idOf(a).c_str());
    }
    {
        Adv a = named(nextAddr++);
        TEST_ASSERT_EQUAL_STRING(("name:hil-" + a.mac()).c_str(), idOf(a).c_str());
        TEST_ASSERT_EQUAL_STRING(("HIL-" + a.mac()).c_str(), find(a)->getName().c_str());
    }
    {
        Adv a(nextAddr++);
        a.name("  Kitchen  Plug__2 (Ünï) ");
        TEST_ASSERT_EQUAL_STRING("name:kitchen-plug__2-n", idOf(a).c_str());
    }
    TEST_ASSERT_EQUAL_STRING((std::string("iBeacon:") + beaconUuidText + "-1-65535").c_str(), idOf(iBeacon(nextAddr++, 1, 65535)).c_str());
    {
        Adv a(nextAddr++);
        uint8_t md[26] = {0xac, 0xbe, 0xbe, 0xac};
        memcpy(md + 4, beaconUuid, 16);
        md[20] = 0x01, md[21] = 0x02, md[22] = 0x00, md[23] = 0x07, md[24] = 0xc5;
        a.field(BLE_HS_ADV_TYPE_MFG_DATA, md, sizeof md);
        TEST_ASSERT_EQUAL_STRING((std::string("altBeacon:") + beaconUuidText + "-258-7").c_str(), idOf(a).c_str());
    }
    {
        Adv a(nextAddr++);
        a.field(BLE_HS_ADV_TYPE_MFG_DATA, {0x4c, 0x00, 0x10, 0x05, 0x01, 0x18, 0x44, 0x00, 0x00}).tx(12);
        TEST_ASSERT_EQUAL_STRING("apple:1005:9-12", idOf(a).c_str());
    }
    {
        Adv a(nextAddr++);
        uint8_t md[29] = {0x4c, 0x00, 0x12, 0x19};
        a.field(BLE_HS_ADV_TYPE_MFG_DATA, md, sizeof md);
        TEST_ASSERT_EQUAL_STRING("apple:findmy", idOf(a).c_str());
    }
    {
        Adv a(nextAddr++);
        uint8_t md[29] = {0x06, 0x00, 0x01, 0x09, 0x20, 0x02};
        a.field(BLE_HS_ADV_TYPE_MFG_DATA, md, sizeof md);
        TEST_ASSERT_EQUAL_STRING("msft:cdp:0902", idOf(a).c_str());
    }
    {
        Adv a(nextAddr++);
        a.field(BLE_HS_ADV_TYPE_MFG_DATA, {0x59, 0x00, 0x01, 0x02, 0x03, 0x04}).tx(-4);
        TEST_ASSERT_EQUAL_STRING("md:0059:64", idOf(a).c_str());
    }
    {
        Adv a(nextAddr++);
        a.field(BLE_HS_ADV_TYPE_MFG_DATA, {0xa7, 0x05, 0x01});
        TEST_ASSERT_EQUAL_STRING(("sonos:" + a.mac()).c_str(), idOf(a).c_str());
    }
    {
        Adv a(nextAddr++);
        a.field(BLE_HS_ADV_TYPE_COMP_UUIDS16, {0xed, 0xfe});
        TEST_ASSERT_EQUAL_STRING(("tile:" + a.mac()).c_str(), idOf(a).c_str());
    }
    {
        Adv a(nextAddr++);
        a.field(BLE_HS_ADV_TYPE_COMP_UUIDS16, {0x0f, 0x18, 0x0a, 0x18}).tx(-8);
        TEST_ASSERT_EQUAL_STRING("ad:0x180f0x180a8", idOf(a).c_str());
    }
    {
        Adv a(nextAddr++);
        a.field(BLE_HS_ADV_TYPE_SVC_DATA_UUID16, {0x34, 0x12, 0xaa, 0xbb}).field(BLE_HS_ADV_TYPE_SVC_DATA_UUID16, {0x78, 0x56});
        TEST_ASSERT_EQUAL_STRING("sd:0x12340x5678", idOf(a).c_str());
    }
    {
        Adv a(nextAddr++);
        uint8_t sd[2 + 20] = {0x6f, 0xfd};
        a.field(BLE_HS_ADV_TYPE_SVC_DATA_UUID16, sd, sizeof sd);
        TEST_ASSERT_EQUAL_STRING("exp:20", idOf(a).c_str());
    }
    {
        Adv a(nextAddr++);
        uint8_t sd[2 + 13] = {0x5a, 0xfd};
        a.field(BLE_HS_ADV_TYPE_SVC_DATA_UUID16, sd, sizeof sd);
        TEST_ASSERT_EQUAL_STRING("smarttag:13", idOf(a).c_str());
    }
    {
        // Eddystone UID; byte 6 appears twice in the id, as it always has.
        Adv a(nextAddr++);
        uint8_t sd[2 + 18] = {0xaa, 0xfe, 0x00, 0xee, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25};
        a.field(BLE_HS_ADV_TYPE_SVC_DATA_UUID16, sd, sizeof sd);
        TEST_ASSERT_EQUAL_STRING("eddy:1011121314141516171819-202122232425", idOf(a).c_str());
    }
    {
        Adv a(nextAddr++);
        uint8_t sd[2 + 13] = {0x1a, 0x18, 0, 0, 0, 0, 0, 0, 0x00, 0xd2, 50, 80, 0x0b, 0xb8, 1};
        a.field(BLE_HS_ADV_TYPE_SVC_DATA_UUID16, sd, sizeof sd);
        TEST_ASSERT_EQUAL_STRING(("miTherm:" + a.mac()).c_str(), idOf(a).c_str());
    }
    {
        Adv a(nextAddr++);
        BleFingerprintCollection::knownMacs = a.mac();
        TEST_ASSERT_EQUAL_STRING(("known:" + a.mac()).c_str(), idOf(a).c_str());
        BleFingerprintCollection::knownMacs = "";
    }
}

// Fourteen 16-bit service UUIDs fill a 31-byte advert and make the longest id there is.
static void longest_advert_id_fits_uncut(void) {
    Adv a(nextAddr++);
    uint8_t uuids[28];
    std::string expect = "ad:";
    for (int i = 0; i < 14; i++) {
        uint16_t u = 0x2a00 + i;
        uuids[2 * i] = u & 0xff, uuids[2 * i + 1] = u >> 8;
        char s[8];
        snprintf(s, sizeof s, "0x%04x", u);
        expect += s;
    }
    a.field(BLE_HS_ADV_TYPE_COMP_UUIDS16, uuids, sizeof uuids);
    TEST_ASSERT_EQUAL(FINGERPRINT_ID_MAX, expect.size());
    TEST_ASSERT_EQUAL_STRING(expect.c_str(), idOf(a).c_str());
}

// The acceptance test: once a fingerprint exists, its adverts allocate nothing, including the
// GUI-style onAdd/onSeen callbacks. Run past the filter's 10 s rate check so its one resize
// (the filter is PR #2 territory, see the PR) has happened before counting starts.
static void known_fingerprint_advert_allocates_nothing(void) {
    std::vector<Adv> adverts;
    adverts.push_back(named(nextAddr++));
    adverts.push_back(iBeacon(nextAddr++, 7, 8));
    {
        Adv a(nextAddr++);
        a.field(BLE_HS_ADV_TYPE_MFG_DATA, {0x4c, 0x00, 0x10, 0x05, 0x01, 0x18, 0x44, 0x00, 0x00}).tx(12);
        adverts.push_back(a);
    }
    {
        Adv a(nextAddr++);
        uint8_t uuids[26];
        for (int i = 0; i < 13; i++) uuids[2 * i] = (uint8_t)i, uuids[2 * i + 1] = 0x2b;
        a.field(BLE_HS_ADV_TYPE_COMP_UUIDS16, uuids, sizeof uuids).tx(-4);
        adverts.push_back(a);
    }
    {
        Adv a(nextAddr++);
        uint8_t sd[2 + 18] = {0xaa, 0xfe, 0x00, 0xee, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25};
        a.field(BLE_HS_ADV_TYPE_SVC_DATA_UUID16, sd, sizeof sd);
        adverts.push_back(a);
    }
    {
        Adv a(nextAddr++);
        a.field(BLE_HS_ADV_TYPE_SVC_DATA_UUID16, {0x34, 0x12, 0xaa, 0xbb}).name("Thermo Sensor 42");
        adverts.push_back(a);
    }
    {
        Adv a(nextAddr++);
        a.field(BLE_HS_ADV_TYPE_MFG_DATA, {0x59, 0x00, 0x01, 0x02, 0x03, 0x04}).field(BLE_HS_ADV_TYPE_COMP_UUIDS16, {0xed, 0xfe});
        adverts.push_back(a);
    }

    for (int round = 0; round < 250; round++) {  // 25 s at 10 adverts a second each
        for (auto &a : adverts) a.seen();
        advanceMs(100);
    }
    for (auto &a : adverts) TEST_ASSERT_NOT_NULL(find(a));

    int addedBefore = added;
    long n = allocationsDuring([&] {
        for (int round = 0; round < 200; round++) {
            for (auto &a : adverts) a.seen();
            advanceMs(100);
        }
    });
    TEST_ASSERT_EQUAL_MESSAGE(0, n, "an advert for a known fingerprint allocated");
    TEST_ASSERT_EQUAL(addedBefore, added);
}

// A new fingerprint goes into the slab; the only allocation is its RSSI filter, whether a slot
// was free or the oldest fingerprint had to be evicted (the HIL flood's steady state).
static void new_fingerprint_allocates_only_its_filter(void) {
    TEST_ASSERT_GREATER_THAN(0, filterAllocs);
    for (int i = 0; i < 3 * 32; i++) {
        Adv a = named(nextAddr++);
        int before = added;
        long n = allocationsDuring([&] { a.seen(); });
        TEST_ASSERT_EQUAL_MESSAGE(filterAllocs, n, "a new fingerprint allocated more than its filter");
        TEST_ASSERT_EQUAL(before + 1, added);
        advanceMs(25);  // 40 new addresses a second, like the flood
    }
    TEST_ASSERT_EQUAL(32, BleFingerprintCollection::Size(false));
}

// Evicted fingerprints are notified intact, after the lock, and a leased one is never evicted.
static void eviction_skips_leases_and_notifies_intact(void) {
    Adv keep = named(nextAddr++);
    keep.seen();
    size_t cursor = 0;
    BleFingerprintCollection::FingerprintLease lease;
    while (auto l = BleFingerprintCollection::AcquireNext(cursor, false)) {
        if (Ble::addrEq(l.fingerprint->getAddress(), keep.desc.addr)) {
            lease = l;
            break;
        }
        BleFingerprintCollection::Release(l);
    }
    TEST_ASSERT_TRUE(lease);
    const std::string keptId = lease.fingerprint->getId().c_str();

    int deletedBefore = deleted;
    for (int i = 0; i < 4 * 32; i++) {
        advanceMs(25);
        named(nextAddr++).seen();
    }
    TEST_ASSERT_GREATER_OR_EQUAL(4 * 32 - 31, deleted - deletedBefore);
    TEST_ASSERT_EQUAL_STRING_LEN("name:hil-f1ad", lastDeleted, 13);
    TEST_ASSERT_EQUAL_STRING(keptId.c_str(), lease.fingerprint->getId().c_str());
    TEST_ASSERT_TRUE(Ble::addrEq(lease.fingerprint->getAddress(), keep.desc.addr));
    BleFingerprintCollection::Release(lease);
}

// Another task's cleanup expires the whole table and works through the Del callbacks one at a
// time, outside the mutex. New devices arriving meanwhile (here: from inside its first callback,
// as the BLE task would) must still be admitted, not dropped for want of a Free slot: the first
// takes the spare, and its own FingerprintLock drains the rest of the dying list.
static int newDevicesFromOnDel = 0;
static std::vector<Adv> arrivedDuringOnDel;
static void onDelHook() {
    static bool inHook = false;
    if (inHook || newDevicesFromOnDel <= 0) return;
    inHook = true;
    for (; newDevicesFromOnDel > 0; newDevicesFromOnDel--) {
        arrivedDuringOnDel.push_back(named(nextAddr++));
        arrivedDuringOnDel.back().seen();
    }
    inHook = false;
}

static void new_devices_admitted_while_another_task_notifies_deletions(void) {
    advanceMs(200000);
    BleFingerprintCollection::Size(true);
    for (int i = 0; i < 32; i++) named(nextAddr++).seen();
    TEST_ASSERT_EQUAL(32, BleFingerprintCollection::Size(false));

    clearLog();
    arrivedDuringOnDel.clear();
    arrivedDuringOnDel.reserve(8);
    advanceMs(200000);
    newDevicesFromOnDel = 5;
    BleFingerprintCollection::Size(true);  // the "loop task" expires all 32
    TEST_ASSERT_EQUAL(0, newDevicesFromOnDel);
    TEST_ASSERT_FALSE(logHas("no free fingerprint slot"));
    for (auto &a : arrivedDuringOnDel) TEST_ASSERT_NOT_NULL(find(a));
    TEST_ASSERT_EQUAL(5, BleFingerprintCollection::Size(false));
}

// With every fingerprint leased there is nothing to evict: the advert is dropped and counted.
static void full_table_of_leases_drops_and_counts(void) {
    clearLog();
    std::vector<BleFingerprintCollection::FingerprintLease> leases;
    size_t cursor = 0;
    while (auto l = BleFingerprintCollection::AcquireNext(cursor, false)) leases.push_back(l);
    TEST_ASSERT_EQUAL(32, leases.size());

    named(nextAddr++).seen();
    TEST_ASSERT_TRUE(logHas("no free fingerprint slot, advert dropped"));
    TEST_ASSERT_EQUAL(32, BleFingerprintCollection::Size(false));
    for (auto &l : leases) BleFingerprintCollection::Release(l);
}

// No memory for the filter: the advert is skipped and counted, and the next one retries.
static void filter_allocation_failure_skips_the_advert(void) {
    clearLog();
    Adv a = named(nextAddr++);
    failMallocSize = sizeof(AdaptivePercentileRSSI);
    int before = added;
    a.seen();
    failMallocSize = 0;
    TEST_ASSERT_TRUE(logHas("no memory for an RSSI filter, advert skipped"));
    TEST_ASSERT_EQUAL(before, added);
    TEST_ASSERT_NOT_NULL(find(a));

    advanceMs(100);
    a.seen();
    TEST_ASSERT_EQUAL(before + 1, added);
}

// id and name share one buffer: the id is never cut, the name gets what is left, and a shorter
// id gives the name its room back.
static void name_shares_the_buffer_and_id_is_never_cut(void) {
    const std::string longName(60, 'n');

    // A 52-character id leaves 36 for the name.
    Adv a = iBeacon(nextAddr++, 300, 400);
    std::string cfgA = idOf(a);
    TEST_ASSERT_EQUAL(52, cfgA.size());
    std::string json = "{\"name\":\"" + longName + "\"}";
    TEST_ASSERT_TRUE(BleFingerprintCollection::Config(cfgA, json));
    auto *f = find(a);
    TEST_ASSERT_EQUAL_STRING(cfgA.c_str(), f->getId().c_str());
    TEST_ASSERT_EQUAL(FINGERPRINT_TEXT_SIZE - cfgA.size(), f->getName().size());
    TEST_ASSERT_EQUAL_STRING_LEN(longName.c_str(), f->getName().c_str(), f->getName().size());

    // Aliased to a short id, the whole name fits again.
    Adv b = iBeacon(nextAddr++, 500, 600);
    std::string cfgB = idOf(b);
    json = "{\"id\":\"keys\",\"name\":\"" + longName + "\"}";
    TEST_ASSERT_TRUE(BleFingerprintCollection::Config(cfgB, json));
    f = find(b);
    TEST_ASSERT_EQUAL_STRING("keys", f->getId().c_str());
    TEST_ASSERT_EQUAL_STRING(longName.c_str(), f->getName().c_str());

    // The alias is applied again when the beacon comes back as a new fingerprint, and that
    // allocates nothing beyond the filter: findById and the config lookups copy nothing.
    advanceMs(200000);  // past forget_ms, so the fingerprints above are cleaned up
    Adv again = iBeacon(nextAddr++, 500, 600);
    long n = allocationsDuring([&] { again.seen(); });
    TEST_ASSERT_EQUAL(filterAllocs, n);
    TEST_ASSERT_EQUAL_STRING("keys", find(again)->getId().c_str());
    TEST_ASSERT_EQUAL_STRING(longName.c_str(), find(again)->getName().c_str());

    json = "";
    TEST_ASSERT_TRUE(BleFingerprintCollection::Config(cfgA, json));
    TEST_ASSERT_TRUE(BleFingerprintCollection::Config(cfgB, json));
}

// A name cut to fit beside a long id ends on a whole UTF-8 character, never part-way through one.
static void cut_names_stay_valid_utf8(void) {
    const std::string twoE = "\xc3\xa9\xc3\xa9";  // "éé", two 2-byte characters

    Adv a = named(nextAddr++);
    a.seen();
    auto *f = find(a);
    TEST_ASSERT_TRUE(f->setId(std::string(FINGERPRINT_ID_MAX - 2, 'q'), ID_TYPE_ALIAS, twoE));  // room 3: one é
    TEST_ASSERT_EQUAL_STRING("\xc3\xa9", f->getName().c_str());

    Adv b = named(nextAddr++);
    b.seen();
    f = find(b);
    f->setName(twoE);
    TEST_ASSERT_TRUE(f->setId(std::string(FINGERPRINT_ID_MAX, 'r'), ID_TYPE_ALIAS));  // storeId keeps 1 byte: none of é
    TEST_ASSERT_EQUAL_STRING("", f->getName().c_str());
}

static void too_long_ids_are_refused_not_cut(void) {
    clearLog();
    Adv a = named(nextAddr++);
    const std::string id = idOf(a);
    auto *f = find(a);

    // Only the alias is dropped: the rest of the config (here the name) still applies.
    std::string cfgId = id, json = "{\"id\":\"" + std::string(FINGERPRINT_ID_MAX + 1, 'x') + "\",\"name\":\"Kept\"}";
    TEST_ASSERT_TRUE(BleFingerprintCollection::Config(cfgId, json));
    TEST_ASSERT_TRUE(logHas("is over 87 characters, ignored"));
    TEST_ASSERT_EQUAL_STRING(id.c_str(), f->getId().c_str());
    BleFingerprintCollection::DeviceConfigHit hit;
    TEST_ASSERT_TRUE(BleFingerprintCollection::LookupDeviceConfig(id, hit));
    TEST_ASSERT_EQUAL(0, hit.aliasLen);
    TEST_ASSERT_EQUAL_STRING_LEN("Kept", hit.name, hit.nameLen);
    json = "";
    TEST_ASSERT_TRUE(BleFingerprintCollection::Config(cfgId, json));

    // That config gave the first fingerprint an alias-priority id, so try setId on a fresh one.
    Adv b = named(nextAddr++);
    b.seen();
    const std::string idB = idOf(b);
    f = find(b);
    TEST_ASSERT_FALSE(f->setId(std::string(FINGERPRINT_ID_MAX + 1, 'y'), ID_TYPE_ALIAS));
    TEST_ASSERT_TRUE(logHas("id too long for a fingerprint, not set"));
    TEST_ASSERT_EQUAL_STRING(idB.c_str(), f->getId().c_str());

    TEST_ASSERT_TRUE(f->setId(std::string(FINGERPRINT_ID_MAX, 'z'), ID_TYPE_ALIAS));
    TEST_ASSERT_EQUAL(FINGERPRINT_ID_MAX, f->getId().size());
}

static void string_helpers_match_the_old_ones(void) {
    const char *names[] = {"", " ", "-", "a", "A-", "-a", "--a--b--", "Kitchen Plug", "  Kitchen  Plug__2 (Ünï) ", "HIL-f1ad00000001",
                           "x_y_z", "Ölçer", "a.b,c;d", "12345678901234567890123456789"};
    for (const char *n : names) {
        const std::string want = kebabify(n);
        char out[64];
        size_t got = kebabifyInto(n, out, sizeof out);
        TEST_ASSERT_EQUAL_MESSAGE(want.size(), got, n);
        TEST_ASSERT_EQUAL_STRING_LEN_MESSAGE(want.c_str(), out, got, n);
        if (want.size() > 3) {  // too small a buffer: reports the length it needed, writes a prefix
            char small[3];
            TEST_ASSERT_EQUAL(want.size(), kebabifyInto(n, small, sizeof small));
            TEST_ASSERT_EQUAL_STRING_LEN(want.c_str(), small, sizeof small);
        }
    }

    const char *lists[] = {"", " ", "apple:", "APPLE: iBeacon:", "  tile:  sonos: ", "x", "known:f1AD"};
    const char *ids[] = {"", "apple:1005:9-12", "Apple:1005", "ibeacon:f1ad", "tile:abc", "sonos", "x", "known:f1ad00000001", "known:f1"};
    for (const char *l : lists)
        for (const char *i : ids)
            TEST_ASSERT_EQUAL_MESSAGE(prefixExistsReference(l, i), prefixExists(l, i), (std::string(l) + " / " + i).c_str());

    TEST_ASSERT_EQUAL(0, allocationsDuring([] { prefixExists("apple: ibeacon: tile: sonos: known:", "iBeacon:f1ad0000-1234"); }));
}

int main(void) {
    // Allocate everything the stand-ins and std::function need before anything is counted.
    filterAllocs = allocationsDuring([] { tryNew<AdaptivePercentileRSSI>(DEFAULT_RSSI_WINDOW_MS); });

    BleFingerprintCollection::Setup();
    BleFingerprintCollection::onSeen = [](bool) {};
    BleFingerprintCollection::onAdd = [](BleFingerprint *f) {
        added++;
        if (!f->getIgnore()) Log.printf("New | %s | %-58s%.1fdBm\n", f->getMac().c_str(), f->getId().c_str(), f->getRssi());
    };
    BleFingerprintCollection::onDel = [](BleFingerprint *f) {
        deleted++;
        auto id = f->getId();
        memcpy(lastDeleted, id.c_str(), id.size() + 1);
        onDelHook();
    };

    // Refuse a 64-fingerprint slab so ConnectToWifi has to fall back; 32 fits.
    maxFingerprintsSetting = 64;
    failAlignedAbove = 40 * (sizeof(BleFingerprint) + 16);
    BleFingerprintCollection::ConnectToWifi(false);
    failAlignedAbove = SIZE_MAX;
    printf("%s", logBuf);
    TEST_ASSERT_TRUE_MESSAGE(strstr(logBuf, "can't reserve") != nullptr, "no log line for the failed reservation");
    TEST_ASSERT_TRUE_MESSAGE(strstr(logBuf, "max_fingerprints=64 didn't fit, tracking at most 32") != nullptr, "no fallback line");
    printf("sizeof(BleFingerprint) on this host: %zu\n", sizeof(BleFingerprint));

    UNITY_BEGIN();
    RUN_TEST(slab_halves_when_max_fingerprints_does_not_fit);
    RUN_TEST(ids_match_the_formats_main_builds);
    RUN_TEST(longest_advert_id_fits_uncut);
    RUN_TEST(known_fingerprint_advert_allocates_nothing);
    RUN_TEST(new_fingerprint_allocates_only_its_filter);
    RUN_TEST(eviction_skips_leases_and_notifies_intact);
    RUN_TEST(full_table_of_leases_drops_and_counts);
    RUN_TEST(new_devices_admitted_while_another_task_notifies_deletions);
    RUN_TEST(filter_allocation_failure_skips_the_advert);
    RUN_TEST(name_shares_the_buffer_and_id_is_never_cut);
    RUN_TEST(cut_names_stay_valid_utf8);
    RUN_TEST(too_long_ids_are_refused_not_cut);
    RUN_TEST(string_helpers_match_the_old_ones);
    return UNITY_END();
}
