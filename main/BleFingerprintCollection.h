#pragma once
#include <ArduinoJson.h>

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "BleFingerprint.h"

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

// What BleFingerprint::setId() needs from a DeviceConfig, copied into fixed buffers so the
// lookup allocates nothing on the BLE host task. Config() refuses an alias longer than an id
// can be, so the alias always fits; the name is cut to the buffer.
struct DeviceConfigHit {
    rssi1m_t calRssi = NO_RSSI;
    uint8_t aliasLen = 0, nameLen = 0;
    char alias[FINGERPRINT_ID_MAX];
    char name[FINGERPRINT_TEXT_SIZE];
};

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
bool Config(std::string &id, std::string &json);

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
// Allocation-free lookups for setId(): the config whose id is `id`, and whether the config with
// that id (or else that alias) allows connecting. Both return false if there is none.
bool LookupDeviceConfig(std::string_view id, DeviceConfigHit &hit);
bool LookupAllowConnect(std::string_view id, bool &allowConnect);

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
extern std::vector<DeviceConfig> deviceConfigs;
extern std::vector<uint8_t *> irks;
}  // namespace BleFingerprintCollection
