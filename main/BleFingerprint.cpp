#include "BleFingerprint.h"
#include "ReportSlots.h"
#include "NTP.h"

#include "esp_crc.h"

#include <math.h>
#include <stdint.h>

#include <algorithm>

#include "BleFingerprintCollection.h"
#include "BleUuids.h"
#include "BleSensorParser.h"
#include "Logger.h"
#include "MiFloraHandler.h"
#include "NameModelHandler.h"
#include "defaults.h"
#include "globals.h"
#include "mbedtls/aes.h"
#include "rssi.h"
#include "string_utils.h"
#include "util.h"

SemaphoreHandle_t BleFingerprint::fieldMutex = nullptr;

// min(10^attempts, 60000) by repeated multiply: pow(10, n) here was enough to drag newlib's
// 4.5KB double-precision pow() into the image. Stops multiplying at the cap, so it can't overflow.
// Takes unsigned to match qryAttempts: as an int parameter, a count past INT_MAX converted
// negative, the loop never ran, and the backoff collapsed to 1ms instead of saturating.
static constexpr unsigned queryBackoffMs(unsigned attempts) {
    unsigned ms = 1;
    for (unsigned i = 0; i < attempts && ms < 60000; i++) ms *= 10;
    return ms < 60000 ? ms : 60000;
}
static_assert(queryBackoffMs(0) == 1 && queryBackoffMs(1) == 10 && queryBackoffMs(3) == 1000, "backoff is 10^attempts");
static_assert(queryBackoffMs(5) == 60000 && queryBackoffMs(99) == 60000, "backoff saturates at 60s");
static_assert(queryBackoffMs(0x80000000u) == 60000 && queryBackoffMs(0xFFFFFFFFu) == 60000, "saturates past INT_MAX");

void BleFingerprint::InitLocks() {
    if (!fieldMutex) fieldMutex = xSemaphoreCreateRecursiveMutex();
}

BleFingerprint::BleFingerprint(const Ble::Advert *advertisedDevice) {
    firstSeenMillis = millis();
    address = advertisedDevice->getAddress();
    raw = advertisedDevice->getRSSI();
    rssiOffset = BleFingerprintCollection::rxOffsetRssi;
    rssi = raw + rssiOffset;
    dist = rssiToDistance(get1mRssi(), rssi, BleFingerprintCollection::absorption);
    seenCount = 1;
    queryReport = nullptr;
    fingerprintAddress();
}

void BleFingerprint::setInitial(const BleFingerprint &other) {
    rssi = other.rssi;
    rssiOffset = other.rssiOffset;
    rssiVar = other.rssiVar;
    dist = other.dist;
    distVar = other.distVar;
    raw = other.raw;
    if (other.adaptivePercentileRSSI)
        adaptivePercentileRSSI = std::make_unique<ReportFilter>(static_cast<const AdaptivePercentileRSSI &>(*other.adaptivePercentileRSSI));
    else
        adaptivePercentileRSSI.reset();
}

bool BleFingerprint::shouldHide(const std::string &s) {
    if (BleFingerprintCollection::include.length() > 0 && !prefixExists(BleFingerprintCollection::include, s)) return true;
    return (BleFingerprintCollection::exclude.length() > 0 && prefixExists(BleFingerprintCollection::exclude, s));
}

