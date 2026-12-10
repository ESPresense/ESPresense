#pragma once
#include "freertos/FreeRTOS.h"

// Counts takes that failed because the lock was already held, so tests can assert on it.
inline int &hostSemaphoreContention() {
    static int n = 0;
    return n;
}

inline SemaphoreHandle_t xSemaphoreCreateMutex() { return new HostSemaphore{false, 0}; }
inline SemaphoreHandle_t xSemaphoreCreateRecursiveMutex() { return new HostSemaphore{true, 0}; }
inline BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t) {
    if (s->depth > 0) {
        hostSemaphoreContention()++;
        return pdFALSE;
    }
    s->depth = 1;
    return pdTRUE;
}
inline BaseType_t xSemaphoreGive(SemaphoreHandle_t s) {
    if (s->depth <= 0) return pdFALSE;
    s->depth--;
    return pdTRUE;
}
inline BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t s, TickType_t) {
    s->depth++;
    return pdTRUE;
}
inline BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t s) {
    if (s->depth <= 0) return pdFALSE;
    s->depth--;
    return pdTRUE;
}
