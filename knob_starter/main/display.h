/* display.h — backlight, ST77916 QSPI panel, LVGL 8.4 port with touch input. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t display_start(void);              /* panel + LVGL + LVGL task */
bool      display_lock(int timeout_ms);     /* -1 = wait forever. Wrap every lv_* call. */
void      display_unlock(void);
void      display_set_backlight(uint8_t duty); /* 0..255 */
/* Call once after building the first screen: backlight turns on when it has been drawn.
 * The duty given here is also the level restored by display_wake(). */
void      display_show(uint8_t duty);

/* Panel sleep (~0.03 mA) + backlight off. LVGL stops rendering; panel RAM keeps the image.
 * Do not call with the LVGL lock held. */
void      display_sleep(void);
void      display_wake(void);
bool      display_is_asleep(void);

/* Running totals since boot: refresh cycles flushed, pixels sent, TE sync active. */
void      display_stats(uint32_t *frames, uint32_t *pixels, bool *te_synced);
