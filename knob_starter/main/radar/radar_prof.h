/* radar_prof.h — where the radar's time goes, for the console's "radar prof" (USB serial).
 *
 * Each section counts how often it ran, its total, longest and last time in microseconds, since
 * the last reset. Sections run on both cores (the background task on core 0, LVGL on core 1):
 * the counters are atomic. Cheap enough to stay on (a timer read at each end); "radar prof off"
 * stops it all the same. Portable: the host tests use it too. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    RP_KNOB,          /* a zoom detent: placing labels and the background drawn at once (LVGL's core) */
    RP_LOCK,          /* the knob's wait for the display lock before that */
    RP_BG_NOW,        /* a background drawn at once, on LVGL's core: a zoom, a new centre, no task */
    RP_BG_TASK,       /* a background drawn by the radar's task, core 0 */
    RP_BASE,          /*   of which: the task's water and rain copied, unchanged since the last */
    RP_WATER,         /*   the water and coast */
    RP_WX,            /*   the rain */
    RP_OVERLAY,       /*   rings, compass, approaches, runways, paths */
    RP_DECLUTTER,     /* labels placed */
    RP_TICK,          /* the motion timer: aircraft moved, their areas invalidated */
    RP_FG,            /* the aircraft, labels and airport names drawn, per area LVGL asks for */
    RP_SPRITE,        /* a symbol made (its mask, first time a kind and turn is drawn) */
    RP_FINE,          /* an aircraft's own Fine sprite made again */
    RP_BLIT,          /* an aircraft's symbol blitted into the frame (fg_target) */
    RP_POLL,          /* an answer of the feed: parsed and into the model */
    RP_WX_HTTP,       /* a rain tile (or the list of maps) fetched */
    RP_WX_PNG,        /* a rain tile decoded and into the grid */
    RP_N
};

extern volatile bool rp_on;

uint32_t rp_now(void);                                  /* microseconds, wraps */
void rp_add(int k, uint32_t us);
static inline uint32_t rp_t0(void) { return rp_on ? rp_now() : 0; }
static inline void rp_end(int k, uint32_t t0) { if (rp_on) rp_add(k, rp_now() - t0); }

void rp_reset(void);
/* the table since the last reset (and resets it, if asked): a line a section that ran */
size_t rp_text(char *buf, size_t n, bool reset);
/* one line: the sections that ran, "name n avg/max ms" */
size_t rp_line(char *buf, size_t n, bool reset);
/* section k since the last reset: runs and total microseconds (tests) */
uint32_t rp_count(int k);
uint32_t rp_total_us(int k);
