/* ui.h — the knob's screens: the covers (home), the value dial for one device, the
 * radial menu (a long press anywhere on either, slide to an item, lift), and the settings,
 * Wi-Fi setup (QR code) and USB drive screens. Call ui_* only while holding display_lock().
 *
 * Look: black glass in a bright red housing, so one cool accent (teal) against warm whites
 * and greys; Jost (geometric, light weights for numbers). No gesture hints on screen. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Menu items: the devices of a room and Settings. */
typedef enum { UI_ICON_LIGHT, UI_ICON_COVER, UI_ICON_FAN, UI_ICON_MEDIA, UI_ICON_CLIMATE,
               UI_ICON_NUMBER, UI_ICON_OTHER, UI_ICON_ENERGY, UI_ICON_SETTINGS, UI_ICON_RADAR,
               UI_ICON_CAR } ui_icon_t;
#define UI_MENU_LIMIT    16         /* segments on the ring, Settings included: past 8 they
                                       show only their icon (the middle names the one lit) */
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
    void (*on_tap)(void);             /* tap on home: open the cover's category; on the curtains or
                                         lights: what a ring did (scenes, one curtain alone) */
    void (*on_back)(void);            /* long press away from home: home (on home: the menu) */
    void (*on_swipe)(int dir);        /* a swipe sideways: +1 to the left (the next room), -1 right */
    void (*on_ring)(int k);           /* curtains: ring k alone (no longer from the screen: on_tap) */
    void (*on_wish)(void);            /* chargers: tap on the bell (the charge wish) */
    void (*on_menu)(void);            /* long press: the app answers with ui_menu_show(),
                                         from its own task, while the finger stays down */
    void (*on_menu_hover)(int id);    /* the finger moved onto an item (haptic tick) */
    void (*on_menu_pick)(int id);     /* lifted on a device item */
    bool (*toggle_haptics)(void);     /* settings button; returns the new state */
    bool (*haptics_on)(void);
    bool (*toggle_rooms)(void);       /* settings button: room names on the home screen; new state */
    bool (*rooms_on)(void);
    bool (*toggle_wake_home)(void);   /* settings button: after sleep, home or the last screen; new state */
    bool (*wake_home_on)(void);
    bool (*toggle_demo)(void);        /* Debug: demo mode (kept across restarts); the new state */
    bool (*demo_on)(void);
    int  (*brightness)(int delta);    /* Display screen: knob detents (0 = read); returns percent */
    int  (*rotation)(int delta);      /* likewise, quarter turns clockwise; returns 0-3 */
    int  (*palette)(int set);         /* Display > Colours: the saved palette (set < 0), or save `set`
                                         and restart to show it everywhere (palette.h) */
    void (*feel_save)(void);          /* Knob feel: Done (the values, feel.h, are already in use) */
    void (*on_welcome_done)(void);    /* the first-boot setup screen was closed */
    void (*on_update)(void);          /* Settings -> Update: restart into the update screen */
    bool (*touch_log)(bool toggle);   /* Debug: flip the console's touch log (or just read it); its
                                         state. NULL: no console, no such row */
} ui_cb_t;

void ui_create(const ui_cb_t *cb);

/* ------------------------------------------------------------- home ----
 * Covers, one per category, the knob turning through them (app.c): the room's lights, its
 * thermostat, its curtains, each of its other devices, then Energy, the car, the radar and the
 * settings. A cover is the category's first glance: a caps title ("LIVING ROOM · LIGHTS"), one
 * big number, a line under it, and the dial's ring of stripes; the dots in the ring's gap say
 * which cover of how many. The radar's cover is a still of the scope (images/radar_cover.c),
 * the settings' the knob itself (battery, firmware, debugging), neither with a ring. */
