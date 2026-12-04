/* display.h — backlight, ST77916 QSPI panel, LVGL 8.4 port with touch input. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t display_start(void);              /* panel + LVGL + LVGL task */
bool      display_lock(int timeout_ms);     /* -1 = wait forever. Wrap every lv_* call. */
void      display_unlock(void);
void      display_set_backlight(uint8_t duty); /* 0..255 */
/* Call once after building the first screen: backlight turns on when it has been drawn. */
void      display_show(uint8_t duty);
