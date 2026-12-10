// Advertisement parsing and UUID helpers, kept out of Ble.cpp so they depend on nothing but the
// NimBLE UUID/AD definitions: the fingerprint host test compiles this file as is.
#include <cstring>

#include "Ble.h"
#include "IBeacon.h"
#include "esp_crc.h"

namespace Ble {

template <typename F>
void Advert::each(F fn) const {
    size_t i = 0;
    while (i + 1 < len) {
        uint8_t l = data[i];
        if (l == 0 || i + 1 + l > len) break;
        if (fn(data[i + 1], data + i + 2, (size_t)l - 1)) return;
        i += 1 + l;
    }
}

bool Advert::haveName() const {
    bool r = false;
    each([&](uint8_t t, const uint8_t*, size_t) { return r = (t == BLE_HS_ADV_TYPE_COMP_NAME || t == BLE_HS_ADV_TYPE_INCOMP_NAME); });
    return r;
}

std::string_view Advert::getNameView() const {
    std::string_view r;
    each([&](uint8_t t, const uint8_t* d, size_t l) {
        if (t != BLE_HS_ADV_TYPE_COMP_NAME && t != BLE_HS_ADV_TYPE_INCOMP_NAME) return false;
        r = std::string_view((const char*)d, l);
        return true;
    });
    return r;
}

std::string Advert::getName() const { return std::string(getNameView()); }

bool Advert::haveTXPower() const {
    bool r = false;
    each([&](uint8_t t, const uint8_t*, size_t l) { return r = (t == BLE_HS_ADV_TYPE_TX_PWR_LVL && l >= 1); });
    return r;
}

int8_t Advert::getTXPower() const {
    int8_t r = 0;
    each([&](uint8_t t, const uint8_t* d, size_t l) {
        if (t != BLE_HS_ADV_TYPE_TX_PWR_LVL || l < 1) return false;
        r = (int8_t)d[0];
        return true;
    });
    return r;
}

static size_t uuidWidth(uint8_t t) {
    switch (t) {
        case BLE_HS_ADV_TYPE_INCOMP_UUIDS16: case BLE_HS_ADV_TYPE_COMP_UUIDS16: return 2;
        case BLE_HS_ADV_TYPE_INCOMP_UUIDS32: case BLE_HS_ADV_TYPE_COMP_UUIDS32: return 4;
        case BLE_HS_ADV_TYPE_INCOMP_UUIDS128: case BLE_HS_ADV_TYPE_COMP_UUIDS128: return 16;
    }
    return 0;
}

static size_t svcDataWidth(uint8_t t) {
    switch (t) {
        case BLE_HS_ADV_TYPE_SVC_DATA_UUID16: return 2;
        case BLE_HS_ADV_TYPE_SVC_DATA_UUID32: return 4;
        case BLE_HS_ADV_TYPE_SVC_DATA_UUID128: return 16;
    }
    return 0;
}

static ble_uuid_any_t uuidFrom(const uint8_t* d, size_t w) {
    ble_uuid_any_t u = {};
    ble_uuid_init_from_buf(&u, d, w);
    return u;
}

size_t Advert::getServiceUUIDCount() const {
    size_t n = 0;
    each([&](uint8_t t, const uint8_t*, size_t l) {
        size_t w = uuidWidth(t);
        if (w) n += l / w;
        return false;
    });
    return n;
}

ble_uuid_any_t Advert::getServiceUUID(size_t idx) const {
    ble_uuid_any_t r = {};
    size_t n = 0;
    each([&](uint8_t t, const uint8_t* d, size_t l) {
        size_t w = uuidWidth(t);
        if (!w) return false;
        for (size_t o = 0; o + w <= l; o += w, n++)
            if (n == idx) {
                r = uuidFrom(d + o, w);
                return true;
            }
        return false;
    });
    return r;
}

size_t Advert::getServiceDataCount() const {
    size_t n = 0;
    each([&](uint8_t t, const uint8_t*, size_t l) {
        size_t w = svcDataWidth(t);
        if (w && l >= w) n++;
        return false;
    });
    return n;
}

ble_uuid_any_t Advert::getServiceDataUUID(size_t idx) const {
    ble_uuid_any_t r = {};
    size_t n = 0;
    each([&](uint8_t t, const uint8_t* d, size_t l) {
        size_t w = svcDataWidth(t);
        if (!w || l < w) return false;
        if (n++ != idx) return false;
        r = uuidFrom(d, w);
        return true;
    });
    return r;
}

std::string_view Advert::getServiceDataView(size_t idx) const {
    std::string_view r;
    size_t n = 0;
    each([&](uint8_t t, const uint8_t* d, size_t l) {
        size_t w = svcDataWidth(t);
        if (!w || l < w) return false;
        if (n++ != idx) return false;
        r = std::string_view((const char*)d + w, l - w);
        return true;
    });
    return r;
}

std::string Advert::getServiceData(size_t idx) const { return std::string(getServiceDataView(idx)); }

bool Advert::haveManufacturerData() const {
    bool r = false;
    each([&](uint8_t t, const uint8_t*, size_t) { return r = (t == BLE_HS_ADV_TYPE_MFG_DATA); });
    return r;
}

bool Advert::getIBeaconCrc(uint16_t& out) const {
    bool r = false;
    each([&](uint8_t t, const uint8_t* d, size_t l) {
        if (t != BLE_HS_ADV_TYPE_MFG_DATA) return false;
        uint8_t uuid[16];
        if ((r = iBeaconUuid(d, l, uuid))) out = esp_crc16_le(0, uuid, 16);
        return true;
    });
    return r;
}

std::string_view Advert::getManufacturerDataView() const {
    std::string_view r;
    each([&](uint8_t t, const uint8_t* d, size_t l) {
        if (t != BLE_HS_ADV_TYPE_MFG_DATA) return false;
        r = std::string_view((const char*)d, l);
        return true;
    });
    return r;
}

std::string Advert::getManufacturerData() const { return std::string(getManufacturerDataView()); }

const char* uuidStr(const ble_uuid_any_t& u, char (&buf)[BLE_UUID_STR_LEN]) {
    return ble_uuid_to_str(&u.u, buf);
}

std::string uuidStr(const ble_uuid_any_t& u) {
    char buf[BLE_UUID_STR_LEN];
    return uuidStr(u, buf);
}

ble_uuid_any_t uuid16(uint16_t v) {
    ble_uuid_any_t u = {};
    u.u16.u.type = BLE_UUID_TYPE_16;
    u.u16.value = v;
    return u;
}

ble_uuid_any_t uuid128(uint32_t first, uint16_t second, uint16_t third, uint64_t fourth) {
    ble_uuid_any_t u = {};
    u.u128.u.type = BLE_UUID_TYPE_128;
    memcpy(u.u128.value + 12, &first, 4);
    memcpy(u.u128.value + 10, &second, 2);
    memcpy(u.u128.value + 8, &third, 2);
    memcpy(u.u128.value, &fourth, 8);
    return u;
}

}  // namespace Ble
