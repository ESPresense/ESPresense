#pragma once
#include <cstdint>
#include <string>

#include "Logger.h"

extern std::string roomsTopic;

inline void delay(uint32_t) {}
inline unsigned long millis() { return 0; }

template <typename T>
std::string toStr(T value) { return std::to_string(value); }
