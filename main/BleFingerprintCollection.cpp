#include "BleFingerprintCollection.h"

#include "DeviceConfigJson.h"
#include "DeviceConfigStore.h"
#include "IBeacon.h"

#include <algorithm>
#include <cctype>
#include <new>

#include "Logger.h"
#include "Settings.h"
#include "defaults.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mqtt.h"
#include "string_utils.h"
#include "util.h"

namespace BleFingerprintCollection {
namespace {

struct FingerprintSlot {
    BleFingerprint *fingerprint = nullptr;
    uint16_t refs = 0;
};

std::vector<FingerprintSlot> fingerprints;
size_t activeFingerprints = 0;

// Fingerprints detached from their slot, owned here until FingerprintLock's
// destructor notifies and frees them outside the mutex.
std::vector<BleFingerprint *> dying;

void removeSlot(size_t index, bool notify = true) {
    auto &slot = fingerprints[index];
    if (slot.fingerprint == nullptr || slot.refs != 0)
        return;

    auto *doomed = slot.fingerprint;
    slot.fingerprint = nullptr;
    if (activeFingerprints > 0)
        --activeFingerprints;

    if (notify && onDel)
        dying.push_back(doomed);
    else
        delete doomed;
}

size_t findEmptySlot() {
    for (size_t i = 0; i < fingerprints.size(); ++i)
        if (fingerprints[i].fingerprint == nullptr)
            return i;
    return static_cast<size_t>(-1);
}

size_t findEvictionSlot() {
    size_t candidate = static_cast<size_t>(-1);
    unsigned long oldestAge = 0;

    for (size_t i = 0; i < fingerprints.size(); ++i) {
        auto &slot = fingerprints[i];
        if (slot.fingerprint == nullptr || slot.refs != 0)
            continue;

        auto age = slot.fingerprint->getMsSinceLastSeen();
        if (candidate == static_cast<size_t>(-1) || age > oldestAge) {
            candidate = i;
            oldestAge = age;
        }
    }

    return candidate;
}

size_t findAvailableSlot() {
    auto empty = findEmptySlot();
    if (empty != static_cast<size_t>(-1))
        return empty;

    auto eviction = findEvictionSlot();
    if (eviction == static_cast<size_t>(-1))
        return eviction;

    removeSlot(eviction);
    return eviction;
}

void configureSlots(size_t capacity) {
    if (!fingerprints.empty() && fingerprints.size() != capacity) {
        log_w("Ignoring runtime max_fingerprints change from %u to %u; restart required",
              static_cast<unsigned>(fingerprints.size()), static_cast<unsigned>(capacity));
        return;
    }

    if (fingerprints.empty())
        fingerprints.resize(capacity);
}

FingerprintLease acquireSlot(size_t index) {
    auto &slot = fingerprints[index];
    if (slot.fingerprint == nullptr)
        return {};

    ++slot.refs;
    return {slot.fingerprint, index};
}

// One fingerprint per MAC, except that an iBeacon advert only matches a fingerprint whose locked
// UUID agrees (or that has not locked one yet). A different UUID from the same MAC gets its own
// fingerprint, so the id lock in setId never has to move.
// ponytail: no per-MAC cap; max_fingerprints bounds it. Add one if a beacon cycling many UUIDs shows up.
FingerprintLease findByAddress(const Ble::Advert *advertisedDevice) {
    const auto &mac = advertisedDevice->getAddress();
    IBeaconPick pick{false, 0};
    pick.isBeacon = advertisedDevice->getIBeaconCrc(pick.crc);
    for (size_t i = fingerprints.size(); i-- > 0;) {
        auto *f = fingerprints[i].fingerprint;
        if (f == nullptr || !Ble::addrEq(f->getAddress(), mac)) continue;
        if (pick.consider(i, f->hasIBeacon(), f->iBeaconCrc())) break;
    }
    return pick.result() == IBeaconPick::none ? FingerprintLease{} : acquireSlot(pick.result());
}

BleFingerprint *findById(const std::string &id) {
    for (auto &slot : fingerprints)
        if (slot.fingerprint != nullptr && slot.fingerprint->getId() == id)
            return slot.fingerprint;
    return nullptr;
}

}  // namespace

// Public (externed)
std::string include{DEFAULT_INCLUDE},
       exclude{DEFAULT_EXCLUDE},
       query{DEFAULT_QUERY},
       knownMacs{DEFAULT_KNOWN_MACS},
       knownIrks{DEFAULT_KNOWN_IRKS},
       countIds{DEFAULT_COUNT_IDS};
float skipDistance = DEFAULT_SKIP_DISTANCE,
      maxDistance = DEFAULT_MAX_DISTANCE,
      absorption = DEFAULT_ABSORPTION,
      countEnter = DEFAULT_COUNT_ENTER,
      countExit = DEFAULT_COUNT_EXIT;
int8_t rxRefRssi = DEFAULT_RX_REF_RSSI,
       rxOffsetRssi = DEFAULT_RX_OFFSET_RSSI,
       txRefRssi = DEFAULT_TX_REF_RSSI,
       maxDivisor = DEFAULT_MAX_DIVISOR;
int forgetMs = DEFAULT_FORGET_MS,
    skipMs = DEFAULT_SKIP_MS,
    rssiWindowMs = DEFAULT_RSSI_WINDOW_MS,
    countMs = DEFAULT_COUNT_MS,
    requeryMs = DEFAULT_REQUERY_MS,
    maxFingerprints = DEFAULT_MAX_FINGERPRINTS;
IrkTable<MAX_IRKS> irks;
TCallbackBool onSeen = nullptr;
TCallbackFingerprint onAdd = nullptr;
TCallbackFingerprint onDel = nullptr;
TCallbackFingerprint onClose = nullptr;
TCallbackFingerprint onLeft = nullptr;
TCallbackFingerprint onCountAdd = nullptr;
TCallbackFingerprint onCountDel = nullptr;

// Private
const TickType_t MAX_WAIT = pdMS_TO_TICKS(100);

unsigned long lastCleanup = 0;
SemaphoreHandle_t fingerprintMutex;
SemaphoreHandle_t deviceConfigMutex;

// Guarded by deviceConfigMutex. Written on the MQTT task, read on the BLE host and httpd tasks.
alignas(4) uint8_t deviceConfigBytes[DEVICE_CONFIG_BYTES];
DeviceConfigStore deviceConfigs(deviceConfigBytes, sizeof(deviceConfigBytes));
bool configsFullLogged = false;
bool irksFullLogged = false;

// Holds fingerprintMutex for the scope, then runs the deferred onDel callbacks
// *after* releasing it. onDel logs to serial and TCP, which blocks for
// milliseconds per line — doing that under the lock starved the other task's
// MAX_WAIT acquire and dropped BLE advertisements.
struct FingerprintLock {
    const bool ok;