typedef enum { UI_COVER_RING, UI_COVER_RADAR, UI_COVER_KNOB } ui_cover_look_t;
typedef enum { UI_LINE_MUTED, UI_LINE_ACCENT, UI_LINE_LIMIT } ui_line_color_t;
#define UI_COVER_DOTS 12            /* past this many covers the dots stop at the last */
typedef struct {
    uint8_t look;                     /* ui_cover_look_t */
    char title[40];                   /* shown in caps */
    char value[12], unit[12];         /* the big number: "60" "%", "Off", "21.5" "°" */
    char line[40];                    /* under it: "3 of 4 on", "heating to 22°" */
    uint8_t line_color;               /* ui_line_color_t */
    char sub[40];                     /* a second, muted line: "Firmware v1.4.0" */
    char flag[40];                    /* a coral line, for what needs a look: "Unlocked · trunk open" */
    /* UI_COVER_RING: stripes lit to on (0-1000), dim to dim (>= on), the rest grey; mark: one
     * white stripe (0-1000, -1 none); limit: the lit stripes coral, not teal */
    int16_t on, dim, mark;
    bool limit;
    bool pulse;                       /* the stripes from on to dim pulse (the car charging) */
    bool car;                         /* the car's: the line and a row of chips as on the car page,
                                         from ui_set_car (line, sub and flag are not used) */
    uint8_t dots, dot;                /* how many covers, and which this is */
} ui_cover_t;

void ui_show_home(void);
void ui_set_cover(const ui_cover_t *c);   /* also while hidden: it shows when switched to. The
                                             knob's cover fills in the battery and debugging itself */

/* What has the user's attention: the knob and a tap act on HOME or DIAL only. */
typedef enum { UI_VIEW_HOME, UI_VIEW_DIAL, UI_VIEW_COVERS, UI_VIEW_ENERGY, UI_VIEW_CAR, UI_VIEW_MENU, UI_VIEW_OTHER } ui_view_t;
ui_view_t ui_view(void);
/* The screen woke up: close the menu and settings (setup and USB drive stay), show home. */
void ui_wake(void);              /* the screen woke: the menu closes, the rest stays as it was */

/* ------------------------------------------------------------- dial ----
 * Values are step indexes 0..steps; the text is the number without its unit ("21.5").
 *   ui_set_value:  commanded, what the knob asks for (big number, dim stripes)
 *   ui_set_actual: what the device reports (bright stripes, "now 21" while it differs);
 *                  index -1 = unknown
 *   ui_set_state:  the line under the number when nothing is moving ("open", "paused") */
void ui_show_dial(void);
void ui_set_target(const char *name, const char *unit, int steps);
void ui_set_value(int index, const char *text);
void ui_set_actual(int index, const char *text);
void ui_set_state(const char *text);
void ui_flash_limit(void);

/* ------------------------------------------------- curtains, lights ----
 * The covers of a room as nested rings, the first one outermost (up to UI_RINGS). The lit
 * part of a ring is how far that cover is open: it grows from the right end of the arc
 * towards the left, because turning left opens. sel is the ring the knob drives, -1 = all of
 * them. Positions are 0..100.
 *   ui_covers_set:     the rings' names, the selected ring
 *   ui_covers_ring:    what ring k's cover reports, and where it was sent (-1 = nowhere)
 *   ui_covers_text:    big = a preset name, or "" for value with a % sign; state = accent line
 *   ui_covers_presets: the presets the knob steps through, most open first: a column of
 *                      pills in the middle, the current one lit (count 0 or current -1: none,
 *                      the text shows)
 *   ui_covers_fill:    from_left = the lights' screen: one ring, the brightness, lit from the
 *                      left end like the dial; the presets are Off and the room's scenes
 * A press anywhere calls on_tap: the app does what a ring did (on_ring(k) is the app's, kept for
 * the console and tests). */
#define UI_RINGS 3
void ui_show_covers(void);
void ui_covers_set(const char *const *names, int rings, int sel);
void ui_covers_ring(int k, int actual, int goal);
void ui_covers_text(const char *name, const char *big, const char *value, const char *state);
void ui_covers_presets(const char *const *names, int count, int current);
void ui_covers_fill(bool from_left);

/* ----------------------------------------------------------- energy ----
 * The house's energy on three pages, the knob turns between them:
 *   UI_EN_FLOW   power now between the grid, solar, the battery and the house, like Home
 *                Assistant's energy page: dots run along the lines the way the power goes,
 *                faster the more there is
 *   UI_EN_NOW    what the house uses now; the ring shows where it comes from
 *   UI_EN_TODAY  what it used today; the ring shows how much of that it made itself
 *   UI_EN_GAS    gas today; the ring is full at an average day this month
 * Power in W (grid > 0: from the grid; battery > 0: discharging), energy in Wh, gas in litres
 * (rate: litres per hour). The app shows only the pages it has data for. */
