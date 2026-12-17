/* settings.h — user settings in NVS ("knob" namespace), changed from the knob or the setup
 * page (netcfg.c, which runs in the HTTP server's task). The app task picks changes up with
 * settings_take_changes() and applies them. Safe from any task: settings_put() writes NVS
 * through flash_safe_run() (flash_safe.h), so a task with its stack in PSRAM may call it. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "feel.h"

typedef struct {
    char     name[25];        /* Bluetooth name, shown in Home Assistant's logs */
    bool     haptics;
    uint16_t sleep_s;         /* screen off after this many idle seconds, 0 = never */
    uint8_t  deep_h;          /* deep sleep after this many hours with the screen off, 0 = never.
                                 Drops the Bluetooth link until the knob is turned (power.h) */
    bool     onboarded;       /* the first-boot setup screen was shown */
    /* the radar's centre: the setup page's, if set, else Home Assistant's home ("H") */
    bool     home_set;
    int32_t  home_lat, home_lon;     /* microdegrees */
    bool     ha_home;
    int32_t  ha_lat, ha_lon;
    char     radar_centre[5];  /* the airport the radar was last centred on ("" home) */
    uint8_t  brightness;      /* backlight, percent (BRIGHTNESS_MIN..100) */
    uint8_t  rotation;        /* screen turned clockwise by this many quarter turns, 0-3 */
    /* the radar's Layers and Settings rings (radar_prefs_t) */
    uint8_t  radar_layers;    /* bit per layer */
    uint8_t  radar_flags;     /* RADAR_SHOW_* */
    uint8_t  radar_limit;     /* aircraft limit preset, 0..RADAR_LIMITS-1 */
    uint8_t  radar_motion;    /* RADAR_MOTION_RATE: 20, 30, 60 moves a second (0-2); RADAR_MOTION_FINE */
    uint8_t  palette;         /* the screen's colours: palette.h's palette_all[] */
    bool     rooms;           /* room names on the home screen's titles */
    bool     wake_home;       /* after the screen slept: home (true), or the screen it showed */
    uint16_t feel[FEEL_N];    /* Settings > Knob feel: feel.h's tunables */
    bool     demo;            /* Debug > Demo mode */
} settings_t;

enum { RADAR_SHOW_STATUS = 1, RADAR_SHOW_FPS = 2, RADAR_SHOW_ZOOM = 4 };
enum { RADAR_MOTION_RATE = 3, RADAR_MOTION_FINE = 4 };

#define BRIGHTNESS_MIN  5
#define BRIGHTNESS_STEP 5

enum {
    SET_CHG_NAME    = 1 << 0,
    SET_CHG_HAPTICS = 1 << 1,
    SET_CHG_SLEEP   = 1 << 2,
    SET_REQ_FORGET  = 1 << 3,  /* forget the Bluetooth proxy */
    SET_REQ_REBOOT  = 1 << 4,
    SET_CHG_DEEP    = 1 << 5,
    SET_CHG_DISPLAY = 1 << 6,  /* brightness or rotation */
    SET_CHG_FEEL    = 1 << 7,  /* knob feel (feel.h) */
};

void       settings_load(void);                  /* after nvs_flash_init() */
settings_t settings_get(void);
bool       settings_put(const settings_t *s);    /* saves; flags what changed. false: not saved
                                                    (kept in RAM until the next restart) */
void       settings_request(uint32_t req);       /* SET_REQ_* */
uint32_t   settings_take_changes(void);          /* and clears them */
void       settings_ha_home(double lat, double lon);   /* saved when it moved (~10 m) */
bool       settings_radar_home(double *lat, double *lon);   /* false: no home known */
void       settings_radar_centre(const char *ident);        /* saved when it changed; "" home */
void       settings_radar_prefs(uint8_t layers, uint8_t flags, uint8_t limit, uint8_t motion);   /* saved when changed */
/* The last device list from Home Assistant, for a cold boot (app.h, plat_list_*): its own NVS
 * namespace, written only when the list's layout changed. */
bool       settings_list_save(const char *buf, size_t n);   /* n = 0: forget it */
size_t     settings_list_load(char *buf, size_t cap);
