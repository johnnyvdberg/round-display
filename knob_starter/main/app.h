/*
 * app.h — what the knob does. Home is a row of covers, one per category (the room's lights,
 * climate, curtains and other devices, then Energy, the car, the radar, the settings): turn to
 * go through them, tap to open one, swipe sideways for the next room. Inside: turn to set it
 * or to page, tap to come back to its cover. A long press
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
#include <stddef.h>
#include <stdint.h>

void app_init(void);                          /* after ui_create(), display lock not held */
void app_knob(int delta, uint32_t dt_ms);     /* one detent */
void app_tick(void);                          /* every loop: link traffic, send pacing, demo */
bool app_busy(void);                          /* something is moving: poll faster */
bool app_sending(void);                       /* something waits to go to Home Assistant */
void app_wake(void);                          /* the screen woke up: the screen it showed, redrawn */
void app_sleep(void);                         /* the screen went off: Home Assistant may hold its news */
void app_home_radar(void);                    /* back from the radar: home on the Radar cover */

void app_on_tap(void);
void app_on_back(void);
void app_set_wake_home(bool home);   /* after the screen slept: home, or (false) the screen it showed */
/* Debug > Demo mode: the demo rooms, whatever Home Assistant has; nothing goes to it but the
 * knob's own news (hello, battery, screen). Any task; before app_init() it is how the knob starts. */
void app_set_demo(bool on);
bool app_demo(void);
void app_on_ring(int k);
void app_on_wish(void);                       /* the chargers page's bell: the charge wish */
void app_on_swipe(int dir);                   /* home: +1 the next room, -1 the one before */
void app_on_menu(void);
void app_on_menu_hover(int id);
void app_on_menu_pick(int id);
void app_go_home(void);                       /* back to the room from a device, energy or the menu */

/* provided by the platform */
/* What the user should feel. The platform maps each to an effect (main.c: DRV2605 ROM). */
typedef enum {
    PLAT_TICK,          /* a value changed by one detent, turned slowly */
    PLAT_TICK_MED,      /* ... turned at medium speed: a bit lighter */
    PLAT_TICK_FAST,     /* ... spun fast: lighter still */
    PLAT_NAV,           /* moved through things (rooms, pages, menu items), nothing changed */
    PLAT_MARK,          /* a value crossed a landmark: 50 %, a whole degree, a cover preset */
    PLAT_LIMIT,         /* reached an end */
    PLAT_LIMIT_AGAIN,   /* turned further into an end (or there's nothing to turn through) */
    PLAT_SELECT,        /* focus moved: a ring picked, a device opened */
    PLAT_ACTION,        /* something was sent: a scene or cover preset chosen */
    PLAT_MENU,          /* the long press that opens the menu */
    PLAT_ALERT,         /* Home Assistant wants attention: a message, "find my knob" */
} plat_haptic_t;
uint32_t plat_ms(void);
bool     plat_lock(void);
void     plat_unlock(void);
void     plat_haptic(plat_haptic_t h);
void     plat_poke(void);                     /* wake the app task: a request is waiting */
void     plat_home(double lat, double lon);   /* Home Assistant's home: keep it for the radar */
void     plat_radar(void);                    /* the Radar item: restart into the radar */
void     plat_wake_screen(void);              /* Home Assistant wants the screen on (a message) */
void     plat_update(void);                   /* restart into the update screen and install */
int      plat_battery(bool *ext, bool *charging);   /* 0-100 %, -1 = not known yet */
const char *plat_version(void);               /* the firmware's version, "v1.2.3" */
const char *plat_boot(void);                  /* this boot: "<random token> <why it started>", for hello */
/* The last device list, kept for a cold boot (targets_snapshot): at most PLAT_LIST_MAX bytes.
 * save: n = 0 forgets it; false if it couldn't be kept. load: its length, 0 = none. */
#define PLAT_LIST_MAX 6144              /* ~60 bytes a device: ~95 devices; NVS is 24 KB in all */
bool     plat_list_save(const char *buf, size_t n);
size_t   plat_list_load(char *buf, size_t cap);
