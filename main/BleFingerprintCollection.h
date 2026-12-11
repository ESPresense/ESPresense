#pragma once
#include <ArduinoJson.h>

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "BleFingerprint.h"
#include "IrkTable.h"
#include "defaults.h"

#define ONE_EURO_FCMIN 1e-1f
#define ONE_EURO_BETA 1e-3f
#define ONE_EURO_DCUTOFF 5e-3f

#ifndef ALLOW_BLE_CONTROLLER_RESTART_AFTER_SECS
#define ALLOW_BLE_CONTROLLER_RESTART_AFTER_SECS 1800
#endif

struct DeviceConfig {
    std::string id;
    std::string alias;
    std::string name;
    rssi1m_t calRssi = NO_RSSI;
    bool allowConnect = false;
};

namespace BleFingerprintCollection {

typedef std::function<void(bool)> TCallbackBool;
typedef std::function<void(BleFingerprint *)> TCallbackFingerprint;

struct FingerprintLease {
    BleFingerprint *fingerprint = nullptr;
    size_t slot = static_cast<size_t>(-1);

    FingerprintLease() = default;
    FingerprintLease(BleFingerprint *fingerprint, size_t slot) : fingerprint(fingerprint), slot(slot) {}

    explicit operator bool() const { return fingerprint != nullptr; }
};

void Setup();
void ConnectToWifi(bool updating);
bool Command(std::string &command, std::string &pay);
// A retained device config: id from the topic, json the payload (empty deletes it).
bool Config(std::string_view id, std::string_view json);

void Close(BleFingerprint *f, bool close);
void Count(BleFingerprint *f, bool counting);
void Seen(const Ble::Advert *advertisedDevice);
FingerprintLease GetFingerprint(const Ble::Advert *advertisedDevice);
void CleanupOldFingerprints();
FingerprintLease AcquireNext(size_t &cursor, bool cleanup = true);
void Release(FingerprintLease &lease);
size_t Size(bool cleanup = true);
bool FindDeviceConfig(const std::string &id, DeviceConfig &config);
bool FindDeviceConfigByAlias(const std::string &alias, DeviceConfig &config);
// Copies every stored config (packed, as DeviceConfigStore holds them) into dst, which takes
// DEVICE_CONFIG_BYTES, in one step under the lock; returns the bytes copied, count set. Read it
// back with a DeviceConfigStore(dst, used, count) view, so a listing is one consistent snapshot.
size_t CopyDeviceConfigs(uint8_t *dst, size_t dstSize, uint16_t &count);

extern TCallbackBool onSeen;
extern TCallbackFingerprint onAdd;
extern TCallbackFingerprint onDel;
extern TCallbackFingerprint onClose;
extern TCallbackFingerprint onLeft;
extern TCallbackFingerprint onCountAdd;
extern TCallbackFingerprint onCountDel;

extern std::string include, exclude, query, knownMacs, knownIrks, countIds;
extern float skipDistance, maxDistance, absorption, countEnter, countExit;
extern int8_t rxRefRssi, rxOffsetRssi, txRefRssi, maxDivisor;
extern int forgetMs, skipMs, rssiWindowMs, countMs, requeryMs, maxFingerprints;
extern IrkTable<MAX_IRKS> irks;
}  // namespace BleFingerprintCollection
