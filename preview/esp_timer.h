/* esp_timer.h for the web preview: the radar's clock is LVGL's tick (port.c) */
#pragma once
#include <stdint.h>
int64_t esp_timer_get_time(void);
