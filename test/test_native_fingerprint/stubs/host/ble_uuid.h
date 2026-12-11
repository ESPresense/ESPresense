#pragma once
// The NimBLE UUID types and the three functions the advert parser uses, with NimBLE's layout,
// values and string formats.
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>

#define BLE_UUID_TYPE_16 16
#define BLE_UUID_TYPE_32 32
#define BLE_UUID_TYPE_128 128
#define BLE_UUID_STR_LEN (37)

typedef struct { uint8_t type; } ble_uuid_t;
typedef struct { ble_uuid_t u; uint16_t value; } ble_uuid16_t;
typedef struct { ble_uuid_t u; uint32_t value; } ble_uuid32_t;
typedef struct { ble_uuid_t u; uint8_t value[16]; } ble_uuid128_t;
typedef union {
    ble_uuid_t u;
    ble_uuid16_t u16;
    ble_uuid32_t u32;
    ble_uuid128_t u128;
} ble_uuid_any_t;

inline int ble_uuid_init_from_buf(ble_uuid_any_t *uuid, const void *buf, size_t len) {
    const uint8_t *b = static_cast<const uint8_t *>(buf);
    switch (len) {
        case 2:
            uuid->u.type = BLE_UUID_TYPE_16;
            uuid->u16.value = b[0] | (b[1] << 8);
            return 0;
        case 4:
            uuid->u.type = BLE_UUID_TYPE_32;
            uuid->u32.value = b[0] | (b[1] << 8) | (b[2] << 16) | ((uint32_t)b[3] << 24);
            return 0;
        case 16:
            uuid->u.type = BLE_UUID_TYPE_128;
            memcpy(uuid->u128.value, b, 16);
            return 0;
    }
    return 3;  // BLE_HS_EINVAL
}

inline int ble_uuid_cmp(const ble_uuid_t *a, const ble_uuid_t *b) {
    if (a->type != b->type) return a->type - b->type;
    switch (a->type) {
        case BLE_UUID_TYPE_16: return (int)((const ble_uuid16_t *)a)->value - (int)((const ble_uuid16_t *)b)->value;
        case BLE_UUID_TYPE_32: return (int)((const ble_uuid32_t *)a)->value - (int)((const ble_uuid32_t *)b)->value;
        case BLE_UUID_TYPE_128: return memcmp(((const ble_uuid128_t *)a)->value, ((const ble_uuid128_t *)b)->value, 16);
    }
    return -1;
}

inline char *ble_uuid_to_str(const ble_uuid_t *uuid, char *dst) {
    const uint8_t *u8p;
    switch (uuid->type) {
        case BLE_UUID_TYPE_16:
            snprintf(dst, BLE_UUID_STR_LEN, "0x%04x", (unsigned)((const ble_uuid16_t *)uuid)->value);
            break;
        case BLE_UUID_TYPE_32:
            snprintf(dst, BLE_UUID_STR_LEN, "0x%08lx", (unsigned long)((const ble_uuid32_t *)uuid)->value);
            break;
        case BLE_UUID_TYPE_128:
            u8p = ((const ble_uuid128_t *)uuid)->value;
            snprintf(dst, BLE_UUID_STR_LEN, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                    u8p[15], u8p[14], u8p[13], u8p[12], u8p[11], u8p[10], u8p[9], u8p[8],
                    u8p[7], u8p[6], u8p[5], u8p[4], u8p[3], u8p[2], u8p[1], u8p[0]);
            break;
        default:
            dst[0] = '\0';
            break;
    }
    return dst;
}