    explicit FingerprintLock(TickType_t wait = MAX_WAIT) : ok(xSemaphoreTake(fingerprintMutex, wait) == pdTRUE) {}

    ~FingerprintLock() {
        if (!ok) return;

        std::vector<BleFingerprint *> doomed;
        doomed.swap(dying);  // hand off while we still hold the lock
        xSemaphoreGive(fingerprintMutex);

        for (auto *f : doomed) {
            if (onDel) onDel(f);
            delete f;
        }
    }

    FingerprintLock(const FingerprintLock &) = delete;
    FingerprintLock &operator=(const FingerprintLock &) = delete;

    explicit operator bool() const { return ok; }
};

void Setup() {
    BleFingerprint::InitLocks();
    fingerprintMutex = xSemaphoreCreateMutex();
    deviceConfigMutex = xSemaphoreCreateMutex();
}

void Count(BleFingerprint *f, bool counting) {
    if (counting) {
        if (onCountAdd) onCountAdd(f);
    } else {
        if (onCountDel) onCountDel(f);
    }
}

void Close(BleFingerprint *f, bool close) {
    if (close) {
        if (onClose) onClose(f);
    } else {
        if (onLeft) onLeft(f);
    }
}

void Seen(const Ble::Advert *advertisedDevice) {

    if (onSeen) onSeen(true);
    auto lease = GetFingerprint(advertisedDevice);
    if (lease && lease.fingerprint->seen(advertisedDevice) && onAdd)
        onAdd(lease.fingerprint);
    Release(lease);
    if (onSeen) onSeen(false);
}

// Adds a key to irks; adds come from the MQTT task (irk: configs) and the main task
// (known_irks), so they take deviceConfigMutex.
bool addIrk(const uint8_t *key) {
    if (xSemaphoreTake(deviceConfigMutex, MAX_WAIT) != pdTRUE) {
        log_e("Couldn't take deviceConfigMutex in addIrk!");
        return false;
    }
    auto added = irks.add(key);
    xSemaphoreGive(deviceConfigMutex);
    if (added == decltype(irks)::Add::Full && !irksFullLogged) {
        irksFullLogged = true;
        Log.printf("IRKs full (%u): later keys are ignored\n", (unsigned)irks.capacity());
    }
    return added != decltype(irks)::Add::Full;
}

// 32 hex digits (or more; the rest is ignored, as hextostr did) to a 16-byte key.
bool hexToKey(std::string_view hex, uint8_t *key) {
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    };
    if (hex.size() < 2 * IrkTable<MAX_IRKS>::kKeyBytes || (hex.size() & 1)) return false;
    for (size_t i = 0; i < IrkTable<MAX_IRKS>::kKeyBytes; ++i) {
        int hi = nibble(hex[2 * i]), lo = nibble(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        key[i] = static_cast<uint8_t>(hi << 4 | lo);
    }
    return true;
}

bool removeConfig(std::string_view id) {
    if (xSemaphoreTake(deviceConfigMutex, MAX_WAIT) != pdTRUE) {
        log_e("Couldn't take deviceConfigMutex in removeConfig!");
        return false;
    }
    bool removed = deviceConfigs.erase(id);
    if (removed) configsFullLogged = false;
    xSemaphoreGive(deviceConfigMutex);
    return removed;
}

// Nothing here allocates until a config actually changes: the JSON is parsed on the stack and
// the config goes into the fixed store. Every node gets every retained config again on each
// reconnect, nearly all of them unchanged.
bool Config(std::string_view id, std::string_view json) {
    if (json.empty()) {
        return removeConfig(id);
    }

    DeviceConfigDoc doc;
    DeviceConfigStore::Fields config;
    if (!parseDeviceConfig(id, json, doc, config)) {
        Log.printf("Config | %.*s: too long, ignored\n", (int)std::min<size_t>(id.size(), 64), id.data());
        return false;
    }
    if (!DeviceConfigStore::fits(config)) {
        Log.printf("Config | %.*s: id, alias or name over %u bytes, ignored\n", (int)std::min<size_t>(id.size(), 64), id.data(), (unsigned)DeviceConfigStore::kMaxField);
        return false;
    }

    // An irk: id that isn't a key is refused before anything is stored.
    bool const isIrk = id.size() >= 4 && id.substr(0, 4) == "irk:";
    uint8_t irk[IrkTable<MAX_IRKS>::kKeyBytes];
    if (isIrk && !hexToKey(id.substr(4), irk)) {
        Log.printf("Config | %.*s: not an IRK (32 hex digits), ignored\n", (int)std::min<size_t>(id.size(), 64), id.data());
        return false;
    }

    // Another id with this alias is replaced in the same step; it's deleted from the broker
    // after the new config is stored (outside the mutex: deleteConfig publishes).
    char taken[DeviceConfigStore::kMaxField + 1];
    if (xSemaphoreTake(deviceConfigMutex, MAX_WAIT) != pdTRUE) {
        log_e("Couldn't take deviceConfigMutex in Config!");
        return false;
    }
    DeviceConfigStore::Put const result = deviceConfigs.put(config, taken);
    bool const logFull = result == DeviceConfigStore::Put::Full && !configsFullLogged;
    if (logFull) configsFullLogged = true;
    unsigned const count = deviceConfigs.count(), used = deviceConfigs.used();
    xSemaphoreGive(deviceConfigMutex);
    if (logFull)
        Log.printf("Config | %.*s doesn't fit: store holds %u configs (%u/%u bytes); configs that don't fit are refused\n",
                   (int)std::min<size_t>(id.size(), 60), id.data(), count, used, (unsigned)deviceConfigs.capacity());
    if (taken[0]) {
        if (freeHeap() < MQTT_MIN_FREE_MEMORY || maxAllocHeap() < MIN_MAX_ALLOC_HEAP)
            Log.printf("Config | %s: low memory, not deleted from the broker\n", taken);
        else
            deleteConfig(taken);
    }

    switch (result) {
        case DeviceConfigStore::Put::Unchanged:
            return true;  // fingerprints already have it
        case DeviceConfigStore::Put::Pending:  // stored earlier, but the fingerprints weren't updated
            break;
        case DeviceConfigStore::Put::Full:
        case DeviceConfigStore::Put::TooLong:
            return false;
        case DeviceConfigStore::Put::Added:
            if (isIrk) addIrk(irk);
            break;
        case DeviceConfigStore::Put::Replaced:
            break;
    }

    // Updating the fingerprints allocates (their ids and names are strings). A changed config
    // is rare, but don't take the last of the heap for it. New fingerprints read the store on
    // their own; for the current ones the config stays marked pending, and its next replay
    // (the next reconnect at the latest) tries again.
    auto setPending = [&](bool pending) {
        if (xSemaphoreTake(deviceConfigMutex, MAX_WAIT) != pdTRUE) return;
        deviceConfigs.setPending(id, pending);
        xSemaphoreGive(deviceConfigMutex);
    };
    if (freeHeap() < MQTT_MIN_FREE_MEMORY || maxAllocHeap() < MIN_MAX_ALLOC_HEAP) {
        Log.printf("Config | %.*s: low memory, stored but current fingerprints not updated\n", (int)std::min<size_t>(id.size(), 64), id.data());
        setPending(true);
        return true;
    }
    const std::string configId(id), alias(config.alias), name(config.name);

    FingerprintLock lock;
    if (!lock) {
        log_e("Couldn't take fingerprintMutex in Config!");
        setPending(true);
        return false;
    }
    for (auto &slot : fingerprints) {
        if (slot.fingerprint == nullptr)
            continue;

        auto *fingerprint = slot.fingerprint;
        auto it_id = fingerprint->getId();
        if (it_id == configId || it_id == alias) {
            fingerprint->setName(name);
            fingerprint->setId(alias.length() > 0 ? alias : configId, ID_TYPE_ALIAS, name);
            if (config.calRssi != NO_RSSI)
                fingerprint->set1mRssi(config.calRssi);
        } else
            fingerprint->fingerprintAddress();
    }

    if (result == DeviceConfigStore::Put::Pending) setPending(false);
    return true;
}

void ConnectToWifi(bool updating) {
    knownMacs = Settings::string("known_macs", DEFAULT_KNOWN_MACS, "Known BLE mac addresses (no colons, space separated)");
    knownIrks = Settings::string("known_irks", DEFAULT_KNOWN_IRKS, "Known BLE identity resolving keys, should be 32 hex chars space separated");

    query = Settings::string("query", DEFAULT_QUERY, "Query device ids for characteristics (eg. flora:)");
    requeryMs = Settings::integer("requery_ms", 30, 3600, DEFAULT_REQUERY_MS / 1000, "Requery interval in seconds") * 1000;

    countIds = Settings::string("count_ids", DEFAULT_COUNT_IDS, "Include id prefixes (space separated)");
    countEnter = Settings::floating("count_enter", 0, 100, DEFAULT_COUNT_ENTER, "Start counting devices less than distance (in meters)");
    countExit = Settings::floating("count_exit", 0, 100, DEFAULT_COUNT_EXIT, "Stop counting devices greater than distance (in meters)");
    countMs = Settings::integer("count_ms", 0, 3000000, DEFAULT_COUNT_MS, "Include devices with age less than (in ms)");

    include = Settings::string("include", DEFAULT_INCLUDE, "Include only sending these ids to mqtt (eg. apple:iphone10-6 apple:iphone13-2)");
    exclude = Settings::string("exclude", DEFAULT_EXCLUDE, "Exclude sending these ids to mqtt (eg. exp:20 apple:iphone10-6)");
    maxDistance = Settings::floating("max_dist", 0, 100, DEFAULT_MAX_DISTANCE, "Maximum distance to report (in meters)");
    skipDistance = Settings::floating("skip_dist", 0, 10, DEFAULT_SKIP_DISTANCE, "Report early if beacon has moved more than this distance (in meters)");
    skipMs = Settings::integer("skip_ms", 0, 3000000, DEFAULT_SKIP_MS, "Skip reporting if message age is less that this (in milliseconds)");
    rssiWindowMs = Settings::integer("rssi_window_ms", 100, 60000, DEFAULT_RSSI_WINDOW_MS, "RSSI smoothing window (in milliseconds); lower responds faster, noisier");
    if (rssiWindowMs < 100) rssiWindowMs = 100;      // min/max above only bound the UI; a hand-edited
    if (rssiWindowMs > 60000) rssiWindowMs = 60000;  // NVS value would otherwise be applied verbatim
    maxFingerprints = Settings::integer("max_fingerprints", 16, 2048, DEFAULT_MAX_FINGERPRINTS, "Maximum BLE fingerprints to track");

    rxRefRssi = clampRssi(Settings::integer("ref_rssi", -100, 100, DEFAULT_RX_REF_RSSI, "Rssi expected from a 0dBm transmitter at 1 meter (NOT used for iBeacons or Eddystone)"), -100, 100);
    rxOffsetRssi = clampRssi(Settings::integer("rx_offset_rssi", -100, 100, DEFAULT_RX_OFFSET_RSSI, "Receiver offset (dB), added to every reading: +5 if this node reads 5 dB weak, -5 if strong"), -100, 100);
    absorption = Settings::floating("absorption", 1, 5, DEFAULT_ABSORPTION, "Factor used to account for absorption, reflection, or diffraction");
    forgetMs = Settings::integer("forget_ms", 0, 3000000, DEFAULT_FORGET_MS, "Forget beacon if not seen for (in milliseconds)");
    txRefRssi = clampRssi(Settings::integer("tx_ref_rssi", -100, 0, DEFAULT_TX_REF_RSSI, "Rssi expected from this tx power at 1m (used for node iBeacon)"), -100, 0);
    maxDivisor = Settings::integer("max_divisor", 2, 10, DEFAULT_MAX_DIVISOR, "Max divisor for reporting interval");
    if (!updating)
        configureSlots(maxFingerprints);

    size_t start = 0;
    while (start < static_cast<size_t>(knownIrks.length())) {
        while (start < static_cast<size_t>(knownIrks.length()) && std::isspace(static_cast<unsigned char>(knownIrks[start])))
            ++start;
        if (start >= static_cast<size_t>(knownIrks.length()))
            break;

        size_t end = start;
        while (end < static_cast<size_t>(knownIrks.length()) && !std::isspace(static_cast<unsigned char>(knownIrks[end])))
            ++end;

        auto irk_hex = knownIrks.substr(start, end - start);
        start = end;
        uint8_t irk[IrkTable<MAX_IRKS>::kKeyBytes];
        if (!hextostr(irk_hex, irk, sizeof(irk)))
            continue;
        addIrk(irk);
    }
}

bool Command(std::string &command, std::string &pay) {
    if (command == "skip_ms") {
        BleFingerprintCollection::skipMs = pay.empty() ? DEFAULT_SKIP_MS : toInt(pay);
        spurt("/skip_ms", toStr(skipMs));
    } else if (command == "rssi_window_ms") {
        rssiWindowMs = pay.empty() ? DEFAULT_RSSI_WINDOW_MS : toInt(pay);
        if (rssiWindowMs < 100) rssiWindowMs = 100;
        if (rssiWindowMs > 60000) rssiWindowMs = 60000;
        spurt("/rssi_window_ms", toStr(rssiWindowMs));
    } else if (command == "skip_distance") {
        BleFingerprintCollection::skipDistance = pay.empty() ? DEFAULT_SKIP_DISTANCE : toFloat(pay);
        spurt("/skip_dist", toStr(skipDistance));
    } else if (command == "max_distance") {
        maxDistance = pay.empty() ? DEFAULT_MAX_DISTANCE : toFloat(pay);
        spurt("/max_dist", toStr(maxDistance));
    } else if (command == "absorption") {
        absorption = pay.empty() ? DEFAULT_ABSORPTION : toFloat(pay);
        spurt("/absorption", toStr(absorption));
    } else if (command == "rx_offset_rssi") {
        rxOffsetRssi = pay.empty() ? DEFAULT_RX_OFFSET_RSSI : clampRssi(toInt(pay), -100, 100);
        spurt("/rx_offset_rssi", toStr(rxOffsetRssi));
    } else if (command == "rx_adj_rssi") {
        // Deprecated alias for an older Companion: the old setting was subtracted, so store its
        // negation. Empty resets the offset to its default.
        Log.println("rx_adj_rssi is deprecated; use rx_offset_rssi (added, not subtracted)");
        rxOffsetRssi = pay.empty() ? DEFAULT_RX_OFFSET_RSSI : clampRssi(-toInt(pay), -100, 100);
        spurt("/rx_offset_rssi", toStr(rxOffsetRssi));
    } else if (command == "ref_rssi") {
        rxRefRssi = pay.empty() ? DEFAULT_RX_REF_RSSI : clampRssi(toInt(pay), -100, 100);
        spurt("/ref_rssi", toStr(rxRefRssi));
    } else if (command == "tx_ref_rssi") {
        txRefRssi = pay.empty() ? DEFAULT_TX_REF_RSSI : clampRssi(toInt(pay), -100, 0);
        spurt("/tx_ref_rssi", toStr(txRefRssi));
    } else if (command == "query") {
        query = pay.empty() ? DEFAULT_QUERY : pay;
        spurt("/query", query);
    } else if (command == "include") {
        include = pay.empty() ? DEFAULT_INCLUDE : pay;
        spurt("/include", include);
    } else if (command == "exclude") {
        exclude = pay.empty() ? DEFAULT_EXCLUDE : pay;
        spurt("/exclude", exclude);
    } else if (command == "known_macs") {
        knownMacs = pay.empty() ? DEFAULT_KNOWN_MACS : pay;
        spurt("/known_macs", knownMacs);
    } else if (command == "known_irks") {
        knownIrks = pay.empty() ? DEFAULT_KNOWN_IRKS : pay;
        spurt("/known_irks", knownIrks);
    } else if (command == "count_ids") {
        countIds = pay.empty() ? DEFAULT_COUNT_IDS : pay;
        spurt("/count_ids", countIds);
    } else if (command == "max_divisor") {
        maxDivisor = pay.empty() ? DEFAULT_MAX_DIVISOR : toInt(pay);
        spurt("/max_divisor", toStr(maxDivisor));
    } else if (command == "forget_ms") {
        forgetMs = pay.empty() ? DEFAULT_FORGET_MS : toInt(pay);
        spurt("/forget_ms", toStr(forgetMs));
    } else if (command == "requery_ms") {
        // Persisted as seconds (HeadlessWiFiSettings reads back seconds on next boot
        // and multiplies by 1000 — see line 322); in memory the variable is ms.
        requeryMs = pay.empty() ? DEFAULT_REQUERY_MS : toInt(pay);
        spurt("/requery_ms", toStr(requeryMs / 1000));
    } else if (command == "count_enter") {
        countEnter = pay.empty() ? DEFAULT_COUNT_ENTER : toFloat(pay);
        spurt("/count_enter", toStr(countEnter));
    } else if (command == "count_exit") {
        countExit = pay.empty() ? DEFAULT_COUNT_EXIT : toFloat(pay);
        spurt("/count_exit", toStr(countExit));
    } else if (command == "count_ms") {
        countMs = pay.empty() ? DEFAULT_COUNT_MS : toInt(pay);
        spurt("/count_ms", toStr(countMs));
    } else
        return false;
    return true;
}

/**
 * @brief Removes stale Bluetooth fingerprints and performs end-of-life actions.
 *
 * Runs at most once every 5 seconds; each fingerprint whose time since last seen
 * exceeds `forgetMs` is detached from its slot and queued for `onDel` notification,
 * which FingerprintLock runs once it releases fingerprintMutex. If no
 * fingerprints remain and the system uptime exceeds `ALLOW_BLE_CONTROLLER_RESTART_AFTER_SECS`,
 * the function logs a message and calls `ESP.restart()`.
 *
 * Must be called with fingerprintMutex held.
 */
void CleanupOldFingerprints() {
    auto now = millis();
    if (now - lastCleanup < 5000) return;
    lastCleanup = now;
    bool any = false;
    for (size_t i = 0; i < fingerprints.size(); ++i) {
        auto &slot = fingerprints[i];
        if (slot.fingerprint == nullptr)
            continue;

        // A leased fingerprint still counts as present; removeSlot() won't touch it
        // and it gets reaped on a later pass once the reader releases.
        if (slot.refs != 0 || slot.fingerprint->getMsSinceLastSeen() <= forgetMs)
            any = true;
        else
            removeSlot(i);
    }
    if (!any) {
        auto uptime = (unsigned long)(esp_timer_get_time() / 1000000ULL);
        if (uptime > ALLOW_BLE_CONTROLLER_RESTART_AFTER_SECS) {
            Log.println("Bluetooth controller seems stuck, restarting");
            esp_restart();
        }
    }
}

/**
 * @brief Obtain the fingerprint associated with an advertised BLE device.
 *
 * Returns an existing fingerprint that matches the device's MAC address or creates
 * and registers a new fingerprint if none exists. When a new fingerprint is created
 * and an existing fingerprint with the same logical ID is found, the new fingerprint
 * inherits the existing fingerprint's initial state and the existing fingerprint may
 * be expired depending on its ID type.
 *
 * @param advertisedDevice Advertised device used to identify or construct the fingerprint.
 * @return FingerprintLease Lease for the existing or newly created fingerprint stored in the collection.
 */
FingerprintLease getFingerprintInternal(const Ble::Advert *advertisedDevice) {
    if (auto existing = findByAddress(advertisedDevice))
        return existing;

    CleanupOldFingerprints();

    auto slotIndex = findAvailableSlot();
    if (slotIndex == static_cast<size_t>(-1)) {
        log_w("Dropping BLE fingerprint; max_fingerprints=%d is exhausted", maxFingerprints);
        return {};
    }

    auto *created = new (std::nothrow) BleFingerprint(advertisedDevice);
    if (created == nullptr) {
        log_e("Failed to allocate fingerprint");
        return {};
    }

    if (auto *found = findById(created->getId())) {
        created->setInitial(*found);
        if (found->getIdType() > ID_TYPE_UNIQUE)
            found->expire();
    }

    auto &slot = fingerprints[slotIndex];
    slot.fingerprint = created;
    slot.refs = 1;
    ++activeFingerprints;
    return {created, slotIndex};
}

FingerprintLease GetFingerprint(const Ble::Advert *advertisedDevice) {
    FingerprintLock lock;
    if (!lock) {
        log_e("Couldn't take semaphore!");
        return {};
    }
    return getFingerprintInternal(advertisedDevice);
}

FingerprintLease AcquireNext(size_t &cursor, bool cleanup) {
    FingerprintLock lock;
    if (!lock) {
        log_e("Couldn't take fingerprintMutex!");
        return {};
    }
    if (cleanup) CleanupOldFingerprints();

    while (cursor < fingerprints.size())
        if (auto lease = acquireSlot(cursor++))
            return lease;

    return {};
}

void Release(FingerprintLease &lease) {
    if (!lease)
        return;

    // Wait as long as it takes. A lease that isn't returned pins its slot for good:
    // cleanup and eviction both skip slots with refs, so the row never ages out and,
    // one leak at a time, max_fingerprints fills until new devices are dropped (#2620).
    // Nothing holding fingerprintMutex blocks on I/O or on a lease, so this can't deadlock.
    FingerprintLock lock(portMAX_DELAY);

    if (lease.slot < fingerprints.size()) {
        auto &slot = fingerprints[lease.slot];
        if (slot.fingerprint == lease.fingerprint && slot.refs > 0)
            --slot.refs;
    }

    lease = {};
}

size_t Size(bool cleanup) {
    FingerprintLock lock;
    if (!lock) {
        log_e("Couldn't take fingerprintMutex!");
        return 0;
    }
    if (cleanup) CleanupOldFingerprints();
    return activeFingerprints;
}

bool FindDeviceConfig(const std::string &id, DeviceConfig &config) {
    if (xSemaphoreTake(deviceConfigMutex, MAX_WAIT) == pdTRUE) {
        bool found = deviceConfigs.find(id, config);
        xSemaphoreGive(deviceConfigMutex);
        return found;
    }
    log_e("Couldn't take deviceConfigMutex!");
    return false;
}

bool FindDeviceConfigByAlias(const std::string &alias, DeviceConfig &config) {
    if (xSemaphoreTake(deviceConfigMutex, MAX_WAIT) == pdTRUE) {
        bool found = deviceConfigs.findByAlias(alias, config);
        xSemaphoreGive(deviceConfigMutex);
        return found;
    }
    log_e("Couldn't take deviceConfigMutex!");
    return false;
}

size_t CopyDeviceConfigs(uint8_t *dst, size_t dstSize, uint16_t &count) {
    count = 0;
    if (xSemaphoreTake(deviceConfigMutex, MAX_WAIT) != pdTRUE) {
        log_e("Couldn't take deviceConfigMutex!");
        return 0;
    }
    size_t const used = deviceConfigs.copyTo(dst, dstSize);
    if (used) count = static_cast<uint16_t>(deviceConfigs.count());
    xSemaphoreGive(deviceConfigMutex);
    return used;
}

}  // namespace BleFingerprintCollection
