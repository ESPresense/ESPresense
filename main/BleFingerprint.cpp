#include "BleFingerprint.h"

#include "esp_crc.h"

#include <math.h>
#include <stdint.h>

#include <algorithm>
#include <cstdarg>

#include "BleFingerprintCollection.h"
#include "BleUuids.h"
#include "BleSensorParser.h"
#include "DropCounter.h"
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

namespace {

DropCounter idTooLong("id too long for a fingerprint, not set");
DropCounter noFilter("no memory for an RSSI filter, advert skipped");

// A candidate id, built on the stack. Anything that would overflow FINGERPRINT_ID_MAX marks it
// overflowed instead of cutting it, and setIdFrom() then refuses it.
class IdBuf {
   public:
    IdBuf &add(std::string_view v) {
        if (v.size() > FINGERPRINT_ID_MAX - n) {
            over = true;
            return *this;
        }
        memcpy(s + n, v.data(), v.size());
        n += v.size();
        return *this;
    }

    IdBuf &addf(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
        va_list args;
        va_start(args, fmt);
        int w = vsnprintf(s + n, sizeof(s) - n, fmt, args);  /* Flawfinder: ignore */
        va_end(args);
        if (w < 0 || (size_t)w > FINGERPRINT_ID_MAX - n)
            over = true;
        else
            n += w;
        return *this;
    }

    IdBuf &addUuid(const ble_uuid_any_t &u) {
        char buf[BLE_UUID_STR_LEN];
        return add(Ble::uuidStr(u, buf));
    }

    IdBuf &addKebab(std::string_view text) {
        size_t need = kebabifyInto(text, s + n, FINGERPRINT_ID_MAX - n);
        if (need > FINGERPRINT_ID_MAX - n)
            over = true;
        else
            n += need;
        return *this;
    }

    IdBuf &addHex(const uint8_t *d, size_t len) {
        static constexpr char hex[] = "0123456789abcdef";
        if (len * 2 > FINGERPRINT_ID_MAX - n) {
            over = true;
            return *this;
        }
        for (size_t i = 0; i < len; i++) {
            s[n++] = hex[d[i] >> 4];
            s[n++] = hex[d[i] & 0x0f];
        }
        return *this;
    }

    bool overflowed() const { return over; }
    size_t size() const { return n; }
    std::string_view view() const { return {s, n}; }

   private:
    char s[FINGERPRINT_ID_MAX + 1];  // +1: vsnprintf always writes a NUL
    size_t n = 0;
    bool over = false;
};

bool setIdFrom(BleFingerprint &f, const IdBuf &b, short type, std::string_view name = {}) {
    if (b.overflowed()) {
        idTooLong.hit();
        return false;
    }
    return f.setId(b.view(), type, name);
}

#ifdef VERBOSE
// Hex of up to 31 advert bytes for the verbose log, on the stack.
struct HexText {
    char s[2 * 31 + 1];
    HexText(std::string_view d) {
        static constexpr char hex[] = "0123456789abcdef";
        size_t n = d.size() < 31 ? d.size() : 31;
        for (size_t i = 0; i < n; i++) {
            s[2 * i] = hex[(uint8_t)d[i] >> 4];
            s[2 * i + 1] = hex[(uint8_t)d[i] & 0x0f];
        }
        s[2 * n] = 0;
    }
};
#endif

}  // namespace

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

// The longest prefix of s[0..len) within max bytes that doesn't end part-way through a UTF-8
// character, so a cut name still goes out as valid JSON text.
static size_t utf8Fit(const char *s, size_t len, size_t max) {
    if (len <= max) return len;
    size_t n = max;
    while (n > 0 && (static_cast<uint8_t>(s[n]) & 0xC0) == 0x80) n--;  // s[n] continues a character
    return n;
}

void BleFingerprint::storeName(std::string_view newName) {
    nameLen = utf8Fit(newName.data(), newName.size(), FINGERPRINT_TEXT_SIZE - idLen);
    memmove(text + idLen, newName.data(), nameLen);
}

void BleFingerprint::storeId(std::string_view newId) {
    // The name moves to sit after the new id, cut to what is left. memmove: it overlaps itself.
    size_t keep = utf8Fit(text + idLen, nameLen, FINGERPRINT_TEXT_SIZE - newId.size());
    memmove(text + newId.size(), text + idLen, keep);
    memcpy(text, newId.data(), newId.size());
    idLen = newId.size();
    nameLen = keep;
}

