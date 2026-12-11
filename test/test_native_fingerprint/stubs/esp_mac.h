#pragma once
#include <cstdint>
#include <cstring>
#define ESP_MAC_EFUSE_FACTORY 0
inline int esp_read_mac(uint8_t *mac, int) {
    memset(mac, 0, 6);
    return 0;
}
