/*
 * targets.h — the devices the knob controls, as Home Assistant describes them.
 *
 * Home Assistant (homeassistant/knob_blueprint.yaml) sends one text line per BLE write
 * (link.h). Values have at most one decimal and are kept as tenths here (215 = 21.5):
 *
 *   V <version>                                 the blueprint's protocol (TARGETS_PROTOCOL)
 *   L <count>                                   a new list of <count> devices follows
 *   D <slot> <min> <max> <step> <unit> <name>   describes one device ("-" = no unit)
 *   S <slot> <value>                            its current value ("-" = unavailable)
 *   R <slot> <kind> [<area>]                    what it is (light, cover, fan, media_player,
 *                                               climate, number, scene...) and its area
 *   X <slot> <word>                             its state in a word (on, open, paused, heating)
 *   C <slot> <value>                            climate: the room temperature ("-" = none)
 *   N <k> <name>                                cover preset k is called <name> ("Default")
 *   P <slot> <pos> <pos> ...                    a cover's position (0-100) for each preset,
 *                                               "-" = this one stays where it is
 *   E <key> <value>                             the house's energy ("-" = unknown): power now in
 *                                               W, grid (+ from the grid, - to it), solar,
 *                                               battery (+ discharging), home; today in kWh,
 *                                               day_in, day_out (grid), day_solar, day_home;
 *                                               gas in litres: gas_day (today), gas_rate (per
 *                                               hour now), gas_avg (an average day this month)
 *   K <key> <value>                             the car ("-" = unknown): battery, limit (charge
 *                                               limit) in %, range in km, power (charging) in kW,
 *                                               charging, plugged, wish (the charge wish) 0 or 1;
 *                                               inside, outside in °C, climate 0 or 1; locked,
 *                                               doors, windows, trunk, frunk (1 = open), sentry
 *                                               0 or 1; tyre_fl, tyre_fr, tyre_rl, tyre_rr in bar
 *   T <word>                                    the car's state: asleep, online, driving, ...
 *   J <k> <free> <total> [<name>]               public charger k (0..CHARGERS_MAX-1): free spots
 *                                               of total ("-" = unknown), its name
 *   Z                                           the sync is complete: show it now (without it,
 *                                               the knob waits for LIST_QUIET_MS of silence)
 *
 *   D 0 0 100 1 % Living room Lamp
 *   R 0 light Living room
 *   S 0 60
 *   X 0 on
 *   D 1 7 30 0.5 ° Hallway
 *   S 1 21.5
 *   C 1 20.8
 *   N 0 Open
 *   N 1 Default
 *   N 2 Closed
 *   P 3 100 60 0
 *
 * The blueprint and the firmware go together: every device gets D, R, S and X (climate also
 * C), and the cover presets come as N and P. Areas only group devices into rooms (devices
 * without one share a room); no screen shows them. The knob
 * sends "sync" (send me everything, "V" first), "energy" (the E lines, please), "car" (K, T and J),
 * "wish <0|1>" (switch the charge wish; the answer is the car's lines) and "set <slot> <value>",
 * also "set <slot>,<slot>,... <value>" (link.h). Until the first list arrives there are two local demo rooms.
 * The list grows to what Home Assistant sends (TARGETS_LIMIT). Only the app task (app.c,
 * group.c) reads and changes it; the menu is built there too.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TARGETS_LIMIT    250     /* the list grows to what Home Assistant sends, up to this */
#define TARGET_NAME_MAX  24      /* bytes of UTF-8 */
#define TARGET_STEPS_MAX 1000    /* a finer range gets a coarser step */
#define TARGET_STATE_MAX 12
#define AREA_MAX         24      /* bytes of an area's name: only to group and shorten names */
#define PRESETS_MAX      6       /* cover presets */
#define PRESET_NAME_MAX  16

/* A scene (a Hue scene, say) is not a device of its own: it belongs to its room's lights, and
 * "set <slot> 1" turns it on. */
typedef enum { DOM_OTHER, DOM_LIGHT, DOM_COVER, DOM_FAN, DOM_MEDIA, DOM_CLIMATE, DOM_NUMBER, DOM_SCENE,
               DOM_COUNT } target_dom_t;

typedef struct {
    char name[TARGET_NAME_MAX + 1];
    char unit[8];
    int  min, max, step;         /* tenths */
    int  actual;                 /* step index 0..target_steps(), -1 = unknown or unavailable */
    uint8_t dom;                 /* target_dom_t */
    int16_t room;                /* its area's room, 0..targets_room_count()-1 */
    bool has_current;
    int  current;                /* climate: room temperature, tenths */
    char state[TARGET_STATE_MAX + 1];  /* "" = not sent */
    char area[AREA_MAX + 1];     /* "" = none */
    int8_t preset[PRESETS_MAX];  /* cover: position (0-100) per preset, -1 = stays */
} target_t;

typedef enum { TGT_NONE, TGT_LIST, TGT_DEF, TGT_STATE, TGT_ENERGY, TGT_VERSION, TGT_HOME, TGT_CAR,
               TGT_END } tgt_change_t;   /* R, N, P: TGT_DEF; Z: TGT_END */

