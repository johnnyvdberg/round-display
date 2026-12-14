/* feel.h — how the knob feels: acceleration and how long a turn waits before it goes out.
 * Defaults here; Settings > Knob feel (ui.c) and the setup page (netcfg.c) change them at run
 * time, saved in settings_t.feel. Plain C, no ESP-IDF: the host tests and the web preview use
 * it too. Written by the LVGL or HTTP task, read by the app task: 16-bit values, no lock. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* the defaults */
#define KNOB_SETTLE_MS     300   /* a turn's value goes out once the knob rests this long:
                                    one "set" per turn, not one per detent on the way */
#define COVER_SETTLE_MS    400   /* curtains wait a bit longer, so a motor isn't started and
                                    reversed while the hand is still deciding */
#define ACCEL_SLOW            8  /* detents a second: up to this, one step per detent */
#define ACCEL_FAST           40  /* ... and from this, the most: ACCEL_SPAN_DETENTS cross the range */
#define ACCEL_SPAN_DETENTS   24  /* about one turn of the knob */
#define ACCEL_RESET_MS      250  /* a pause this long starts slow again */

typedef enum {
    FEEL_ACC_FROM,       /* detents/s: up to this, one step per detent */
    FEEL_ACC_FULL,       /* detents/s: from this, the biggest steps */
    FEEL_ACC_SPAN,       /* detents of a fast spin across the whole range; 0 = no acceleration */
    FEEL_ACC_PAUSE,      /* ms: a pause this long makes the next detent exact again */
    FEEL_SETTLE,         /* ms: a turn goes out once the knob rests this long */
    FEEL_COVER_SETTLE,   /* ms: the same for curtains */
    FEEL_N
} feel_id_t;

typedef struct {
    const char *key;     /* NVS key and setup page field */
    const char *name;    /* "Speed-up from" */
    const char *unit;    /* "/s", "ms", "clicks" */
    const char *help;    /* one short line */
    uint16_t min, max, step, def;
    bool can_off;        /* one step below min is 0: off */
} feel_param_t;

extern const feel_param_t feel_params[FEEL_N];

uint16_t feel_get(int id);
void     feel_set(int id, int v);                 /* clamped */
void     feel_set_all(const uint16_t v[FEEL_N]);
void     feel_defaults(uint16_t v[FEEL_N]);
int      feel_clamp(int id, int v);               /* a valid value: within min..max, or 0 if can_off */
int      feel_step(int id, int v, int dir);       /* the next value up (dir > 0) or down */