bool BleFingerprint::setId(const std::string &newId, short newIdType, const std::string &newName) {
    FieldLock lock;  // recursive: the alias path re-enters
    if (idType < 0 && newIdType < 0 && newIdType >= idType) return false;
    if (idType > 0 && newIdType <= idType) return false;

    ignore = newIdType < 0;
    idType = newIdType;

    DeviceConfig dc;
    if (BleFingerprintCollection::FindDeviceConfig(newId, dc)) {
        if (dc.calRssi != NO_RSSI)
            calRssi = dc.calRssi;
        if (!dc.alias.empty())
            return setId(dc.alias, ID_TYPE_ALIAS, dc.name);
        if (!dc.name.empty())
            name = dc.name;
    } else if (!newName.empty() && name != newName)
        name = newName;

    // Compute new allowQuery based on final newId (after alias recursion)
    {
        bool baseAllow = !ignore;
        bool newQuery = false;
        if (baseAllow) {
            DeviceConfig dcCheck;
            bool found = BleFingerprintCollection::FindDeviceConfig(newId, dcCheck);
            if (!found) found = BleFingerprintCollection::FindDeviceConfigByAlias(newId, dcCheck);
            if (found && dcCheck.allowConnect) {
                newQuery = true;
            } else {
                newQuery = !BleFingerprintCollection::query.empty() && prefixExists(BleFingerprintCollection::query, newId);
            }
        }
        if (newQuery != allowQuery) {
            allowQuery = newQuery;
            if (allowQuery) {
                qryAttempts = 0;
                if (rssi < -80) {
                    qryDelayMillis = 30000;
                    lastQryMillis = millis();
                } else if (rssi < -70) {
                    qryDelayMillis = 5000;
                    lastQryMillis = millis();
                }
            }
        }
    }

    if (id != newId) {
        bool newHidden = shouldHide(newId);
        countable = !ignore && !hidden && !BleFingerprintCollection::countIds.empty() && prefixExists(BleFingerprintCollection::countIds, newId);
        hidden = newHidden;
        added = false;
        id = newId;
        slot = ReportSlots::slot(id);
        lastReported = NAN;
        if (adaptivePercentileRSSI) adaptivePercentileRSSI->period = -1;
        reported = true;
        isNode = startsWith(newId, "node:");
    }

    return true;
}

const std::string BleFingerprint::getMac() const {
    const auto *nativeAddress = address.val;
    return Sprintf("%02x%02x%02x%02x%02x%02x", nativeAddress[5], nativeAddress[4], nativeAddress[3], nativeAddress[2], nativeAddress[1], nativeAddress[0]);
}

const int BleFingerprint::get1mRssi() const {
    if (calRssi != NO_RSSI) return calRssi;
    if (bcnRssi != NO_RSSI) return bcnRssi;
    if (mdRssi != NO_RSSI) return mdRssi;
    if (asRssi != NO_RSSI) return asRssi;
    return BleFingerprintCollection::rxRefRssi + DEFAULT_TX;
}

void BleFingerprint::fingerprint(const Ble::Advert *advertisedDevice) {
    FieldLock lock;  // publish the decoded fields together; setId() can re-enter
    // sensorReading is not reset here: a device spreads its readings over several
    // advertisements, so each field keeps its last value until a newer one arrives.
    if (advertisedDevice->haveName()) {
        const std::string name = advertisedDevice->getName();
        if (!name.empty()) setId(std::string("name:") + kebabify(name), ID_TYPE_NAME, name);
    }

    if (advertisedDevice->getAdvType() > 0)
        connectable = true;

    size_t serviceAdvCount = advertisedDevice->getServiceUUIDCount();
    size_t serviceDataCount = advertisedDevice->getServiceDataCount();
    bool haveTxPower = advertisedDevice->haveTXPower();
    int8_t txPower = advertisedDevice->getTXPower();

    if (serviceAdvCount > 0) fingerprintServiceAdvertisements(advertisedDevice, serviceAdvCount, haveTxPower, txPower);
    if (serviceDataCount > 0) fingerprintServiceData(advertisedDevice, serviceDataCount, haveTxPower, txPower);
    if (advertisedDevice->haveManufacturerData()) fingerprintManufactureData(advertisedDevice, haveTxPower, txPower);
}

static int bt_encrypt_be(const uint8_t *key, const uint8_t *plaintext, uint8_t *enc_data) {
    mbedtls_aes_context ctx;
    mbedtls_aes_init(&ctx);
    if (mbedtls_aes_setkey_enc(&ctx, key, 128) != 0) {
        mbedtls_aes_free(&ctx);
        return BLE_HS_EUNKNOWN;
    }
    if (mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, plaintext, enc_data) != 0) {
        mbedtls_aes_free(&ctx);
        return BLE_HS_EUNKNOWN;
    }
    mbedtls_aes_free(&ctx);
    return 0;
}

// Was a Resolvable Private Address generated from this IRK? (BLE Core spec RPA resolution)
static bool ble_ll_resolv_rpa(const uint8_t *rpa, const uint8_t *irk) {
    uint8_t key[16], plain[16] = {0}, cipher[16];
    memcpy(key, irk, 16);
    plain[15] = rpa[3];
    plain[14] = rpa[4];
    plain[13] = rpa[5];
    bt_encrypt_be(key, plain, cipher);
    return !(cipher[15] != rpa[0] || cipher[14] != rpa[1] || cipher[13] != rpa[2]);
}

