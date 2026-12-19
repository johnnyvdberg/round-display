/* fake.h — the knob's platform, screens and Bluetooth link for the host tests (fake.c). */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "ui.h"
#include "app.h"

extern uint32_t fake_now;                 /* plat_ms() */
extern ui_view_t fake_view;
extern bool fake_connected, fake_lost;
extern bool fake_hurry;                  /* what the app last told link_hurry() */
extern bool fake_lock_ok;                 /* false: plat_lock() times out */
extern int fake_unlocked;                 /* ui_* calls made without the display lock */
extern bool fake_finger;                  /* a long press still down: ui_menu_show shows */
extern char fake_status[64];
extern int fake_menu_count;               /* items of the last menu shown, -1 = none */
extern ui_menu_item_t fake_menu[UI_MENU_LIMIT];
extern ui_car_t fake_car;                 /* the last ui_set_car */
extern int fake_car_page;                 /* the last ui_show_car, -1 = none */
extern int fake_screen_woken, fake_updates, fake_soc;   /* plat_wake_screen, plat_update, plat_battery */
extern bool fake_ext, fake_charging;
extern int fake_haptic;                   /* the last plat_haptic_t felt, -1 = none */

extern double fake_home_lat, fake_home_lon;   /* plat_home() */
extern int fake_radar;                    /* plat_radar() calls */
extern ui_cover_t fake_cover;             /* the last ui_set_cover */
extern int fake_cover_dots_changes;
extern char fake_list[PLAT_LIST_MAX + 1];      /* the list kept for a cold boot (plat_list_save) */
extern size_t fake_list_n;
extern int fake_list_saves;       /* ui_set_cover calls with another dot count */
extern int fake_settings;                 /* ui_open_settings() calls */
extern bool fake_play;                    /* the playground is on screen (ui_play_active) */
extern ui_play_mode_t fake_play_mode;
extern ui_play_t fake_play_shown;         /* the last ui_play_show */
extern int fake_play_shows;

void fake_reset(void);
void fake_ha(const char *lines);          /* a write from Home Assistant, '\n' between lines */
extern void (*fake_on_recv)(void);    /* once, as the next line is read: input from another task */
const char *fake_sent(void);              /* the next message the knob sent, NULL if none */
void fake_clear_sent(void);
