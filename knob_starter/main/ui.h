/* ui.h — the knob's screens: the room summary (home), the value dial for one device, the
 * radial menu (a long press anywhere on either, slide to an item, lift), and the settings,
 * Wi-Fi setup (QR code) and USB drive screens. Call ui_* only while holding display_lock().
 *
 * Look: black glass in a bright red housing, so one cool accent (teal) against warm whites
 * and greys; Jost (geometric, light weights for numbers). No gesture hints on screen. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Menu items: the devices of a room and Settings. */
typedef enum { UI_ICON_LIGHT, UI_ICON_COVER, UI_ICON_FAN, UI_ICON_MEDIA, UI_ICON_CLIMATE,
               UI_ICON_NUMBER, UI_ICON_OTHER, UI_ICON_SETTINGS } ui_icon_t;
#define UI_MENU_MAX      8
#define UI_MENU_SETTINGS (-2)       /* id of the Settings item: ui.c opens the settings itself */

typedef struct {
    int16_t id;                     /* passed back to on_menu_pick */
    uint8_t icon;                   /* ui_icon_t */
    char label[16];
    char value[12];                 /* while the finger is on it: "70", unit "%", "open" */
    char unit[8];
    char state[16];
} ui_menu_item_t;

typedef struct {
    void (*on_tap)(void);             /* tap on home: open a device; on the dial: home */
    void (*on_ring)(int k);           /* curtains: tap on ring k */
    void (*on_menu)(void);            /* long press: the app answers with ui_menu_show() */
    void (*on_menu_hover)(int id);    /* the finger moved onto an item (haptic tick) */
    void (*on_menu_pick)(int id);     /* lifted on a device item */
    bool (*toggle_haptics)(void);     /* settings button; returns the new state */
    bool (*haptics_on)(void);
    void (*on_welcome_done)(void);    /* the first-boot setup screen was closed */
} ui_cb_t;

void ui_create(const ui_cb_t *cb);

/* ------------------------------------------------------------- home ----
 * Room name, one big number (a room temperature, or how many devices are on) and up to
 * UI_ROWS lines "Lights   2 of 3 on". */
#define UI_ROWS 3
typedef struct {
    char room[28];
    char value[12], unit[12];
    char sub[40];                     /* accent line under the number: "heating to 22°" */
    int  rows;
    struct { char key[20]; char val[40]; } row[UI_ROWS];
} ui_room_t;

void ui_show_home(void);
void ui_set_room(const ui_room_t *r);   /* also while hidden: it shows when switched to */

/* What has the user's attention: the knob and a tap act on HOME or DIAL only. */
typedef enum { UI_VIEW_HOME, UI_VIEW_DIAL, UI_VIEW_COVERS, UI_VIEW_MENU, UI_VIEW_OTHER } ui_view_t;
ui_view_t ui_view(void);
/* The screen woke up: close the menu and settings (setup and USB drive stay), show home. */
void ui_wake(void);

/* ------------------------------------------------------------- dial ----
 * Values are step indexes 0..steps; the text is the number without its unit ("21.5").
 *   ui_set_value:  commanded, what the knob asks for (big number, dim stripes)
 *   ui_set_actual: what the device reports (bright stripes, "now 21" while it differs);
 *                  index -1 = unknown
 *   ui_set_state:  the line under the number when nothing is moving ("open", "paused") */
void ui_show_dial(void);
void ui_set_target(const char *room, const char *name, const char *unit, int steps);
void ui_set_value(int index, const char *text);
void ui_set_actual(int index, const char *text);
void ui_set_state(const char *text);
void ui_flash_limit(void);

/* --------------------------------------------------------- curtains ----
 * The covers of a room as nested rings, the first one outermost (up to UI_RINGS). The lit
 * part of a ring is how far that cover is open: it grows from the right end of the arc
 * towards the left, because turning left opens. sel is the ring the knob drives, -1 = all of
 * them. Positions are 0..100.
 *   ui_covers_set:     room, the rings' names, the selected ring
 *   ui_covers_ring:    what ring k's cover reports, and where it was sent (-1 = nowhere)
 *   ui_covers_text:    big = a preset name, or "" for value with a % sign; state = accent line
 *   ui_covers_presets: the presets in the ring's gap, most open first; current -1 = none
 * A tap on a ring calls on_ring(k), anywhere else on_tap. */
#define UI_RINGS 3
void ui_show_covers(void);
void ui_covers_set(const char *room, const char *const *names, int rings, int sel);
void ui_covers_ring(int k, int actual, int goal);
void ui_covers_text(const char *name, const char *big, const char *value, const char *state);
void ui_covers_presets(const char *const *names, int count, int current);

/* ------------------------------------------------------------- menu ----
 * Called from on_menu (the long press). The item under the finger is lit; lifting on a
 * device calls on_menu_pick, on Settings opens the settings, in the middle closes it. */
void ui_menu_show(const char *room, const ui_menu_item_t *items, int count);

/* ------------------------------------------------------ status line ----
 * Bottom of the screen: Bluetooth, battery. ui_set_status() replaces it for a few seconds. */
typedef enum { UI_LINK_NONE, UI_LINK_DOWN, UI_LINK_UP } ui_link_t;
void ui_set_link(ui_link_t state);    /* Bluetooth icon: hidden, grey, accent */
void ui_set_battery(int soc, bool usb, bool charging);   /* soc < 0: hidden */
void ui_set_status(const char *text);
void ui_set_fps(const char *text);    /* shown during the stress test */
bool ui_stress_running(void);

/* Settings (the menu's Settings item): Wi-Fi & setup, USB drive, haptics, stress test. */
void ui_open_settings(void);

/* Wi-Fi setup / configuration with QR codes (netcfg.h). welcome = first-boot wording. */
void ui_open_network(bool welcome);

/* USB drive mode (usbdisk.h) for a settings button: starts it and shows a full screen with
 * the state and a Done button (Done restarts the knob). Call from an LVGL event callback.
 * Returns false, with the reason on the status line, if it cannot start (no SD card, or
 * BOARD_USB_DISK is 0). */
bool ui_open_usb_drive(void);