void BleFingerprint::fingerprintAddress() {
    auto mac = getMac();
    if (!BleFingerprintCollection::knownMacs.empty() && prefixExists(BleFingerprintCollection::knownMacs, mac))
        setId("known:" + mac, ID_TYPE_KNOWN_MAC);
    else {
        switch (address.type) {
            case BLE_ADDR_PUBLIC:
            case BLE_ADDR_PUBLIC_ID:
                setId(mac, ID_TYPE_PUBLIC_MAC);
                break;
            case BLE_ADDR_RANDOM:
            case BLE_ADDR_RANDOM_ID: {
                const auto *naddress = address.val;
                if ((naddress[5] & 0xc0) == 0xc0)
                    setId(mac, ID_TYPE_RAND_STATIC_MAC);
                else {
                    const auto &knownIrks = BleFingerprintCollection::irks;
                    auto it = std::find_if(knownIrks.begin(), knownIrks.end(), [naddress](uint8_t *irk) { return ble_ll_resolv_rpa(naddress, irk); });
                    if (it != knownIrks.end()) {
                        setId(std::string("irk:") + hexStr(*it, 16), ID_TYPE_KNOWN_IRK);
                        break;
                    }
                    setId(mac, ID_TYPE_RAND_MAC);
                }
                break;
            }
            default:
                setId(mac, ID_TYPE_RAND_MAC);
                break;
        }
    }
}

void BleFingerprint::fingerprintServiceAdvertisements(const Ble::Advert *advertisedDevice, size_t serviceAdvCount, bool haveTxPower, int8_t txPower) {
    for (size_t i = 0; i < serviceAdvCount; i++) {
        auto uuid = advertisedDevice->getServiceUUID(i);
#ifdef VERBOSE
        Log.printf("Verbose | %s | %-58s%.1fdBm AD: %s\n", getMac().c_str(), getId().c_str(), rssi, Ble::uuidStr(uuid).c_str());
#endif
        if (Ble::uuidEq(uuid, tileUUID)) {
            asRssi = BleFingerprintCollection::rxRefRssi + TILE_TX;
            setId("tile:" + getMac(), ID_TYPE_TILE);
            return;
        } else if (Ble::uuidEq(uuid, sonosUUID)) {
            asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setId("sonos:" + getMac(), ID_TYPE_SONOS);
            return;
        } else if (Ble::uuidEq(uuid, oneKeyUUID)) {
            // Its iBeacon frame (UUID not tag-specific, rssi@1m bogus -120 dBm) is ignored; key by MAC and use the default 1 m reference.
            bcnRssi = NO_RSSI;
            setId("onekey:" + getMac(), ID_TYPE_ONEKEY);
            return;
        } else if (Ble::uuidEq(uuid, itagUUID)) {
            asRssi = BleFingerprintCollection::rxRefRssi + (haveTxPower ? txPower : ITAG_TX);
            setId("itag:" + getMac(), ID_TYPE_ITAG);
            return;
        } else if (Ble::uuidEq(uuid, trackrUUID)) {
            asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setId("trackr:" + getMac(), ID_TYPE_TRACKR);
            return;
        } else if (Ble::uuidEq(uuid, tractiveUUID)) {
            asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setId("tractive:" + getMac(), ID_TYPE_TRACTIVE);
            return;
        } else if (Ble::uuidEq(uuid, vanmoofUUID)) {
            asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setId("vanmoof:" + getMac(), ID_TYPE_VANMOOF);
            return;
        } else if (Ble::uuidEq(uuid, meaterService)) {
            asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setId("meater:" + getMac(), ID_TYPE_MEATER);
            return;
        } else if (Ble::uuidEq(uuid, nutUUID)) {
            asRssi = BleFingerprintCollection::rxRefRssi + (haveTxPower ? txPower : NUT_TX);
            setId("nut:" + getMac(), ID_TYPE_NUT);
            return;
        } else if (Ble::uuidEq(uuid, miFloraUUID)) {
            asRssi = BleFingerprintCollection::rxRefRssi + (haveTxPower ? txPower : FLORA_TX);
            setId("flora:" + getMac(), ID_TYPE_FLORA);
            return;
        } else if (Ble::uuidEq(uuid, dexaUUID)) {
            asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setId("dexa:" + getMac(), ID_TYPE_DEXA);
            return;
        }
    }

    std::string fingerprint = "ad:";
    asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
    for (size_t i = 0; i < serviceAdvCount; i++)
        fingerprint += Ble::uuidStr(advertisedDevice->getServiceUUID(i));
    if (haveTxPower) fingerprint += toStr(-txPower);
    setId(fingerprint, ID_TYPE_AD);
}

