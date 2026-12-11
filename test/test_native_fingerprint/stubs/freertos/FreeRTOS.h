#pragma once
// Host stand-in for the FreeRTOS pieces the fingerprint code uses. Single-threaded: a mutex is a
// counter, and taking a non-recursive one twice fails instead of blocking, so a lock-order or
// re-entry bug shows up as a failed take rather than a hang.
#include <cstdint>

typedef uint32_t TickType_t;
typedef int BaseType_t;
typedef unsigned UBaseType_t;
#define pdTRUE 1
#define pdFALSE 0
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define portMAX_DELAY ((TickType_t)0xffffffffUL)

struct HostSemaphore {
    bool recursive;
    int depth;
};
typedef HostSemaphore *SemaphoreHandle_t;
typedef void *TaskHandle_t;

inline BaseType_t xPortGetCoreID() { return 0; }
