#pragma once
#include <cstdint>
inline uint32_t esp_get_free_heap_size(void) { return 200000; }
void esp_restart(void);  // defined by the test: fails it
