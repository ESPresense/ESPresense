#include "BleFingerprintCollection.h"

#include "IBeacon.h"

#include <algorithm>
#include <cctype>
#include <new>

#include "DropCounter.h"
#include "esp_heap_caps.h"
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

enum class SlotState : uint8_t {
    Free,
    Live,
    Dying,  // detached, waiting for FingerprintLock to run onDel and destroy it
};

constexpr uint16_t NO_SLOT = 0xffff;
constexpr size_t NONE = static_cast<size_t>(-1);

struct SlotMeta {
    uint16_t refs = 0;
    uint16_t nextDying = NO_SLOT;
    SlotState state = SlotState::Free;
};

// Every fingerprint lives in one block allocated once at boot (configureSlots): slotCount
// fingerprints, then their SlotMeta. They are constructed and destroyed in place, so adding one
// on the advert path allocates nothing, can't fail on a full heap, and a flood rotating
// addresses no longer leaves fingerprint-sized holes all over it.
BleFingerprint *slab = nullptr;
SlotMeta *meta = nullptr;
size_t slotCount = 0;
size_t liveCap = 0;         // most fingerprints alive at once: max_fingerprints, unless that didn't fit
size_t requestedCap = 0;    // the max_fingerprints the slab was sized for
size_t activeFingerprints = 0;

// An evicted fingerprint keeps its slot until onDel has run outside the mutex, so the fingerprint
// replacing it needs a slot of its own: one spare beyond max_fingerprints.
constexpr size_t SPARE_SLOTS = 1;

// Fingerprints detached from their slot, linked through SlotMeta::nextDying, until
// FingerprintLock's destructor notifies and destroys them outside the mutex.
uint16_t dyingHead = NO_SLOT;

DropCounter noSlot("no free fingerprint slot, advert dropped");
DropCounter tableBusy("fingerprint table busy, advert dropped");
DropCounter configBusy("device config busy, lookup skipped");

void removeSlot(size_t index, bool notify = true) {
    auto &m = meta[index];
    if (m.state != SlotState::Live || m.refs != 0)
        return;

    if (activeFingerprints > 0)
        --activeFingerprints;

    if (notify && onDel) {
        m.state = SlotState::Dying;
        m.nextDying = dyingHead;
        dyingHead = static_cast<uint16_t>(index);
    } else {
        slab[index].~BleFingerprint();
        m.state = SlotState::Free;
    }
}

size_t findEmptySlot() {
    for (size_t i = 0; i < slotCount; ++i)
        if (meta[i].state == SlotState::Free)
            return i;
    return NONE;
}

size_t findEvictionSlot() {
    size_t candidate = NONE;
    unsigned long oldestAge = 0;

    for (size_t i = 0; i < slotCount; ++i) {
        if (meta[i].state != SlotState::Live || meta[i].refs != 0)
            continue;

        auto age = slab[i].getMsSinceLastSeen();
        if (candidate == NONE || age > oldestAge) {
            candidate = i;
            oldestAge = age;
        }
    }

    return candidate;
}

size_t findAvailableSlot() {
    auto empty = findEmptySlot();
    // None Free only while another task is mid-onDel on its last dying entry and the spare is
    // taken: whoever takes the mutex drains the rest of the dying list in its FingerprintLock
    // destructor, so this is momentary. Dropped and counted by the caller.
    if (empty == NONE)
        return NONE;

    if (activeFingerprints < liveCap)
        return empty;

    auto eviction = findEvictionSlot();
    if (eviction == NONE)
        return NONE;

    removeSlot(eviction);
    return empty;
}

