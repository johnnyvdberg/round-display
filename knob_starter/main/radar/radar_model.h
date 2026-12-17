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
/* a new fix: from the path drawn onto the new one over this long. On recorded traffic
 * (tests/host/radar_motion.c), 8 s wobbles least for little more error; shorter blends, or ones
 * scaled to the correction, surge more */
#ifndef RM_BLEND_MS
#define RM_BLEND_MS    8000
#endif
#define RM_SNAP_NM      2.0f      /* more than this: jump to the fix */
#define RM_CLOCK_DRIFT  1.0       /* ms a second the server clock's offset may fall (rm_answer_ms) */
#ifndef RM_TURN_S
#define RM_TURN_S        30       /* a turn goes on this long at most, then straight */
#endif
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
    /* a new fix: drawn from (bx, by) moving at (bvx, bvy) NM/s and turning at brate deg/s at
     * blend_ms, as it was, onto the new path over RM_BLEND_MS (0: none) */
    float bx, by, bvx, bvy, brate;
    uint32_t blend_ms;
    int16_t rwy;                  /* rm_t.end landing on / leaving, -1 */
    uint8_t phase;                /* RM_ARR, RM_DEP, RM_NONE */
    uint8_t kind;                 /* rm_kind */
    uint8_t trail_n, trail_head;
    uint32_t trail_ms;
    rm_pt_t trail[RM_TRAIL];
    /* the UI's (the model leaves them be): where it was last drawn, and its label */
    int16_t ui_x, ui_y;
    uint8_t ui_rot, ui_state, ui_label;
    uint8_t ui_sub;               /* Fine motion: quarter pixels past ui_x, ui_y (x | y << 2) */
    uint8_t ui_cull;              /* past the UI's aircraft limit: not drawn */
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
    double clk_off;               /* server ms - local ms, as near as known (rm_answer_ms) */
    uint32_t clk_ms;              /* when it was last worked out, 0: never */
} rm_t;

/* When an answer was made, on the local clock, from its "now" (server seconds, 0: none) and when
 * its first byte came: an aircraft's fix is this less its seen_pos. The answer is made before
 * it is sent, so the largest (server now - first byte) is the nearest to the clocks' offset; it
 * may fall by RM_CLOCK_DRIFT a second (another server, a clock put right). Without it, the time
 * the server took to answer (0.1 to 2 s, never the same) would move every aircraft each poll. */
uint32_t rm_answer_ms(rm_t *m, double server_now_s, uint32_t first_ms);
/* A whole answer into the model: n aircraft as rj_parse gave them, its "now" (0: none), when its
 * first byte came and the time now; each aircraft's age is counted from when the answer was made
 * (rm_answer_ms), then rm_add, then rm_poll_done */
void rm_answer(rm_t *m, const rj_ac_t *ac, int n, double server_now_s, uint32_t first_ms, uint32_t now_ms);
/* dead reckoning from the last fix alone, before any blend (rm_pos draws) */
void rm_reckon(const rm_ac_t *a, uint32_t now_ms, float *x, float *y, float *trk);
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
/* which symbol (GFX_LIGHT ..., radar_gfx.h): by the ICAO type designator if it is one we know,
 * else by the ADS-B emitter category, else by speed and height */
int  rm_kind(const rj_ac_t *d);
