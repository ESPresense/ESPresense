#ifndef _BLEFINGERPRINT_
#define _BLEFINGERPRINT_
#include <ArduinoJson.h>
#include <sys/time.h>

#include <memory>
#include <string>

#include "Ble.h"
#include "BleSensorReading.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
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

class BleFingerprint {
   public:
    BleFingerprint(const Ble::Advert *advertisedDevice);
    bool seen(const Ble::Advert *advertisedDevice);

    bool fill(JsonObject *doc);

    bool report(JsonObject *doc);

    bool query();

    // id/name are written from the BLE host task (seen) and the MQTT task
    // (Config) and read from the loop and httpd tasks: every access goes through fieldLock().
    // Reading a std::string mid-assignment on another core was a LoadProhibited on the S3.
    const std::string getId() const { FieldLock l; return id; }

    const std::string getName() const { FieldLock l; return name; }

    void setName(const std::string &name) { FieldLock l; this->name = name; }

    static void InitLocks();
    struct FieldLock {
        FieldLock() { xSemaphoreTakeRecursive(fieldMutex, portMAX_DELAY); }
        ~FieldLock() { xSemaphoreGiveRecursive(fieldMutex); }
    };

    bool setId(const std::string &newId, short int newIdType, const std::string &newName = "");

    void setInitial(const BleFingerprint &other);

    const std::string getMac() const;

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

    bool added = false, close = false, reported = false, ignore = false, allowQuery = false, isQuerying = false, hidden = false, connectable = false, countable = false, counting = false, isNode = false, hasBcnUuid = false;
    uint16_t bcnCrc = 0;  // CRC-16 of the locked iBeacon UUID; sits in the padding after the flags
    struct Sample {
        float rssi, rssiVar, dist, distVar;
        BleSensorReading sensorReading;
        rssi1m_t reference;
        int8_t rssiOffset;
        bool close;
    };
    Sample sample() const;
    bool fillSample(JsonObject *doc, const Sample &value);
    void advanceSchedule(int64_t now, uint32_t clockGeneration);
    // Only fingerprints with a live RSSI window need to own a pending report.
    struct ReportFilter : AdaptivePercentileRSSI {
        using AdaptivePercentileRSSI::AdaptivePercentileRSSI;
        explicit ReportFilter(const AdaptivePercentileRSSI &history) : AdaptivePercentileRSSI(history) {}
        Sample pendingSample{};
        uint32_t generation = 0;
        int64_t cursorMs = 0, capturedMs = -1;
        int period = -1;
        uint8_t divisions = 0;
        bool pending = false, pendingIsLatest = false, pendingRegular = false;
    };
    uint8_t slot = 0;
    int8_t raw = 0;
    ble_addr_t address;
    int8_t rssiOffset = 0;  // the rx_offset_rssi rssi was computed with, so rawRssi = rssi - rssiOffset
    std::string id, name;
    short int idType = NO_ID_TYPE;
    float rssi = NO_RSSI, rssiVar = 0;
    rssi1m_t calRssi = NO_RSSI, bcnRssi = NO_RSSI, mdRssi = NO_RSSI, asRssi = NO_RSSI;  // 1 m references
    unsigned int qryAttempts = 0, qryDelayMillis = 0;
    float dist = 0, distVar = 0, lastReported = 0;
    unsigned long firstSeenMillis, lastSeenMillis = 0, lastQryMillis = 0;
    unsigned long seenCount = 1, lastSeenCount = 0;
    BleSensorReading sensorReading;
    std::unique_ptr<ReportFilter> adaptivePercentileRSSI;
    std::unique_ptr<QueryReport> queryReport = nullptr;

    static bool shouldHide(const std::string &s);
    void fingerprint(const Ble::Advert *advertisedDevice);
    void fingerprintServiceAdvertisements(const Ble::Advert *advertisedDevice, size_t serviceAdvCount, bool haveTxPower, int8_t txPower);
    void fingerprintServiceData(const Ble::Advert *advertisedDevice, size_t serviceDataCount, bool haveTxPower, int8_t txPower);
    void fingerprintManufactureData(const Ble::Advert *advertisedDevice, bool haveTxPower, int8_t txPower);
    void applySensorReading(const BleSensorReading &reading);
};

#endif