void configureSlots(size_t capacity) {
    if (slab != nullptr) {
        if (capacity != requestedCap)
            log_w("Ignoring runtime max_fingerprints change from %u to %u; restart required",
                  static_cast<unsigned>(requestedCap), static_cast<unsigned>(capacity));
        return;
    }

    requestedCap = capacity;
    if (capacity > NO_SLOT - SPARE_SLOTS) capacity = NO_SLOT - SPARE_SLOTS;  // slot numbers are uint16_t

    // Halve until it fits (down to the setting's minimum of 16), so a max_fingerprints too big
    // for this chip says so here at boot instead of running out of heap in the small hours.
    for (size_t cap = capacity;; cap = cap / 2 < 16 ? 16 : cap / 2) {
        const size_t slots = cap + SPARE_SLOTS;
        const size_t bytes = slots * (sizeof(BleFingerprint) + sizeof(SlotMeta));
        // Not operator new(nothrow): with exceptions off that aborts instead of returning null.
        void *block = heap_caps_aligned_alloc(alignof(BleFingerprint), bytes, MALLOC_CAP_8BIT);
        if (block != nullptr) {
            slab = static_cast<BleFingerprint *>(block);
            meta = reinterpret_cast<SlotMeta *>(static_cast<uint8_t *>(block) + slots * sizeof(BleFingerprint));
            for (size_t i = 0; i < slots; ++i)
                new (&meta[i]) SlotMeta();
            slotCount = slots;
            liveCap = cap;
            maxFingerprints = static_cast<int>(cap);
            Log.printf("Fingerprints | %u slots x %u bytes = %u bytes, allocated once\n", static_cast<unsigned>(slots),
                       static_cast<unsigned>(sizeof(BleFingerprint) + sizeof(SlotMeta)), static_cast<unsigned>(bytes));
            if (cap < requestedCap)
                Log.printf("Fingerprints | max_fingerprints=%u didn't fit, tracking at most %u\n", static_cast<unsigned>(requestedCap),
                           static_cast<unsigned>(cap));
            return;
        }
        Log.printf("Fingerprints | can't reserve %u bytes for %u fingerprints (largest free block %u bytes)\n",
                   static_cast<unsigned>(bytes), static_cast<unsigned>(cap), static_cast<unsigned>(maxAllocHeap()));
        if (cap <= 16) break;
    }
    Log.printf("Fingerprints | no storage reserved, every advert will be dropped\n");
}

FingerprintLease acquireSlot(size_t index) {
    auto &m = meta[index];
    if (m.state != SlotState::Live)
        return {};

    ++m.refs;
    return {&slab[index], index};
}

// One fingerprint per MAC, except that an iBeacon advert only matches a fingerprint whose locked
// UUID agrees (or that has not locked one yet). A different UUID from the same MAC gets its own
// fingerprint, so the id lock in setId never has to move.
// ponytail: no per-MAC cap; max_fingerprints bounds it. Add one if a beacon cycling many UUIDs shows up.
FingerprintLease findByAddress(const Ble::Advert *advertisedDevice) {
    const auto &mac = advertisedDevice->getAddress();
    IBeaconPick pick{false, 0};
    pick.isBeacon = advertisedDevice->getIBeaconCrc(pick.crc);
    for (size_t i = slotCount; i-- > 0;) {
        if (meta[i].state != SlotState::Live) continue;
        auto *f = &slab[i];
        if (!Ble::addrEq(f->getAddress(), mac)) continue;
        if (pick.consider(i, f->hasIBeacon(), f->iBeaconCrc())) break;
    }
    return pick.result() == IBeaconPick::none ? FingerprintLease{} : acquireSlot(pick.result());
}

