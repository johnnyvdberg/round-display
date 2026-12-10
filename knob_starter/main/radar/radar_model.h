/* radar_model.h — the aircraft the radar knows of, between polls: where each one is now (dead
 * reckoning along its turn, a new fix eased in rather than jumped to), where it has been, and which
 * runway it is landing on or leaving (and so which runways are in use).
 * All of it in PSRAM; every call under the display lock (the UI reads it while it draws). */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "radar_geo.h"
#include "radar_json.h"
#include "radar_map.h"

#define RM_MAX          600       /* aircraft kept: ~330 KB */
#define RM_TRAIL         80       /* points of a path: 8 min */
#define RM_TRAIL_MS    6000
#define RM_DOTS           5       /* the last points of the path, drawn as history dots */
#define RM_DIM_MS     20000       /* no position this long: drawn dim */
#define RM_DROP_MS    60000       /* and this long: dropped */
#define RM_EASE_MS      900       /* a new fix: the error from the dead reckoning goes like exp(-t/this) */
#define RM_SNAP_NM      2.0f      /* more than this: jump to the fix */
#define RM_TURN_S        30       /* a turn goes on this long at most, then straight */
#define RM_ACTIVE_MS (10 * 60000) /* a runway is in use this long after its last aircraft */
#define RM_TRAIL_UNIT  64.0f      /* path points: 1/64 NM in int16, +-512 NM */

enum { RM_NONE, RM_ARR, RM_DEP };

typedef struct { int16_t x, y; } rm_pt_t;

typedef struct {
    rj_ac_t d;                    /* the last report (d.lat, d.lon: the last fix) */
    float x, y;                   /* the fix, NM from the centre (home.lat, home.lon) */
    float rate;                   /* turn, deg/s: track_rate, or from the last two tracks */
    uint32_t fix_ms;              /* when the fix was (device time) */
    uint32_t heard_ms;            /* when it was last in a poll */
    float ex, ey;                 /* what is eased out since ease_ms */
    uint32_t ease_ms;
    int16_t rwy;                  /* rm_t.end landing on / leaving, -1 */
    uint8_t phase;                /* RM_ARR, RM_DEP, RM_NONE */
    uint8_t kind;                 /* rm_kind */
    uint8_t trail_n, trail_head;
    uint32_t trail_ms;
    rm_pt_t trail[RM_TRAIL];
    /* the UI's (the model leaves them be): where it was last drawn, and its label */
    int16_t ui_x, ui_y;
    uint8_t ui_rot, ui_state, ui_label;
} rm_ac_t;

typedef struct {                  /* a runway end: where aircraft land on it */
    float tx, ty;                 /* threshold, NM from the centre */
    float ux, uy;                 /* unit vector along the runway, the way they land */
    float hdg, len_nm;
    int16_t elev_ft, apt, rwy;    /* rmap_t.apt, .rwy */
    char id[4];
    uint32_t arr_ms, dep_ms;      /* last landing, takeoff seen (0: none) */
} rm_end_t;

typedef struct {
    geo_home_t home;              /* the centre: home, or the airport the scope is on */
    rm_ac_t *ac;                  /* n of them, in no order */
    int n;
    uint16_t *hash;               /* hex -> index + 1 */
    rm_end_t *end;
    int n_end;
    uint32_t poll_ms;             /* the last poll, 0: none */
} rm_t;

bool rm_init(rm_t *m, const rmap_t *map, double lat, double lon);
/* centre the model on lat, lon (home or an airport): every position, path and runway end projected
 * around it, nothing else lost */
void rm_centre(rm_t *m, const rmap_t *map, double lat, double lon);
void rm_free(rm_t *m);
void rm_add(rm_t *m, const rj_ac_t *a, uint32_t now_ms);   /* one aircraft of a poll ... */
void rm_poll_done(rm_t *m, uint32_t now_ms);               /* ... then this once */
void rm_expire(rm_t *m, uint32_t now_ms);                  /* drop the stale (rm_poll_done does) */

int  rm_find(const rm_t *m, uint32_t hex);                 /* index, -1 */
/* where a is at now_ms, NM from home, and its track */
void rm_pos(const rm_ac_t *a, uint32_t now_ms, float *x, float *y, float *trk);
int  rm_trail(const rm_ac_t *a, int i, float *x, float *y);   /* point i, 0 = newest; false past the end */
bool rm_active(const rm_end_t *e, uint32_t now_ms, bool arrivals);
/* which symbol: GFX_LIGHT, GFX_JET, GFX_HEAVY or GFX_HELI (radar_gfx.h), by the ADS-B emitter
 * category, or failing that the type and its description */
int  rm_kind(const rj_ac_t *d);
