/*
 * app.h — what the knob does: turn to set the selected device, tap to pick another one,
 * values to and from Home Assistant (link.h, targets.h). Shared by the firmware (main.c)
 * and the web preview (preview/port.c), which provide the plat_* functions.
 *
 * app_knob() and app_tick() run in the app task. app_open_picker() and app_select() are
 * called by ui.c from LVGL callbacks (display lock held; it is recursive).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

void app_init(void);                          /* after ui_create(), display lock not held */
void app_knob(int delta, uint32_t dt_ms);     /* one detent */
void app_tick(void);                          /* every loop: link traffic, send pacing, demo */
bool app_busy(void);                          /* something is moving: poll faster */
void app_open_picker(void);
void app_select(int slot);

/* provided by the platform */
typedef enum { PLAT_TICK, PLAT_TICK_FAST, PLAT_LIMIT, PLAT_SELECT } plat_haptic_t;
uint32_t plat_ms(void);
bool     plat_lock(void);
void     plat_unlock(void);
void     plat_haptic(plat_haptic_t h);
