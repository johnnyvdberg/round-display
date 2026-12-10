/* settings.h — user settings in NVS ("knob" namespace), changed from the knob or the setup
 * page (netcfg.c, which runs in the HTTP server's task). The app task picks changes up with
 * settings_take_changes() and applies them. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char     name[25];        /* Bluetooth name, shown in Home Assistant's logs */
    bool     haptics;
    uint16_t sleep_s;         /* screen off after this many idle seconds, 0 = never */
    uint8_t  deep_h;          /* deep sleep after this many hours with the screen off, 0 = never.
                                 Drops the Bluetooth link until the knob is turned (power.h) */
    bool     onboarded;       /* the first-boot setup screen was shown */
    uint8_t  brightness;      /* backlight, percent (BRIGHTNESS_MIN..100) */
    uint8_t  rotation;        /* screen turned clockwise by this many quarter turns, 0-3 */
} settings_t;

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
};

void       settings_load(void);                  /* after nvs_flash_init() */
settings_t settings_get(void);
void       settings_put(const settings_t *s);    /* saves; flags what changed */
void       settings_request(uint32_t req);       /* SET_REQ_* */
uint32_t   settings_take_changes(void);          /* and clears them */