void BleFingerprint::setInitial(const BleFingerprint &other) {
    rssi = other.rssi;
    rssiOffset = other.rssiOffset;
    rssiVar = other.rssiVar;
    dist = other.dist;
    distVar = other.distVar;
    raw = other.raw;
    // tryNew: on a full heap this fingerprint starts with no filter and seen() builds a fresh one.
    if (other.adaptivePercentileRSSI)
        adaptivePercentileRSSI = tryNew<AdaptivePercentileRSSI>(*other.adaptivePercentileRSSI);
    else
        adaptivePercentileRSSI.reset();
}

bool BleFingerprint::shouldHide(std::string_view s) {
    if (BleFingerprintCollection::include.length() > 0 && !prefixExists(BleFingerprintCollection::include, s)) return true;
    return (BleFingerprintCollection::exclude.length() > 0 && prefixExists(BleFingerprintCollection::exclude, s));
}

bool BleFingerprint::setId(std::string_view newId, short newIdType, std::string_view newName) {
    FieldLock lock;  // recursive: the alias path re-enters
    if (!acceptsIdType(newIdType)) return false;
    if (newId.size() > FINGERPRINT_ID_MAX) {
        idTooLong.hit();
        return false;
    }
    return applyId(newId, newIdType, newName);
}

// The accepted half of setId(), apart so the common rejection above doesn't carry this frame's
// buffers on the BLE host task's stack.
__attribute__((noinline)) bool BleFingerprint::applyId(std::string_view newId, short newIdType, std::string_view newName) {
    ignore = newIdType < 0;
    idType = newIdType;

    // The name is stored after the id below: they share the buffer, so storing it first would
    // cut it to the room the old id left.
    std::string_view pendingName;
    bool renamed = false;
    BleFingerprintCollection::DeviceConfigHit dc;
    if (BleFingerprintCollection::LookupDeviceConfig(newId, dc)) {
        if (dc.calRssi != NO_RSSI)
            calRssi = dc.calRssi;
        if (dc.aliasLen)
            return setId(std::string_view(dc.alias, dc.aliasLen), ID_TYPE_ALIAS, std::string_view(dc.name, dc.nameLen));
        if (dc.nameLen) {
            pendingName = std::string_view(dc.name, dc.nameLen);
            renamed = true;
        }
    } else if (!newName.empty() && nameView() != newName) {
        pendingName = newName;
        renamed = true;
    }

    // Compute new allowQuery based on final newId (after alias recursion)
    {
        bool baseAllow = !ignore;
        bool newQuery = false;
        if (baseAllow) {
            bool allowConnect = false;
            if (BleFingerprintCollection::LookupAllowConnect(newId, allowConnect) && allowConnect) {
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

    if (idView() != newId) {
        bool newHidden = shouldHide(newId);
        countable = !ignore && !hidden && !BleFingerprintCollection::countIds.empty() && prefixExists(BleFingerprintCollection::countIds, newId);
        hidden = newHidden;
        added = false;
        storeId(newId);
        auto timeSlot = calculateTimeSlot();
        uint64_t baseInterval = (uint64_t)BleFingerprintCollection::skipMs;
        uint64_t offset_ms = ((uint64_t)timeSlot * (baseInterval / MAX_TIME_SLOTS));
        uint64_t now_ms = getNowMs();
        uint64_t current_interval_start = baseInterval ? (now_ms / baseInterval) * baseInterval : now_ms;
        nextReportMs = current_interval_start + offset_ms;
        isNode = newId.substr(0, 5) == "node:";
    }
    if (renamed) storeName(pendingName);

    return true;
}

void BleFingerprint::getMac(char (&out)[13]) const {
    const auto *nativeAddress = address.val;
    snprintf(out, sizeof(out), "%02x%02x%02x%02x%02x%02x", nativeAddress[5], nativeAddress[4], nativeAddress[3], nativeAddress[2], nativeAddress[1], nativeAddress[0]);  /* Flawfinder: ignore */
}

const std::string BleFingerprint::getMac() const {
    char mac[13];
    getMac(mac);
    return std::string(mac, 12);
}

// "<prefix><mac>", formatted only if setId() would take the type.
void BleFingerprint::setIdWithMac(const char *prefix, short newIdType) {
    if (!acceptsIdType(newIdType)) return;
    char mac[13];
    getMac(mac);
    IdBuf b;
    setIdFrom(*this, b.add(prefix).add(std::string_view(mac, 12)), newIdType);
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
    if (advertisedDevice->haveName() && acceptsIdType(ID_TYPE_NAME)) {
        const std::string_view name = advertisedDevice->getNameView();
        if (!name.empty()) {
            IdBuf b;
            setIdFrom(*this, b.add("name:").addKebab(name), ID_TYPE_NAME, name);
        }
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
    char macBuf[13];
    getMac(macBuf);
    const std::string_view mac(macBuf, 12);
    if (!BleFingerprintCollection::knownMacs.empty() && prefixExists(BleFingerprintCollection::knownMacs, mac))
        setIdWithMac("known:", ID_TYPE_KNOWN_MAC);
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
                        IdBuf b;
                        setIdFrom(*this, b.add("irk:").addHex(*it, 16), ID_TYPE_KNOWN_IRK);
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
        char uuidBuf[BLE_UUID_STR_LEN];
        Log.printf("Verbose | %s | %-58s%.1fdBm AD: %s\n", getMac().c_str(), getId().c_str(), rssi, Ble::uuidStr(uuid, uuidBuf));
#endif
        if (Ble::uuidEq(uuid, tileUUID)) {
            asRssi = BleFingerprintCollection::rxRefRssi + TILE_TX;
            setIdWithMac("tile:", ID_TYPE_TILE);
            return;
        } else if (Ble::uuidEq(uuid, sonosUUID)) {
            asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setIdWithMac("sonos:", ID_TYPE_SONOS);
            return;
        } else if (Ble::uuidEq(uuid, oneKeyUUID)) {
            // Its iBeacon frame (UUID not tag-specific, rssi@1m bogus -120 dBm) is ignored; key by MAC and use the default 1 m reference.
            bcnRssi = NO_RSSI;
            setIdWithMac("onekey:", ID_TYPE_ONEKEY);
            return;
        } else if (Ble::uuidEq(uuid, itagUUID)) {
            asRssi = BleFingerprintCollection::rxRefRssi + (haveTxPower ? txPower : ITAG_TX);
            setIdWithMac("itag:", ID_TYPE_ITAG);
            return;
        } else if (Ble::uuidEq(uuid, trackrUUID)) {
            asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setIdWithMac("trackr:", ID_TYPE_TRACKR);
            return;
        } else if (Ble::uuidEq(uuid, tractiveUUID)) {
            asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setIdWithMac("tractive:", ID_TYPE_TRACTIVE);
            return;
        } else if (Ble::uuidEq(uuid, vanmoofUUID)) {
            asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setIdWithMac("vanmoof:", ID_TYPE_VANMOOF);
            return;
        } else if (Ble::uuidEq(uuid, meaterService)) {
            asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setIdWithMac("meater:", ID_TYPE_MEATER);
            return;
        } else if (Ble::uuidEq(uuid, nutUUID)) {
            asRssi = BleFingerprintCollection::rxRefRssi + (haveTxPower ? txPower : NUT_TX);
            setIdWithMac("nut:", ID_TYPE_NUT);
            return;
        } else if (Ble::uuidEq(uuid, miFloraUUID)) {
            asRssi = BleFingerprintCollection::rxRefRssi + (haveTxPower ? txPower : FLORA_TX);
            setIdWithMac("flora:", ID_TYPE_FLORA);
            return;
        } else if (Ble::uuidEq(uuid, dexaUUID)) {
            asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setIdWithMac("dexa:", ID_TYPE_DEXA);
            return;
        }
    }

    asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
    if (!acceptsIdType(ID_TYPE_AD)) return;
    IdBuf fingerprint;
    fingerprint.add("ad:");
    for (size_t i = 0; i < serviceAdvCount; i++)
        fingerprint.addUuid(advertisedDevice->getServiceUUID(i));
    if (haveTxPower) fingerprint.addf("%d", -txPower);
    setIdFrom(*this, fingerprint, ID_TYPE_AD);
}

void BleFingerprint::fingerprintServiceData(const Ble::Advert *advertisedDevice, size_t serviceDataCount, bool haveTxPower, int8_t txPower) {
    asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
    // A positive type only rises within an advert, so one refused now is refused at the end too.
    const bool wantSd = acceptsIdType(ID_TYPE_SD);
    IdBuf fingerprint;
    fingerprint.add("sd:");
    for (size_t i = 0; i < serviceDataCount; i++) {
        auto uuid = advertisedDevice->getServiceDataUUID(i);
        const std::string_view strServiceData = advertisedDevice->getServiceDataView(i);
#ifdef VERBOSE
        char uuidBuf[BLE_UUID_STR_LEN];
        Log.printf("Verbose | %s | %-58s%.1fdBm SD: %s/%s\n", getMac().c_str(), getId().c_str(), rssi, Ble::uuidStr(uuid, uuidBuf), HexText(strServiceData).s);
#endif
        BleSensorReading reading;
        const bool decoded = uuid.u.type == BLE_UUID_TYPE_16 &&
                             parseBleSensorServiceData(uuid.u16.value, (const uint8_t *)strServiceData.data(), strServiceData.size(), reading);
        if (decoded) applySensorReading(reading);  // telemetry only; identity is decided below
        if (decoded && (uuid.u16.value == 0xfcd2 || uuid.u16.value == 0x181c)) {  // plaintext BTHome
            setIdWithMac("bthome:", ID_TYPE_BTHOME);
        } else if (Ble::uuidEq(uuid, exposureUUID)) {  // found COVID-19 exposure tracker
            bcnRssi = BleFingerprintCollection::rxRefRssi + EXPOSURE_TX;
            if (acceptsIdType(ID_TYPE_EXPOSURE)) {
                IdBuf b;
                setIdFrom(*this, b.addf("exp:%u", (unsigned)strServiceData.length()), ID_TYPE_EXPOSURE);
            }
        } else if (Ble::uuidEq(uuid, smartTagUUID)) {  // found Samsung smart tag
            asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            if (acceptsIdType(ID_TYPE_SMARTTAG)) {
                IdBuf b;
                setIdFrom(*this, b.addf("smarttag:%u", (unsigned)strServiceData.length()), ID_TYPE_SMARTTAG);
            }
        } else if (Ble::uuidEq(uuid, miThermUUID)) {
            asRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            if (strServiceData.length() == 15) {  // custom format
                auto serviceData = strServiceData.data();
                int16_t t;
                uint16_t h, v;
                memcpy(&t, serviceData + 6, 2);
                memcpy(&h, serviceData + 8, 2);
                memcpy(&v, serviceData + 10, 2);
                sensorReading.temp = float(t) / 100.0f;
                sensorReading.humidity = float(h) / 100.0f;
                sensorReading.mv = v;
                sensorReading.battery = serviceData[12];
                setIdWithMac("miTherm:", ID_TYPE_MITHERM);
            } else if (strServiceData.length() == 13) {  // format atc1441
                auto serviceData = strServiceData.data();
                int16_t x = (serviceData[6] << 8) | (uint8_t)serviceData[7];
                sensorReading.temp = float(x) / 10.0f;
                sensorReading.humidity = (uint8_t)serviceData[8];
                sensorReading.mv = x = ((uint8_t)serviceData[10] << 8) | (uint8_t)serviceData[11];
                sensorReading.battery = serviceData[9];
                setIdWithMac("miTherm:", ID_TYPE_MITHERM);
            }
        } else if (decoded && Ble::uuidEq(uuid, eddystoneUUID)) {  // KKM sensor/System frame
            setIdWithMac("ksensor:", ID_TYPE_KSENSOR);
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
                // d[6] twice is how these ids have always read; changing it would rename every Eddystone.
                if (acceptsIdType(ID_TYPE_EBEACON)) {
                    IdBuf b;
                    setIdFrom(*this, b.addf("eddy:%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x-%02x%02x%02x%02x%02x%02x",
                                            d[2], d[3], d[4], d[5], d[6], d[6], d[7], d[8], d[9], d[10], d[11], d[12], d[13], d[14], d[15], d[16], d[17]),
                              ID_TYPE_EBEACON);
                }
            }
        } else if (wantSd) {
            fingerprint.addUuid(uuid);
        }
    }
    if (wantSd && fingerprint.size() > 3) {
        if (haveTxPower) fingerprint.addf("%d", -txPower);
        setIdFrom(*this, fingerprint, ID_TYPE_SD);
    }
}

// Beacon payload (iBeacon and AltBeacon share the layout after the 4-byte prefix):
// [4..19] uuid big-endian, [20..21] major, [22..23] minor, [24] rssi@1m.
// "<prefix><uuid>-<major>-<minor>", at most 58 characters.
static IdBuf &addBeacon(IdBuf &b, const char *prefix, const uint8_t *d) {
    unsigned major = (d[20] << 8) | d[21], minor = (d[22] << 8) | d[23];
    return b.addf("%s%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x-%u-%u", prefix,
                  d[4], d[5], d[6], d[7], d[8], d[9], d[10], d[11], d[12], d[13], d[14], d[15], d[16], d[17], d[18], d[19], major, minor);
}

void BleFingerprint::fingerprintManufactureData(const Ble::Advert *advertisedDevice, bool haveTxPower, int8_t txPower) {
    const std::string_view strManufacturerData = advertisedDevice->getManufacturerDataView();
#ifdef VERBOSE
    Log.printf("Verbose | %s | %-58s%.1fdBm MD: %s\n", getMac().c_str(), getId().c_str(), rssi, HexText(strManufacturerData).s);
#endif
    if (strManufacturerData.length() >= 2) {
        const auto *d = (const uint8_t *)strManufacturerData.data();
        // The company id; "%04x" of it is the text "%02x%02x" of d[1], d[0] gave.
        const unsigned manuf = (d[1] << 8) | d[0];
        BleSensorReading reading;
        const bool decoded = parseBleSensorManufacturerData(d, strManufacturerData.size(), reading);
        if (decoded) applySensorReading(reading);  // telemetry only; identity is decided below

        if (manuf == 0x004c)  // Apple
        {
            if (strManufacturerData.length() == 25 && d[2] == 0x02 && d[3] == 0x15 && idType == ID_TYPE_ONEKEY) {
                bcnRssi = NO_RSSI;  // ONE-KEY tag: ignore its iBeacon identity and bogus rssi@1m (see service UUID branch)
            } else if (strManufacturerData.length() == 25 && d[2] == 0x02 && d[3] == 0x15) {
                bcnRssi = (int8_t)d[24];
                const short type = bcnRssi != 3 ? ID_TYPE_IBEACON : ID_TYPE_ECHO_LOST;
                IdBuf b;
                if (acceptsIdType(type) && setIdFrom(*this, addBeacon(b, "iBeacon:", d), type) && bcnRssi != 3) {
                    bcnCrc = esp_crc16_le(0, d + 4, 16);
                    hasBcnUuid = true;
                }
            } else if (strManufacturerData.length() >= 4 && d[2] == 0x10) {
                if (acceptsIdType(ID_TYPE_APPLE_NEARBY)) {
                    IdBuf pid;
                    pid.addf("apple:%02x%02x:%u", d[2], d[3], (unsigned)strManufacturerData.length());
                    if (haveTxPower) pid.addf("%d", -txPower);
                    setIdFrom(*this, pid, ID_TYPE_APPLE_NEARBY);
                }
                mdRssi = BleFingerprintCollection::rxRefRssi + APPLE_TX;
            } else if (strManufacturerData.length() >= 4 && d[2] == 0x12 && strManufacturerData.length() == 29) {
                if (acceptsIdType(ID_TYPE_FINDMY)) setId("apple:findmy", ID_TYPE_FINDMY);
                mdRssi = BleFingerprintCollection::rxRefRssi + APPLE_TX;
            } else if (strManufacturerData.length() >= 4) {
                if (acceptsIdType(ID_TYPE_MISC_APPLE)) {
                    IdBuf pid;
                    pid.addf("apple:%02x%02x:%u", d[2], d[3], (unsigned)strManufacturerData.length());
                    if (haveTxPower) pid.addf("%d", -txPower);
                    setIdFrom(*this, pid, ID_TYPE_MISC_APPLE);
                }
                mdRssi = BleFingerprintCollection::rxRefRssi + APPLE_TX;
            }
        } else if (manuf == 0x05a7)  // Sonos
        {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setIdWithMac("sonos:", ID_TYPE_SONOS);
        } else if (manuf == 0x0087)  // Garmin
        {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setIdWithMac("garmin:", ID_TYPE_GARMIN);
        } else if (manuf == 0x094f)  // MikroTik tags (TG-BT5) in their native format
        {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setIdWithMac("mikrotik:", ID_TYPE_MIKROTIK);
        } else if (decoded && manuf == 0x0a53)  // KKM KSensor v2
        {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setIdWithMac("ksensor:", ID_TYPE_KSENSOR);
        } else if (manuf == 0x4d4b)  // iTrack
        {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setIdWithMac("iTrack:", ID_TYPE_ITRACK);
        } else if (manuf == 0x0157)  // Mi-fit
        {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setIdWithMac("mifit:", ID_TYPE_MIFIT);
        } else if (manuf == 0x0006 && strManufacturerData.length() == 29)  // microsoft
        {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            if (acceptsIdType(ID_TYPE_MSFT)) {
                IdBuf b;
                setIdFrom(*this, b.addf("msft:cdp:%02x%02x", d[3], d[5]), ID_TYPE_MSFT);
            }
        } else if (manuf == 0x0075)  // samsung
        {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            setIdWithMac("samsung:", ID_TYPE_MISC);
        } else if (manuf == 0xbeac && strManufacturerData.length() == 26) {
            if (acceptsIdType(ID_TYPE_ABEACON)) {
                IdBuf b;
                setIdFrom(*this, addBeacon(b, "altBeacon:", d), ID_TYPE_ABEACON);
            }
            bcnRssi = (int8_t)d[24];
        } else if (manuf != 0x0000) {
            mdRssi = haveTxPower ? BleFingerprintCollection::rxRefRssi + txPower : NO_RSSI;
            if (acceptsIdType(ID_TYPE_MD)) {
                IdBuf fingerprint;
                fingerprint.addf("md:%04x:%u", manuf, (unsigned)strManufacturerData.length());
                if (haveTxPower) fingerprint.addf("%d", -txPower);
                setIdFrom(*this, fingerprint, ID_TYPE_MD);
            }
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
    lastSeenMillis = millis();
    reported = false;
    seenCount++;
    fingerprint(advertisedDevice);
    if (ignore || hidden) return false;

    raw = advertisedDevice->getRSSI();
    if (!adaptivePercentileRSSI) {
        // The one allocation a fingerprint still makes, once, on its first visible advert.
        // tryNew, not new(std::nothrow), which aborts with exceptions off: out of memory skips
        // this advert (and retries on the next) instead of aborting.
        adaptivePercentileRSSI = tryNew<AdaptivePercentileRSSI>((uint32_t)BleFingerprintCollection::rssiWindowMs);
        if (!adaptivePercentileRSSI) {
            noFilter.hit();
            return false;
        }
    }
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
    char mac[13];
    getMac(mac);
    (*doc)["mac"] = std::string_view(mac, 12);  // a string_view is copied into the doc, like a std::string
    (*doc)["id"] = idView();
    if (nameLen) (*doc)["name"] = nameView();

    auto refRssi = get1mRssi();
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

uint8_t BleFingerprint::calculateTimeSlot() {
    FieldLock lock;
    if (!idLen) return 0;
    uint32_t hash = 5381;  // djb2
    for (size_t i = 0; i < idLen; i++)
        hash = ((hash << 5) + hash) + text[i];
    return hash % MAX_TIME_SLOTS;
}

bool BleFingerprint::report(JsonObject *doc) {
    if (ignore || idType <= ID_TYPE_RAND_MAC || hidden) return false;
    if (reported) return false;

    auto maxDistance = BleFingerprintCollection::maxDistance;
    if (maxDistance > 0 && dist > maxDistance && !isNode)
        return false;

    uint64_t now_ms = getNowMs();

    if (now_ms < nextReportMs) {
        auto movement = fabsf(dist - lastReported);
        auto skipDistance = BleFingerprintCollection::skipDistance;
        if (skipDistance <= 0.0f || movement < skipDistance) return false;

        int64_t rounded_log2 = log2f(roundf(powf(2.0f, movement / skipDistance)));
        uint64_t earlyReportMs = (uint64_t)BleFingerprintCollection::skipMs / std::max((int64_t)2, std::min((int64_t)BleFingerprintCollection::maxDivisor, (int64_t)BleFingerprintCollection::maxDivisor - rounded_log2));
        if (now_ms < nextReportMs - earlyReportMs)
            return false;

        lastReported = dist;
    }

    if (!fill(doc)) return false;
    auto skipMs = (uint64_t)BleFingerprintCollection::skipMs;
    nextReportMs = skipMs ? now_ms - (now_ms % skipMs) + calculateTimeSlot() * (skipMs / MAX_TIME_SLOTS) : now_ms;
    if (nextReportMs <= now_ms) nextReportMs += skipMs;
    lastReported = dist;
    reported = true;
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

    const auto idText = getId();
    Log.printf("%u Query  | %s | %-58s%.1fdBm %lums\n", (unsigned)xPortGetCoreID(), getMac().c_str(), idText.c_str(), rssi, now - lastSeenMillis);

    {
        Ble::Client client;
        if (client.connect(address, 5000)) {
            if (allowQuery) {
                // The id again, not idText: a config can change it during the connect wait.
                if (getId().view().substr(0, 6) == "flora:")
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
        Log.printf("%u QryErr | %s | %-58s%.1fdBm Try %d, retry after %dms\n", (unsigned)xPortGetCoreID(), getMac().c_str(), idText.c_str(), rssi, qryAttempts, qryDelayMillis);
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
