#ifndef _BLEFINGERPRINT_
#define _BLEFINGERPRINT_
#include <ArduinoJson.h>
#include <sys/time.h>

#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <string_view>

#include "Ble.h"
#include "BleSensorReading.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "TryNew.h"
#include "util.h"

#include "QueryReport.h"
#include "rssi.h"
#include "string_utils.h"
#include "AdaptivePercentileRSSI.h"


#define ID_TYPE_TX_POW short(1)

#define NO_ID_TYPE short(0)

#define ID_TYPE_ECHO_LOST short(-10)
#define ID_TYPE_MISC_APPLE short(-5)

#define ID_TYPE_RAND_MAC short(1)
#define ID_TYPE_RAND_STATIC_MAC short(5)
#define ID_TYPE_AD short(10)
#define ID_TYPE_SD short(15)
#define ID_TYPE_MD short(20)
#define ID_TYPE_KSENSOR short(25)  // fallback for nameless KKM sensors; names, public MACs and beacon IDs win
#define ID_TYPE_BTHOME short(25)  // fallback for nameless sensors; names and public MACs win
#define ID_TYPE_MISC short(30)
#define ID_TYPE_FINDMY short(32)
#define ID_TYPE_NAME short(35)
#define ID_TYPE_MSFT short(40)
#define ID_TYPE_UNIQUE short(50)
#define ID_TYPE_PUBLIC_MAC short(55)
#define ID_TYPE_SONOS short(105)
#define ID_TYPE_GARMIN short(107)
#define ID_TYPE_MIKROTIK short(108)
#define ID_TYPE_MITHERM short(110)
#define ID_TYPE_MIFIT short(115)
#define ID_TYPE_EXPOSURE short(120)
#define ID_TYPE_SMARTTAG short(121)
#define ID_TYPE_ITAG short(125)
#define ID_TYPE_ITRACK short(127)
#define ID_TYPE_NUT short(128)
#define ID_TYPE_FLORA short(129)
#define ID_TYPE_TRACKR short(130)
#define ID_TYPE_TILE short(135)
#define ID_TYPE_MEATER short(140)
#define ID_TYPE_TRACTIVE short(142)
#define ID_TYPE_VANMOOF short(145)
#define ID_TYPE_DEXA short(146)
#define ID_TYPE_APPLE_NEARBY short(150)
#define ID_TYPE_QUERY_MODEL short(155)
#define ID_TYPE_QUERY_NAME short(160)
#define ID_TYPE_RM_ASST short(165)
#define ID_TYPE_EBEACON short(170)
#define ID_TYPE_ABEACON short(175)
#define ID_TYPE_IBEACON short(180)
#define ID_TYPE_ONEKEY short(185)  // above iBeacon: upgrades a tag keyed as iBeacon before its ONE-KEY frame was heard
#define ID_TYPE_KNOWN_IRK short(200)
#define ID_TYPE_KNOWN_MAC short(210)
#define ID_TYPE_ALIAS short(250)

// The longest id the advert parser can build. A legacy advert is at most 31 bytes, so its
// longest id is "ad:" plus fourteen 16-bit service UUIDs ("0x180f" each): 87 characters. A
// longer id (a config alias, say) is refused rather than cut, since a cut id might not be unique.
constexpr size_t FINGERPRINT_ID_MAX = 87;
// id and name share one fixed buffer inside the fingerprint, id first. The id always fits; a
// name gets what is left, so a long name next to a long id is cut (a name can be, an id can't).
constexpr size_t FINGERPRINT_TEXT_SIZE = FINGERPRINT_ID_MAX + 1;

// A copy of a fingerprint's id or name, NUL-terminated, on the caller's stack: reading one
// allocates nothing. data()/size() let ArduinoJson copy it like a std::string.
struct FingerprintText {
    char s[FINGERPRINT_TEXT_SIZE + 1];
    uint8_t len = 0;

    FingerprintText() { s[0] = 0; }
    explicit FingerprintText(std::string_view v) { assign(v); }
    void assign(std::string_view v) {
        len = v.size() < FINGERPRINT_TEXT_SIZE ? v.size() : FINGERPRINT_TEXT_SIZE;
        memcpy(s, v.data(), len);
        s[len] = 0;
    }
    const char *c_str() const { return s; }
    const char *data() const { return s; }
    size_t size() const { return len; }
    bool empty() const { return len == 0; }
    std::string_view view() const { return {s, len}; }
    bool operator==(std::string_view o) const { return view() == o; }
    bool operator!=(std::string_view o) const { return view() != o; }
};

class BleFingerprint {
   public:
    BleFingerprint(const Ble::Advert *advertisedDevice);
    bool seen(const Ble::Advert *advertisedDevice);

    bool fill(JsonObject *doc);

    bool report(JsonObject *doc);

    bool query();

    // id/name are written from the BLE host task (seen) and the MQTT task
    // (Config) and read from the loop and httpd tasks: every access goes through FieldLock.
    // Reading a std::string mid-assignment on another core was a LoadProhibited on the S3; the
    // fixed buffer can tear the same way, so readers still copy it out under the lock.
    FingerprintText getId() const { FieldLock l; return FingerprintText(idView()); }

    FingerprintText getName() const { FieldLock l; return FingerprintText(nameView()); }

    bool idEquals(std::string_view other) const { FieldLock l; return idView() == other; }