void BleFingerprint::fingerprintServiceData(const Ble::Advert *advertisedDevice, size_t serviceDataCount, bool haveTxPower, int8_t txPower) {
    asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
    std::string fingerprint = "";
    for (size_t i = 0; i < serviceDataCount; i++) {
        auto uuid = advertisedDevice->getServiceDataUUID(i);
        std::string strServiceData = advertisedDevice->getServiceData(i);
#ifdef VERBOSE
        Log.printf("Verbose | %s | %-58s%.1fdBm SD: %s/%s\n", getMac().c_str(), getId().c_str(), rssi, Ble::uuidStr(uuid).c_str(), hexStr(strServiceData).c_str());
#endif
        BleSensorReading reading;
        const bool decoded = uuid.u.type == BLE_UUID_TYPE_16 &&
                             parseBleSensorServiceData(uuid.u16.value, (const uint8_t *)strServiceData.data(), strServiceData.size(), reading);
        if (decoded) applySensorReading(reading);  // telemetry only; identity is decided below
        if (decoded && (uuid.u16.value == 0xfcd2 || uuid.u16.value == 0x181c)) {  // plaintext BTHome
            setId("bthome:" + getMac(), ID_TYPE_BTHOME);
        } else if (Ble::uuidEq(uuid, exposureUUID)) {  // found COVID-19 exposure tracker
            bcnRssi = BleFingerprintCollection::rxRefRssi + EXPOSURE_TX;
            setId("exp:" + toStr((unsigned)strServiceData.length()), ID_TYPE_EXPOSURE);
        } else if (Ble::uuidEq(uuid, smartTagUUID)) {  // found Samsung smart tag
            asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setId("smarttag:" + toStr((unsigned)strServiceData.length()), ID_TYPE_SMARTTAG);
        } else if (Ble::uuidEq(uuid, miThermUUID)) {
            asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            if (strServiceData.length() == 15) {  // custom format
                auto serviceData = strServiceData.c_str();
                int16_t t;
                uint16_t h, v;
                memcpy(&t, serviceData + 6, 2);
                memcpy(&h, serviceData + 8, 2);
                memcpy(&v, serviceData + 10, 2);
                sensorReading.temp = float(t) / 100.0f;
                sensorReading.humidity = float(h) / 100.0f;
                sensorReading.mv = v;
                sensorReading.battery = serviceData[12];
                setId("miTherm:" + getMac(), ID_TYPE_MITHERM);
            } else if (strServiceData.length() == 13) {  // format atc1441
                auto serviceData = strServiceData.c_str();
                int16_t x = (serviceData[6] << 8) | (uint8_t)serviceData[7];
                sensorReading.temp = float(x) / 10.0f;
                sensorReading.humidity = (uint8_t)serviceData[8];
                sensorReading.mv = x = ((uint8_t)serviceData[10] << 8) | (uint8_t)serviceData[11];
                sensorReading.battery = serviceData[9];
                setId("miTherm:" + getMac(), ID_TYPE_MITHERM);
            }
        } else if (decoded && Ble::uuidEq(uuid, eddystoneUUID)) {  // KKM sensor/System frame
            setId("ksensor:" + getMac(), ID_TYPE_KSENSOR);
        } else if (Ble::uuidEq(uuid, eddystoneUUID) && strServiceData.length() > 0) {
            const auto *d = (const uint8_t *)strServiceData.data();
            if (d[0] == 0x10 && strServiceData.length() >= 2 && strServiceData.length() <= 18) {  // URL frame
                bcnRssi = eddystone1mRssi((int8_t)d[1]);
            } else if (d[0] == 0x20 && strServiceData.length() >= 6) {  // TLM frame
                const uint16_t tlmVoltage = (d[2] << 8) | d[3];
                if (tlmVoltage) sensorReading.mv = tlmVoltage;
                sensorReading.temp = (int8_t)d[4] + d[5] / 256.0f;
            } else if (d[0] == 0x00 && strServiceData.length() >= 18) {  // UID frame
                bcnRssi = eddystone1mRssi((int8_t)d[1]);
                setId(Sprintf("eddy:%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x-%02x%02x%02x%02x%02x%02x",
                              d[2], d[3], d[4], d[5], d[6], d[6], d[7], d[8], d[9], d[10], d[11], d[12], d[13], d[14], d[15], d[16], d[17]),
                      ID_TYPE_EBEACON);
            }
        } else {
            fingerprint += Ble::uuidStr(uuid);
        }
    }
    if (!fingerprint.empty()) {
        if (haveTxPower) fingerprint += toStr(-txPower);
        setId("sd:" + fingerprint, ID_TYPE_SD);
    }
}

