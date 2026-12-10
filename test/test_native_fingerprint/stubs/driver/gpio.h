#pragma once
// Just enough for util.h's pinMode/digitalRead/digitalWrite inlines to compile.
#include <cstdint>
typedef int gpio_num_t;
typedef struct {
    uint64_t pin_bit_mask;
    int mode, pull_up_en, pull_down_en, intr_type;
} gpio_config_t;
enum { GPIO_MODE_INPUT = 1, GPIO_MODE_OUTPUT = 2, GPIO_PULLUP_DISABLE = 0, GPIO_PULLUP_ENABLE = 1,
       GPIO_PULLDOWN_DISABLE = 0, GPIO_PULLDOWN_ENABLE = 1, GPIO_INTR_DISABLE = 0 };
inline int gpio_config(const gpio_config_t *) { return 0; }
inline int gpio_get_level(gpio_num_t) { return 0; }
inline int gpio_set_level(gpio_num_t, uint32_t) { return 0; }
