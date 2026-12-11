#pragma once
#include <cstdint>

namespace NTP {
void ConnectToWifi();
uint32_t generation();
void Setup();
void Loop();
}  // namespace NTP