typedef enum { UI_EN_FLOW, UI_EN_NOW, UI_EN_TODAY, UI_EN_GAS, UI_EN_PAGES } ui_en_page_t;
typedef struct {
    bool has_power, has_solar, has_battery, has_day, has_gas, has_gas_rate, has_gas_avg;
    int grid, solar, battery, home;
    int day_in, day_out, day_solar, day_home;
    int gas_day, gas_rate, gas_avg;
} ui_energy_t;
void ui_show_energy(int page);
void ui_set_energy(const ui_energy_t *e);
/* "640 W", "1.24 kW", "12.5 kW"; num and unit apart for the big number */
void ui_format_power(int w, char *num, size_t n, const char **unit);

/* -------------------------------------------------------------- car ----
 * The car and the public chargers near home, pages the knob turns between:
 *   UI_CAR_CAR       what it does in caps ("PARKED"), the range big, the charge and its limit
 *                    under it, then a row: what needs a look first (coral: unlocked, open, a low
 *                    tyre), the chargers' free spots (not while plugged in), the lock, the
 *                    inside temperature, sentry; the car's picture at the
 *                    bottom. Ring: bright to the charge, dim to the limit. Charging: "CHARGING"
 *                    with a bolt, "64 % -> 80 %", the power instead of the row, and on the ring
 *                    the stretch from the charge to the limit pulses, the limit a white stripe
 *   UI_CAR_CLIMATE   the temperature inside, big; outside below; climate on or off. Ring: a
 *                    scale from -10 to 40 °C, lit up to inside (bright while the climate runs),
 *                    a white stripe at outside
 *   UI_CAR_SECURITY  the car from above, as the tyres: each door on its side (open: coral and
 *                    swung out), the frunk and trunk at its ends, the lock in the middle; a word
 *                    at each corner, and the lock, windows and sentry below. Ring: a piece at
 *                    each door, the frunk at the top, teal closed, coral open
 *   UI_CAR_TYRES     the car from above, a pressure at each corner (coral: low). Ring: a
 *                    piece at each corner, teal or coral
 *   UI_CAR_CHARGERS  a ring per charger (outer first), a piece per spot: thick and lit when
 *                    free, thin and grey in use; the big number is the first charger's free
 *                    spots; the bell is the charge wish (lit and ringing: on; crossed out: off)
 * A tap on the bell calls on_wish, anywhere else on_tap. */
typedef enum { UI_CAR_CAR, UI_CAR_CLIMATE, UI_CAR_SECURITY, UI_CAR_TYRES, UI_CAR_CHARGERS,
               UI_CAR_PAGES } ui_car_page_t;
#define UI_OPEN_DOORS   1
#define UI_OPEN_WINDOWS 2
#define UI_OPEN_TRUNK   4
#define UI_OPEN_FRUNK   8
#define UI_DOORS    6                 /* front left, front right, rear left, rear right, frunk, trunk */
#define UI_CHARGERS 2
#define UI_SPOTS    4
typedef struct {
    bool has_battery, has_limit, has_range, has_wish;
    int battery, limit;               /* % */
    int range;                        /* km */
    bool wish;
    char line[32];                    /* "Charging · 11 kW", "Parked" */
    char state[16];                   /* "Parked", "Charging", "Driving", "Asleep", "" unknown */
    bool charging, plugged;
    char power[24];                   /* "11 kW", "" unknown */
    int chargers;                     /* 0..UI_CHARGERS */
    struct { int free, total; } charger[UI_CHARGERS];   /* free -1: unknown */
    char name[24];                    /* the first charger's name */
    bool has_inside, has_outside, has_climate;
    int inside, outside;              /* tenths of a °C */
    bool climate;
    bool has_locked, locked, has_sentry, sentry;
    int open;                         /* UI_OPEN_*: what is open */
    int8_t door[UI_DOORS];            /* -1 unknown, 0 closed, 1 open */
    bool has_windows;
    int tyre[4];                      /* front left, front right, rear left, rear right: tenths of a bar, -1 unknown */
    bool tyre_low[4];
} ui_car_t;
void ui_show_car(int page);
void ui_set_car(const ui_car_t *c);

/* ------------------------------------------------------------- menu ----
 * The answer to on_menu (the long press), up to UI_MENU_LIMIT - 1 items besides Settings.
 * False, and nothing shown, if the finger has let go meanwhile. The item under the finger is
 * lit; lifting on a device calls on_menu_pick, on Settings opens the settings, in the middle
 * closes it. */