// Compares in place under one FieldLock: no id is copied, so a lookup allocates nothing.
BleFingerprint *findById(std::string_view id) {
    BleFingerprint::FieldLock lock;
    for (size_t i = 0; i < slotCount; ++i)
        if (meta[i].state == SlotState::Live && slab[i].idEquals(id))
            return &slab[i];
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
std::vector<DeviceConfig> deviceConfigs;
std::vector<uint8_t *> irks;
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

// Holds fingerprintMutex for the scope, then runs the deferred onDel callbacks
// *after* releasing it. onDel logs to serial and TCP, which blocks for
// milliseconds per line — doing that under the lock starved the other task's
// MAX_WAIT acquire and dropped BLE advertisements.
struct FingerprintLock {
    const bool ok;

    explicit FingerprintLock(TickType_t wait = MAX_WAIT) : ok(xSemaphoreTake(fingerprintMutex, wait) == pdTRUE) {}

    ~FingerprintLock() {
        if (!ok) return;

        // Unlink one dying fingerprint under the lock, notify and destroy it outside, then free
        // its slot under the lock again. A Dying slot is invisible to every lookup meanwhile.
        while (dyingHead != NO_SLOT) {
            const size_t i = dyingHead;
            dyingHead = meta[i].nextDying;
            meta[i].nextDying = NO_SLOT;
            xSemaphoreGive(fingerprintMutex);

            auto *f = &slab[i];
            if (onDel) onDel(f);
            f->~BleFingerprint();

            xSemaphoreTake(fingerprintMutex, portMAX_DELAY);
            meta[i].state = SlotState::Free;
        }
        xSemaphoreGive(fingerprintMutex);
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

enum class AddOrReplaceResult {
    Failed,
    Added,
    Replaced,
};

/**
 * @brief Add a device configuration or replace an existing one with the same id.
 *
 * If the provided config has a non-empty alias, any existing configs with the same alias but a different id
 * are removed and their ids are scheduled for deletion (deletion occurs after the function returns).
 *
 * @param config DeviceConfig to add or use to replace an existing entry with the same `id`.
 * @return Added for a new config, Replaced when an existing config was updated, Failed if the mutex
 *         could not be acquired (shared state left unchanged).
 */
AddOrReplaceResult addOrReplace(DeviceConfig config) {
    if (xSemaphoreTake(deviceConfigMutex, MAX_WAIT) != pdTRUE) {
        log_e("Couldn't take deviceConfigMutex in addOrReplace!");
        return AddOrReplaceResult::Failed;
    }

    std::vector<std::string> idsToDelete;
    bool isReplacement = false;

    if (!config.alias.empty()) {
        for (auto it = deviceConfigs.begin(); it != deviceConfigs.end();) {
            if (it->alias == config.alias && it->id != config.id) {
                idsToDelete.push_back(it->id);
                it = deviceConfigs.erase(it);
            } else {
                ++it;
            }
        }
    }

    for (auto &it : deviceConfigs) {
        if (it.id == config.id) {
            it = config;
            isReplacement = true;
            break;
        }
    }

    if (!isReplacement) {
        deviceConfigs.push_back(config);
    }

    xSemaphoreGive(deviceConfigMutex);

    // Call deleteConfig outside the critical section to avoid mutex re-entrance
    for (const std::string &id : idsToDelete) {
        deleteConfig(id);
    }

    return isReplacement ? AddOrReplaceResult::Replaced : AddOrReplaceResult::Added;
}

bool removeConfig(const std::string &id) {
    if (xSemaphoreTake(deviceConfigMutex, MAX_WAIT) != pdTRUE) {
        log_e("Couldn't take deviceConfigMutex in removeConfig!");
        return false;
    }

    auto it = std::remove_if(deviceConfigs.begin(), deviceConfigs.end(),
        [&id](const DeviceConfig &config) { return config.id == id; });

    bool removed = it != deviceConfigs.end();
    deviceConfigs.erase(it, deviceConfigs.end());

    xSemaphoreGive(deviceConfigMutex);
    return removed;
}

bool Config(std::string &id, std::string &json) {
    if (json.empty()) {
        return removeConfig(id);
    }

    DynamicJsonDocument doc(512);
    deserializeJson(doc, json);

    DeviceConfig config = {};
    config.id = id;
    if (doc.containsKey("id")) {
        auto alias = doc["id"].as<std::string>();
        if (alias != id) config.alias = alias;
    }
    if (config.alias.size() > FINGERPRINT_ID_MAX) {
        // A fingerprint's id is a fixed buffer, and a cut alias might collide with another. Drop
        // only the alias: the name, rssi@1m, connect flag and IRK still apply.
        Log.printf("Config | alias for %s is over %u characters, ignored\n", id.c_str(), static_cast<unsigned>(FINGERPRINT_ID_MAX));
        config.alias.clear();
    }
    if (doc.containsKey("rssi@1m"))
        config.calRssi = doc["rssi@1m"].as<rssi1m_t>();
    if (doc.containsKey("name"))
        config.name = doc["name"].as<std::string>();
    if (doc.containsKey("connect") && doc["connect"].is<bool>())
        config.allowConnect = doc["connect"].as<bool>();
    auto result = addOrReplace(config);
    if (result == AddOrReplaceResult::Failed)
        return false;

    if (result == AddOrReplaceResult::Added) {
        if (startsWith(id, "irk:")) {
            auto irk_hex = id.substr(4);
            auto *irk = new uint8_t[16];
            if (!hextostr(irk_hex, irk, 16))
                return false;
            irks.push_back(irk);
        }
    }

    FingerprintLock lock;
    if (!lock) {
        log_e("Couldn't take fingerprintMutex in Config!");
        return false;
    }
    for (size_t i = 0; i < slotCount; ++i) {
        if (meta[i].state != SlotState::Live)
            continue;

        auto *fingerprint = &slab[i];
        if (fingerprint->idEquals(id) || fingerprint->idEquals(config.alias)) {
            fingerprint->setName(config.name);
            fingerprint->setId(config.alias.length() > 0 ? config.alias : config.id, ID_TYPE_ALIAS, config.name);
            if (config.calRssi != NO_RSSI)
                fingerprint->set1mRssi(config.calRssi);
        } else
            fingerprint->fingerprintAddress();
    }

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
    if (!updating) {
        FingerprintLock lock(portMAX_DELAY);  // publishes the slab to the BLE task
        configureSlots(maxFingerprints);
    }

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
        auto *irk = new uint8_t[16];
        if (!hextostr(irk_hex, irk, 16)) {
            delete[] irk;
            continue;
        }
        irks.push_back(irk);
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
    for (size_t i = 0; i < slotCount; ++i) {
        if (meta[i].state != SlotState::Live)
            continue;

        // A leased fingerprint still counts as present; removeSlot() won't touch it
        // and it gets reaped on a later pass once the reader releases.
        if (meta[i].refs != 0 || slab[i].getMsSinceLastSeen() <= forgetMs)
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
    if (slotIndex == NONE) {
        noSlot.hit();
        return {};
    }

    // Built in place in the boot-time slab; the constructor allocates nothing. The slot is still
    // Free, so findById() below doesn't find the new fingerprint itself.
    auto *created = new (&slab[slotIndex]) BleFingerprint(advertisedDevice);

    {
        const auto createdId = created->getId();
        if (auto *found = findById(createdId.view())) {
            created->setInitial(*found);
            if (found->getIdType() > ID_TYPE_UNIQUE)
                found->expire();
        }
    }

    auto &m = meta[slotIndex];
    m.state = SlotState::Live;
    m.refs = 1;
    ++activeFingerprints;
    return {created, slotIndex};
}

FingerprintLease GetFingerprint(const Ble::Advert *advertisedDevice) {
    FingerprintLock lock;
    if (!lock) {
        tableBusy.hit();  // not log_e: the esp_log TCP mirror allocates a line buffer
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

    while (cursor < slotCount)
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

    if (lease.slot < slotCount) {
        auto &m = meta[lease.slot];
        if (m.state == SlotState::Live && &slab[lease.slot] == lease.fingerprint && m.refs > 0)
            --m.refs;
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
        auto it = std::find_if(deviceConfigs.begin(), deviceConfigs.end(), [id](DeviceConfig dc) { return dc.id == id; });
        if (it != deviceConfigs.end()) {
            config = *it;
            xSemaphoreGive(deviceConfigMutex);
            return true;
        }
        xSemaphoreGive(deviceConfigMutex);
        return false;
    }
    log_e("Couldn't take deviceConfigMutex!");
    return false;
}

bool LookupDeviceConfig(std::string_view id, DeviceConfigHit &hit) {
    if (xSemaphoreTake(deviceConfigMutex, MAX_WAIT) != pdTRUE) {
        configBusy.hit();
        return false;
    }
    bool found = false;
    for (const auto &dc : deviceConfigs) {
        if (std::string_view(dc.id) != id) continue;
        hit.calRssi = dc.calRssi;
        hit.aliasLen = dc.alias.size() <= sizeof(hit.alias) ? dc.alias.size() : 0;  // Config() drops longer
        memcpy(hit.alias, dc.alias.data(), hit.aliasLen);
        hit.nameLen = dc.name.size() < sizeof(hit.name) ? dc.name.size() : sizeof(hit.name);
        memcpy(hit.name, dc.name.data(), hit.nameLen);
        found = true;
        break;
    }
    xSemaphoreGive(deviceConfigMutex);
    return found;
}

bool LookupAllowConnect(std::string_view id, bool &allowConnect) {
    if (xSemaphoreTake(deviceConfigMutex, MAX_WAIT) != pdTRUE) {
        configBusy.hit();
        return false;
    }
    const DeviceConfig *match = nullptr;
    for (const auto &dc : deviceConfigs)
        if (std::string_view(dc.id) == id) {
            match = &dc;
            break;
        }
    if (match == nullptr)
        for (const auto &dc : deviceConfigs)
            if (std::string_view(dc.alias) == id) {
                match = &dc;
                break;
            }
    if (match != nullptr) allowConnect = match->allowConnect;
    xSemaphoreGive(deviceConfigMutex);
    return match != nullptr;
}

bool FindDeviceConfigByAlias(const std::string &alias, DeviceConfig &config) {
    if (xSemaphoreTake(deviceConfigMutex, MAX_WAIT) == pdTRUE) {
        auto it = std::find_if(deviceConfigs.begin(), deviceConfigs.end(), [alias](DeviceConfig dc) { return dc.alias == alias; });
        if (it != deviceConfigs.end()) {
            config = *it;
            xSemaphoreGive(deviceConfigMutex);
            return true;
        }
        xSemaphoreGive(deviceConfigMutex);
        return false;
    }
    log_e("Couldn't take deviceConfigMutex!");
    return false;
}

}  // namespace BleFingerprintCollection