// Beacon payload (iBeacon and AltBeacon share the layout after the 4-byte prefix):
// [4..19] uuid big-endian, [20..21] major, [22..23] minor, [24] rssi@1m.
static std::string beaconUuid(const uint8_t *d) {
    return Sprintf("%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                   d[4], d[5], d[6], d[7], d[8], d[9], d[10], d[11], d[12], d[13], d[14], d[15], d[16], d[17], d[18], d[19]);
}

void BleFingerprint::fingerprintManufactureData(const Ble::Advert *advertisedDevice, bool haveTxPower, int8_t txPower) {
    std::string strManufacturerData = advertisedDevice->getManufacturerData();
#ifdef VERBOSE
    Log.printf("Verbose | %s | %-58s%.1fdBm MD: %s\n", getMac().c_str(), getId().c_str(), rssi, hexStr(strManufacturerData).c_str());
#endif
    if (strManufacturerData.length() >= 2) {
        const auto *d = (const uint8_t *)strManufacturerData.data();
        std::string manuf = Sprintf("%02x%02x", d[1], d[0]);
        BleSensorReading reading;
        const bool decoded = parseBleSensorManufacturerData(d, strManufacturerData.size(), reading);
        if (decoded) applySensorReading(reading);  // telemetry only; identity is decided below

        if (manuf == "004c")  // Apple
        {
            if (strManufacturerData.length() == 25 && d[2] == 0x02 && d[3] == 0x15 && idType == ID_TYPE_ONEKEY) {
                bcnRssi = NO_RSSI;  // ONE-KEY tag: ignore its iBeacon identity and bogus rssi@1m (see service UUID branch)
            } else if (strManufacturerData.length() == 25 && d[2] == 0x02 && d[3] == 0x15) {
                bcnRssi = (int8_t)d[24];
                unsigned major = (d[20] << 8) | d[21], minor = (d[22] << 8) | d[23];
                if (setId(Sprintf("iBeacon:%s-%u-%u", beaconUuid(d).c_str(), major, minor), bcnRssi != 3 ? ID_TYPE_IBEACON : ID_TYPE_ECHO_LOST) && bcnRssi != 3) {
                    bcnCrc = esp_crc16_le(0, d + 4, 16);
                    hasBcnUuid = true;
                }
            } else if (strManufacturerData.length() >= 4 && d[2] == 0x10) {
                std::string pid = Sprintf("apple:%02x%02x:%u", d[2], d[3], (unsigned)strManufacturerData.length());
                if (haveTxPower) pid += toStr(-txPower);
                setId(pid, ID_TYPE_APPLE_NEARBY);
                mdRssi = BleFingerprintCollection::rxRefRssi + APPLE_TX;
            } else if (strManufacturerData.length() >= 4 && d[2] == 0x12 && strManufacturerData.length() == 29) {
                setId("apple:findmy", ID_TYPE_FINDMY);
                mdRssi = BleFingerprintCollection::rxRefRssi + APPLE_TX;
            } else if (strManufacturerData.length() >= 4) {
                std::string pid = Sprintf("apple:%02x%02x:%u", d[2], d[3], (unsigned)strManufacturerData.length());
                if (haveTxPower) pid += toStr(-txPower);
                setId(pid, ID_TYPE_MISC_APPLE);
                mdRssi = BleFingerprintCollection::rxRefRssi + APPLE_TX;
            }
        } else if (manuf == "05a7")  // Sonos
        {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setId("sonos:" + getMac(), ID_TYPE_SONOS);
        } else if (manuf == "0087")  // Garmin
        {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setId("garmin:" + getMac(), ID_TYPE_GARMIN);
        } else if (manuf == "094f")  // MikroTik tags (TG-BT5) in their native format
        {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setId("mikrotik:" + getMac(), ID_TYPE_MIKROTIK);
        } else if (decoded && manuf == "0a53")  // KKM KSensor v2
        {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setId("ksensor:" + getMac(), ID_TYPE_KSENSOR);
        } else if (manuf == "4d4b")  // iTrack
        {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setId("iTrack:" + getMac(), ID_TYPE_ITRACK);
        } else if (manuf == "0157")  // Mi-fit
        {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setId("mifit:" + getMac(), ID_TYPE_MIFIT);
        } else if (manuf == "0006" && strManufacturerData.length() == 29)  // microsoft
        {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setId(Sprintf("msft:cdp:%02x%02x", d[3], d[5]), ID_TYPE_MSFT);
        } else if (manuf == "0075")  // samsung
        {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setId("samsung:" + getMac(), ID_TYPE_MISC);
        } else if (manuf == "beac" && strManufacturerData.length() == 26) {
            unsigned major = (d[20] << 8) | d[21], minor = (d[22] << 8) | d[23];
            setId(Sprintf("altBeacon:%s-%u-%u", beaconUuid(d).c_str(), major, minor), ID_TYPE_ABEACON);
            bcnRssi = (int8_t)d[24];
        } else if (manuf != "0000") {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            std::string fingerprint = Sprintf("md:%s:%u", manuf.c_str(), (unsigned)strManufacturerData.length());
            if (haveTxPower) fingerprint += toStr(-txPower);
            setId(fingerprint, ID_TYPE_MD);
        }
    }
}

void BleFingerprint::applySensorReading(const BleSensorReading &reading) {
    if (isfinite(reading.temp)) sensorReading.temp = reading.temp;
    if (isfinite(reading.humidity)) sensorReading.humidity = reading.humidity;
    if (reading.mv) sensorReading.mv = reading.mv;
    if (reading.battery != 0xff) sensorReading.battery = reading.battery;
    if (reading.lowBattery >= 0) sensorReading.lowBattery = reading.lowBattery;
#if BLE_AXIS
    if (reading.hasAcceleration) {
        sensorReading.accelX = reading.accelX;
        sensorReading.accelY = reading.accelY;
        sensorReading.accelZ = reading.accelZ;
        sensorReading.hasAcceleration = true;
    }
#endif
}

bool BleFingerprint::seen(const Ble::Advert *advertisedDevice) {
    FieldLock lock;
    const auto clockGeneration = NTP::generation();
    const int64_t now = clockGeneration ? getNowMs() : esp_timer_get_time() / 1000;
    advanceSchedule(now, clockGeneration);
    lastSeenMillis = millis();
    seenCount++;
    fingerprint(advertisedDevice);
    if (ignore || hidden) return false;

    if (!adaptivePercentileRSSI)
        adaptivePercentileRSSI = std::make_unique<ReportFilter>(BleFingerprintCollection::rssiWindowMs);
    // Resolving an alias during fingerprint() may have changed the device grid.
    if (adaptivePercentileRSSI->period < 0) advanceSchedule(now, clockGeneration);
    reported = false;
    adaptivePercentileRSSI->capturedMs = now;
    adaptivePercentileRSSI->pendingIsLatest = false;
    raw = advertisedDevice->getRSSI();
    // Applied here, not from the MQTT task: a resize there would free the buffer under this task.
    adaptivePercentileRSSI->setTimeWindow((uint32_t)BleFingerprintCollection::rssiWindowMs);
    // The window holds raw RSSI and the current receiver offset is added on the way out, so
    // changing rx_offset_rssi moves the whole window at once instead of mixing two calibrations
    // until it refills. The raw window still supplies the link variances.
    int8_t offset = BleFingerprintCollection::rxOffsetRssi;
    rssiOffset = offset;
    adaptivePercentileRSSI->addMeasurement(raw);
    rssi = adaptivePercentileRSSI->getFilteredRSSI() + offset;
    rssiVar = adaptivePercentileRSSI->getRSSIVariance();
    dist = rssiToDistance(get1mRssi(), rssi, BleFingerprintCollection::absorption);
    // Raw samples against the reference shifted by the offset: the same distances as
    // normalized samples against the reference.
    distVar = adaptivePercentileRSSI->getDistanceVariance(get1mRssi() - offset, BleFingerprintCollection::absorption);

    if (!added) {
        added = true;
        return true;
    }
    return false;
}

bool BleFingerprint::fill(JsonObject *doc) {
    FieldLock lock;
    return fillSample(doc, sample());
}

BleFingerprint::Sample BleFingerprint::sample() const {
    return {rssi, rssiVar, dist, distVar, sensorReading, static_cast<rssi1m_t>(get1mRssi()), rssiOffset, close};
}

bool BleFingerprint::fillSample(JsonObject *doc, const Sample &value) {
    const auto &[rssi, rssiVar, dist, distVar, sensorReading, refRssi, rssiOffset, close] = value;
    (*doc)["mac"] = getMac();
    (*doc)["id"] = id;
    if (!name.empty()) (*doc)["name"] = name;

    if (refRssi > NO_RSSI) (*doc)["rssi@1m"] = refRssi;
    if (rssi > NO_RSSI && (isnormal(rssi) || rssi == 0)) (*doc)["rssi"] = serialized(toStr(rssi));
    // rssi is corrected by rx_offset_rssi; rawRssi is the same smoothed reading before it.
    if (rssi > NO_RSSI && (isnormal(rssi) || rssi == 0)) (*doc)["rawRssi"] = serialized(toStr(rssi - rssiOffset));
    if (isnormal(rssiVar)) (*doc)["rssiVar"] = serialized(toStr(rssiVar));

    if (isnormal(dist) || dist == 0) (*doc)["distance"] = serialized(toStr(dist));
    if (isnormal(distVar) || distVar == 0) (*doc)["var"] = serialized(toStr(distVar));
    if (close) (*doc)["close"] = true;

    (*doc)["int"] = (millis() - firstSeenMillis) / seenCount;

    if (sensorReading.mv) (*doc)["mV"] = sensorReading.mv;
    if (sensorReading.battery != 0xFF) (*doc)["batt"] = sensorReading.battery;
    if (sensorReading.lowBattery >= 0) (*doc)["lowBatt"] = sensorReading.lowBattery;
    if (isfinite(sensorReading.temp)) (*doc)["temp"] = serialized(toStr(sensorReading.temp));
    if (isfinite(sensorReading.humidity)) (*doc)["rh"] = serialized(toStr(sensorReading.humidity));
#if BLE_AXIS
    if (sensorReading.hasAcceleration) {
        (*doc)["accelX"] = sensorReading.accelX;
        (*doc)["accelY"] = sensorReading.accelY;
        (*doc)["accelZ"] = sensorReading.accelZ;
    }
#endif
    return true;
}

// Called before replacing the live measurement and before polling for publication.
// Keep the latest eligible pre-boundary snapshot while later adverts update the live filter.
void BleFingerprint::advanceSchedule(int64_t now, uint32_t clockGeneration) {
    if (!adaptivePercentileRSSI) return;
    auto &state = *adaptivePercentileRSSI;
    const int p = std::max(0, BleFingerprintCollection::skipMs);
    const int d = std::clamp<int>(BleFingerprintCollection::maxDivisor, 1, 10);
    if (p != state.period || state.divisions != d || state.generation != clockGeneration) {
        const bool sameGrid = p == state.period && state.divisions == d;
        state.cursorMs = sameGrid ? std::max(state.cursorMs, now) : now;
        state.period = p;
        state.divisions = d;
        state.generation = clockGeneration;
        state.capturedMs = -1;
        state.pending = false;
        reported = true;
        return;
    }
    if (now < state.cursorMs) {
        state.capturedMs = -1;
        state.pending = false;
        reported = true;
        return;
    }
    const auto due = ReportSlots::crossed(state.cursorMs, now, state.period, state.divisions, slot * (state.period / 64));
    state.cursorMs = now;
    if (!due.end) return;
    const float threshold = BleFingerprintCollection::skipDistance;
    const bool changedEnough = threshold > 0 && fabsf(dist - lastReported) >= threshold;
    switch (ReportSlots::select(due, state.capturedMs, reported, state.pending && state.pendingRegular, changedEnough)) {
        case ReportSlots::Selection::Keep: return;
        case ReportSlots::Selection::Discard: state.pending = false; return;
        case ReportSlots::Selection::Capture: break;
    }
    state.pendingSample = sample();
    state.pending = state.pendingIsLatest = true;
    state.pendingRegular = due.regular;
#ifdef ESPRESENSE_SLOT_TRACE
    Log.printf("Slot | %s kind=%s due=%lld capture=%lld sync=%lu motion=%.2f\n",
               id.c_str(), due.regular ? "regular" : "early", (long long)due.end,
               (long long)state.capturedMs, (unsigned long)state.generation,
               state.getMotionWeight());
#endif
}

bool BleFingerprint::report(JsonObject *doc) {
    FieldLock lock;
    if (ignore || idType <= ID_TYPE_RAND_MAC || hidden || !adaptivePercentileRSSI) return false;
    auto &state = *adaptivePercentileRSSI;
    const auto clockGeneration = NTP::generation();
    advanceSchedule(clockGeneration ? getNowMs() : esp_timer_get_time() / 1000, clockGeneration);
    if (state.period == 0 && !reported && state.capturedMs >= 0) {
        state.pendingSample = sample();
        state.pending = state.pendingIsLatest = true;
    }
    if (!state.pending) return false;
    if (state.period > 0 && !state.pendingRegular && BleFingerprintCollection::skipDistance <= 0) return false;
    const auto maxDistance = BleFingerprintCollection::maxDistance;
    if (maxDistance > 0 && state.pendingSample.dist > maxDistance && !isNode) return false;
    fillSample(doc, state.pendingSample);
    lastReported = state.pendingSample.dist;
    reported = state.pendingIsLatest;
    state.pending = false;
    return true;
}

bool BleFingerprint::query() {
    if (!allowQuery || isQuerying || enrolling) return false;
    if (rssi < -90) return false;  // Too far away

    auto now = millis();
    if (now - lastSeenMillis > 5) return false;        // Haven't seen lately
    if (now - lastQryMillis < qryDelayMillis) return false;  // Too soon

    isQuerying = true;
    lastQryMillis = now;

    bool success = false;

    Log.printf("%u Query  | %s | %-58s%.1fdBm %lums\n", (unsigned)xPortGetCoreID(), getMac().c_str(), id.c_str(), rssi, now - lastSeenMillis);

    {
        Ble::Client client;
        if (client.connect(address, 5000)) {
            if (allowQuery) {
                if (startsWith(id, "flora:"))
                    success = MiFloraHandler::requestData(client, this);
                else
                    success = NameModelHandler::requestData(client, this);
            }
        }
    }

    if (success) {
        qryAttempts = 0;
        qryDelayMillis = BleFingerprintCollection::requeryMs;
    } else {
        qryAttempts++;
        qryDelayMillis = queryBackoffMs(qryAttempts);
        Log.printf("%u QryErr | %s | %-58s%.1fdBm Try %d, retry after %dms\n", (unsigned)xPortGetCoreID(), getMac().c_str(), id.c_str(), rssi, qryAttempts, qryDelayMillis);
    }
    isQuerying = false;
    return true;
}

bool BleFingerprint::shouldCount() {
    // rssi is normalized already: comparing it with thresholds shifted by rxAdjRssi applied the
    // adjustment twice, so an S3 (+20 by default) needed a raw reading above 0 dBm to be close.
    bool nowClose = nextClose(close, rssi);
    if (nowClose != close) {
        BleFingerprintCollection::Close(this, nowClose);
        close = nowClose;
    }

    bool prevCounting = counting;
    if (ignore || !countable)
        counting = false;
    else if (getMsSinceLastSeen() > BleFingerprintCollection::countMs)
        counting = false;
    else if (counting && dist > BleFingerprintCollection::countExit)
        counting = false;
    else if (!counting && dist <= BleFingerprintCollection::countEnter)
        counting = true;

    if (prevCounting != counting) BleFingerprintCollection::Count(this, counting);
    return counting;
}

void BleFingerprint::expire() { lastSeenMillis = 0; }
