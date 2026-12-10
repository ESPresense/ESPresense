#pragma once
#include "freertos/FreeRTOS.h"
inline void vTaskDelay(TickType_t) {}
inline UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t) { return 0; }
