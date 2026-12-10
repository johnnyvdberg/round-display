/*
 * app.h — what the knob does. Home is a summary of one room: turn to go through the rooms,
 * tap to open the room's device. On a device: turn to set it, tap to go home. A long press
 * on either opens the radial menu (the room's devices and Settings) under the finger.
 * Values go to and from Home Assistant (link.h, targets.h). Shared by the firmware (main.c)
 * and the web preview (preview/port.c), which provide the plat_* functions.
 *
 * app_knob(), app_tick() and app_home() run in the app task. The app_on_* functions are the
 * ui.c callbacks: they run in the LVGL task with the display lock held (it is recursive) and
 * hand anything that changes the app's state to the app task.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

void app_init(void);                          /* after ui_create(), display lock not held */
void app_knob(int delta, uint32_t dt_ms);     /* one detent */
void app_tick(void);                          /* every loop: link traffic, send pacing, demo */
bool app_busy(void);                          /* something is moving: poll faster */
void app_wake(void);                          /* the screen woke up: the screen it showed, redrawn */

void app_on_tap(void);
void app_on_ring(int k);
void app_on_menu(void);
void app_on_menu_hover(int id);
void app_on_menu_pick(int id);
void app_go_home(void);                       /* back to the room from a device, energy or the menu */

/* provided by the platform */
typedef enum { PLAT_TICK, PLAT_TICK_FAST, PLAT_LIMIT, PLAT_SELECT } plat_haptic_t;
uint32_t plat_ms(void);
bool     plat_lock(void);
void     plat_unlock(void);
void     plat_haptic(plat_haptic_t h);
void     plat_poke(void);                     /* wake the app task: a request is waiting */
void     plat_home(double lat, double lon);   /* Home Assistant's home: keep it for the radar */
void     plat_radar(void);                    /* the Radar item: restart into the radar */
