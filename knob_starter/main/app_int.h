/*
 * app_int.h — what app.c (home, dial, energy, car, menu, link) and group.c (the curtains and lights
 * screens) share. App task only, like everything in app.h but the app_on_* callbacks.
 */
#pragma once
#include <stddef.h>
#include "app.h"
#include "ui.h"
#include "targets.h"

#define SEND_EVERY_MS      150   /* at most ~7 "set" messages per second while turning */
#define LIGHT_GAP_MS       100   /* per light in one "set": a Hue bridge takes ~10 light
                                    commands a second, so 3 lights dimmed together: 300 ms */
#define COVER_SETTLE_MS    400   /* curtains: sent once the knob rests this long, so a motor
                                    isn't started and reversed for every detent on the way */
#define LIGHT_SETTLE_MS    300   /* lights: sent once the knob rests this long ... */
#define LIGHT_EVERY_MS    1000   /* ... or this long after the last, on a long turn: a light fades
                                    to each level itself (Home Assistant's transition), it isn't
                                    stepped through every one on the way */
#define ADOPT_AFTER_MS    2000   /* a state from HA replaces the knob's value once it rests */
#define DEMO_MS_PER_STEP    60   /* demo devices: "actual" follows at ~17 steps/s */
#define REPEAT_AFTER_MS    700   /* the last "set" of a quick run of them goes out once more */

bool app_light_due(uint32_t now, uint32_t last_turn_ms);   /* a light's new level may go out */

#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define ABS(a)     ((a) < 0 ? -(a) : (a))

/* menu item ids besides the devices' slots (and UI_MENU_SETTINGS) */
#define APP_MENU_ENERGY (-3)
#define APP_MENU_COVERS (-4)
#define APP_MENU_LIGHTS (-5)
#define APP_MENU_RADAR  (-8)
#define APP_MENU_CAR    (-9)

/* app.c */
extern int app_room;                 /* room on the home screen */
extern int app_sel;                  /* device the knob drives on the dial or a ring, -1 = none */
extern int app_cmd;                  /* its commanded step index (the knob's value) */
extern bool app_at_limit;            /* pushing against an end: one bump, not one per detent */
extern uint32_t app_last_turn_ms;

typedef struct { uint8_t icon; const char *group, *on; } app_kind_t;
extern const app_kind_t APP_KIND[DOM_COUNT];

void        app_hit_limit(void);
plat_haptic_t app_tick_feel(uint32_t dt_ms);          /* PLAT_TICK, _MED or _FAST by speed */
bool        app_passes(int from, int to, int mark);   /* moving from -> to reaches or crosses mark */
int         app_accel(uint32_t dt_ms, int steps);
bool        app_dial_step(int delta, uint32_t dt_ms);   /* app_cmd one detent; false at an end */
void        app_flush_send(void);    /* a turn not sent yet goes out now */
bool        app_may_send(uint32_t now);
bool        app_send(const char *msg, int lights);      /* paced: lights in the message */
void        app_remember(int slot);  /* the device home's tap opens in its room */
void        app_refresh_home(void);
const char *app_cover_word(const target_t *t);
void        app_count_text(int on, int n, int dom, char *buf, size_t size);
void        app_demo_state(target_t *t);
ui_view_t   app_view(void);

/* group.c: the room's covers (rings, presets) or lights (brightness, scenes) on one screen */
bool group_has(int dom);                       /* DOM_COVER and DOM_LIGHT have one */
bool group_list(int count);                    /* a new device list: forget the goals */
void group_open(int dom, int room, int slot);  /* slot: the cover to give the knob, -1 = all */
void group_knob(int delta, uint32_t dt_ms);
void group_ring(int k);
bool group_tap(void);                          /* a press anywhere on the screen: the ring's action */
bool group_state(int slot);                    /* a state came in; true if the screen shows it */
bool group_expire(uint32_t now);               /* goals nothing ended; true if the screen shows one */
void group_update(void);                       /* collect again and redraw (screen up) */
void group_menu_item(int dom, ui_menu_item_t *it);
void group_send(uint32_t now);                 /* goals out as the link takes them */
void group_demo(uint32_t now);                 /* demo devices move to their goals */
bool group_busy(bool sending);                 /* goals to send (sending) or moving (demo) */