    void setName(std::string_view name) { FieldLock l; storeName(name); }

    static void InitLocks();
    struct FieldLock {
        FieldLock() { xSemaphoreTakeRecursive(fieldMutex, portMAX_DELAY); }
        ~FieldLock() { xSemaphoreGiveRecursive(fieldMutex); }
    };

    // newId and newName must not point into this fingerprint's own text.
    bool setId(std::string_view newId, short int newIdType, std::string_view newName = {});

    void setInitial(const BleFingerprint &other);

    const std::string getMac() const;  // 12 hex digits: fits std::string's inline buffer, no heap
    void getMac(char (&out)[13]) const;

    const short getIdType() const { return idType; }

    const float getDistance() const { return dist; }

    const float getRssi() const { return rssi; }
    const float getRawRssi() const { return raw; }

    const int get1mRssi() const;
    void set1mRssi(rssi1m_t rssi) { calRssi = rssi; }

    const ble_addr_t &getAddress() const { return address; }
    // A fingerprint locked to an iBeacon only accepts adverts carrying that UUID, so a beacon that
    // swaps UUID on motion (BC04P trigger slot, #2492) becomes a second fingerprint on the same MAC.
    bool hasIBeacon() const { return hasBcnUuid; }
    uint16_t iBeaconCrc() const { return bcnCrc; }

    const unsigned long getMsSinceLastSeen() const { return lastSeenMillis ? millis() - lastSeenMillis : 4294967295; };

    const unsigned long getMsSinceFirstSeen() const { return millis() - firstSeenMillis; };

    const bool getVisible() const { return !ignore && !hidden; }

    const bool getAdded() const { return added; };

    const bool getIgnore() const { return ignore; };

    const bool getAllowQuery() const { return allowQuery; };

    const bool hasReport() { return queryReport != nullptr; };
    const QueryReport getReport() { return *queryReport; };
    void setReport(const QueryReport &report) { queryReport = std::unique_ptr<QueryReport>(new QueryReport{report}); };
    void clearReport() { queryReport.reset(); };

    unsigned int getSeenCount() {
        auto sc = seenCount - lastSeenCount;
        lastSeenCount = seenCount;
        return sc;
    }

    bool shouldCount();
    void fingerprintAddress();
    void expire();

   private:
    static SemaphoreHandle_t fieldMutex;

    // Ordered to pack: 200 bytes on the 32-bit chips with 1 byte of padding. The slab holds
    // max_fingerprints + 1 of these from boot, so each byte here costs that many bytes of heap.
    uint64_t nextReportMs = 0;
    ble_addr_t address;
    uint8_t idLen = 0, nameLen = 0;  // text[0, idLen) is the id, text[idLen, idLen + nameLen) the name
    int8_t raw = 0;         // the advert's RSSI, as received
    int8_t rssiOffset = 0;  // the rx_offset_rssi rssi was computed with, so rawRssi = rssi - rssiOffset
    char text[FINGERPRINT_TEXT_SIZE];
    bool added = false, close = false, reported = false, ignore = false, allowQuery = false, isQuerying = false, hidden = false, connectable = false, countable = false, counting = false, isNode = false, hasBcnUuid = false;
    uint16_t bcnCrc = 0;  // CRC-16 of the locked iBeacon UUID
    short int idType = NO_ID_TYPE;
    rssi1m_t calRssi = NO_RSSI, bcnRssi = NO_RSSI, mdRssi = NO_RSSI, asRssi = NO_RSSI;  // 1 m references
    float rssi = NO_RSSI, rssiVar = 0;
    unsigned int qryAttempts = 0, qryDelayMillis = 0;
    float dist = 0, distVar = 0, lastReported = 0;
    unsigned long firstSeenMillis, lastSeenMillis = 0, lastQryMillis = 0;
    unsigned long seenCount = 1, lastSeenCount = 0;
    BleSensorReading sensorReading;
    FreeUnique<AdaptivePercentileRSSI> adaptivePercentileRSSI;
    std::unique_ptr<QueryReport> queryReport = nullptr;

    std::string_view idView() const { return {text, idLen}; }
    std::string_view nameView() const { return {text + idLen, nameLen}; }
    void storeName(std::string_view name);
    void storeId(std::string_view id);
    // Would setId() take an id of this type? Checked before an id is built, so an advert for a
    // fingerprint whose id is settled formats nothing.
    bool acceptsIdType(short newIdType) const {
        if (idType < 0 && newIdType < 0 && newIdType >= idType) return false;
        if (idType > 0 && newIdType <= idType) return false;
        return true;
    }
    bool applyId(std::string_view newId, short newIdType, std::string_view newName);
    void setIdWithMac(const char *prefix, short newIdType);

    static bool shouldHide(std::string_view s);
    uint8_t calculateTimeSlot(); // Calculate time slot (0-3) based on device ID
    void fingerprint(const Ble::Advert *advertisedDevice);
    void fingerprintServiceAdvertisements(const Ble::Advert *advertisedDevice, size_t serviceAdvCount, bool haveTxPower, int8_t txPower);
    void fingerprintServiceData(const Ble::Advert *advertisedDevice, size_t serviceDataCount, bool haveTxPower, int8_t txPower);
    void fingerprintManufactureData(const Ble::Advert *advertisedDevice, bool haveTxPower, int8_t txPower);
    void applySensorReading(const BleSensorReading &reading);
};

#endif