bool ui_menu_show(const ui_menu_item_t *items, int count);
void ui_menu_request(void);         /* the console: open it without a finger down (app_on_menu next) */
void ui_menu_cancel(void);          /* close it without a pick: its items are out of date */

/* ------------------------------------------------------ status line ----
 * Bottom of the screen: Bluetooth, battery. ui_set_status() replaces it for a few seconds. */
typedef enum { UI_LINK_NONE, UI_LINK_DOWN, UI_LINK_UP } ui_link_t;
void ui_set_link(ui_link_t state);    /* Bluetooth icon: hidden, grey, accent */
void ui_set_battery(int soc, bool usb, bool charging);   /* soc < 0: hidden */
void ui_set_status(const char *text);
void ui_set_fps(const char *text);    /* shown with Debug > FPS counter or the stress test */
bool ui_fps_wanted(void);             /* either is on: worth counting and logging */
bool ui_stress_running(void);
void ui_stress_set(bool on);

/* The serial console (console.c): the screen's name ("home", "energy", "car", "settings", "wifi",
 * ...), and closing the full screens (settings, Wi-Fi: that turns Wi-Fi off). Lock held. */
const char *ui_screen_name(void);
const char *ui_list_lit(void);        /* Settings, Debug: the lit row's text; else NULL */
void ui_close_screens(void);
/* Set by the console's touchlog: called whenever the menu's lit segment changes (-1 = none). */
extern void (*ui_hover_trace)(int k, const char *label);

/* Settings (the menu's Settings item): Wi-Fi & setup, display, knob feel, USB drive, haptics, update and
 * Debug. A list scrolled with the knob or a finger; a tap picks. */
void ui_open_settings(void);
/* Debug (Settings > Debug): demo mode (kept), fps counter, stress test, touch log (off at every start). */
void ui_open_debug(void);
/* Display: brightness and rotation, set with the knob (tap one to choose which). */
void ui_open_display(void);
/* Knob feel: the tunables of feel.h, one at a time: the knob changes it, in use at once; arrows
 * pick another; Done saves; Try it opens the playground. */
void ui_open_feel(void);

/* The playground (Knob feel > Try it): a dial that goes nowhere, to feel the settings. The app
 * turns it like a real one (acceleration, the wait before a "set") and shows what would go
 * out. ui_play_active: the playground is on screen, with what it imitates; gen changes when
 * it opens and when the kind is changed, so the app starts afresh. Lock held. */
typedef struct { int gen, steps; bool cover; } ui_play_mode_t;
typedef struct {
    int value;        /* 0..steps */
    int step;         /* the last detent moved this many steps */
    int rate;         /* detents a second, 0 = slow */
    bool waiting;     /* turned since the last "set": it goes out when the knob rests */
    int sent;         /* the last value that would have gone out, -1 none */
    int clicks;       /* detents it took */
    int turn_ms;      /* from the first detent to the last */
    int wait_ms;      /* then how long it waited for the knob to rest */
} ui_play_t;
bool ui_play_active(ui_play_mode_t *m);
void ui_play_show(const ui_play_t *p);

/* A knob turn for a full screen that takes it (Display, Settings, Debug, Knob feel). UI_KNOB_NONE: not for the UI. */
typedef enum { UI_KNOB_NONE, UI_KNOB_MOVED, UI_KNOB_LIMIT } ui_knob_t;
ui_knob_t ui_knob(int delta);

/* Wi-Fi setup / configuration with QR codes (netcfg.h). welcome = first-boot wording. */
void ui_open_network(bool welcome);

/* USB drive mode (usbdisk.h) for a settings button: starts it and shows a full screen with
 * the state and a Done button (Done restarts the knob). Call from an LVGL event callback.
 * Returns false, with the reason on the status line, if it cannot start (no SD card, or
 * BOARD_USB_DISK is 0). */
bool ui_open_usb_drive(void);

/* ------------------------------------------------------------- update ----
 * The update mode's one screen (ota.c): a text, a progress bar (percent < 0: none) and up to
 * two buttons. It runs without ui_create(). Display lock held; the callback runs in the LVGL
 * task with it held. */
typedef enum { UI_UPDATE_EXIT, UI_UPDATE_INSTALL } ui_update_button_t;
void ui_update_open(void (*on_button)(ui_update_button_t b));
void ui_update_show(const char *text, int percent, bool install, bool exit);