/* The protocol this firmware speaks. A sync starts with "V <version>" from the blueprint; a
 * different number (or none) means the blueprint and the firmware don't go together. */
#define TARGETS_PROTOCOL 2

typedef enum { EN_GRID, EN_SOLAR, EN_BATTERY, EN_HOME,            /* W */
               EN_DAY_IN, EN_DAY_OUT, EN_DAY_SOLAR, EN_DAY_HOME,  /* kWh */
               EN_GAS_DAY, EN_GAS_RATE, EN_GAS_AVG,               /* litres, litres per hour */
               EN_COUNT } energy_key_t;

/* The car (K, T) and public chargers near home (J). Numbers in tenths, like the energy. */
typedef enum { CAR_BATTERY, CAR_LIMIT, CAR_RANGE, CAR_POWER, CAR_CHARGING, CAR_PLUGGED, CAR_WISH,
               CAR_INSIDE, CAR_OUTSIDE, CAR_CLIMATE,                    /* °C; climate 0/1 */
               CAR_LOCKED, CAR_DOORS, CAR_WINDOWS, CAR_TRUNK, CAR_FRUNK, CAR_SENTRY,   /* 0/1, 1 = open */
               CAR_TYRE_FL, CAR_TYRE_FR, CAR_TYRE_RL, CAR_TYRE_RR,     /* bar */
               CAR_DOOR_FL, CAR_DOOR_FR, CAR_DOOR_RL, CAR_DOOR_RR,     /* 0/1, 1 = open; left: the driver's */
               CAR_COUNT } car_key_t;
#define CHARGERS_MAX     2
#define CHARGER_SPOTS    4       /* spots drawn per charger */
#define CAR_STATE_MAX    12
typedef struct { bool known; int free, total; char name[TARGET_NAME_MAX + 1]; } charger_t;

void         targets_demo(void);
/* The list as lines for a cold boot (app.c): 0 if it doesn't fit in cap, or is the demo.
 * layout: a hash of what decides the screens (devices, rooms, presets; which energy, car and
 * room temperatures there are), not their values: it changes when the list does. */
size_t       targets_snapshot(char *buf, size_t cap, uint32_t *layout);
bool         targets_restore(const char *buf, size_t n);   /* false: not a snapshot of this protocol */
bool         targets_from_ha(void);     /* false while the demo device is shown */
int          targets_demo_scene_pct(const target_t *t);   /* a demo scene's brightness, else -1 */
int          targets_count(void);
target_t    *targets_get(int slot);     /* NULL if out of range */
int          targets_room_count(void);  /* at least 1 */
int          targets_version(void);     /* the last "V" from Home Assistant, 0 = none yet */

/* Cover presets, as Home Assistant names them ("N" and "P"; none: the group doesn't step). */
int          targets_preset_count(void);
const char  *targets_preset_name(int k);
int          target_preset_pos(const target_t *t, int k);   /* 0-100, -1 = stays */

/* The house's energy, in tenths of W or kWh. False if Home Assistant hasn't sent it. */
bool         targets_energy(energy_key_t k, int *tenths);
bool         targets_has_energy(void);  /* grid power or gas known: the energy screens make sense */

bool         targets_car(car_key_t k, int *tenths);   /* false if Home Assistant hasn't sent it */
void         targets_car_set(car_key_t k, int tenths);  /* the knob's own guess (a wish just sent) */
const char  *targets_car_state(void);   /* "" = not sent */
const charger_t *targets_charger(int k);  /* NULL if out of range or not sent */
bool         targets_has_car(void);     /* something of the car or a charger known: the car screens make sense */

/* Home Assistant's home ("H <lat> <lon>", degrees): where the radar is centred. False if none. */
bool         targets_home(double *lat, double *lon);

/* Apply one line from Home Assistant. Returns what changed; *slot is the device it was about. */
tgt_change_t targets_apply(const char *line, int *slot);

int  target_steps(const target_t *t);                 /* highest step index */
int  target_value(const target_t *t, int index);      /* tenths */
int  target_index(const target_t *t, int tenths);     /* nearest step, clamped */
/* "42%", "21.5°C": decimals only when the step has them. with_unit = false for the protocol. */
void target_format(const target_t *t, int index, bool with_unit, char *buf, size_t n);
/* "21.5°", "22°": decimals only when there are any (for sentences, not the dial) */
void target_format_tenths(int tenths, const char *unit, char *buf, size_t n);
/* copy into a buffer of size bytes without cutting a UTF-8 sequence */
void copy_utf8(char *dst, const char *src, size_t size);
/* Short name: the area's name taken off the front ("Living room Lamp" -> "Lamp"). */
void         targets_show_rooms(bool on);   /* room names on the home screen (a setting) */
bool         targets_rooms_shown(void);
const char *target_short_name(const target_t *t);
/* On, open or playing, from the state word ("X"). */
bool target_is_on(const target_t *t);
