/* radar_json.h — reads a readsb v2 response (airplanes.live, adsb.lol: {"ac": [{...}, ...],
 * "now": ...}) in place, with no allocation: cJSON would make thousands of small nodes, and the
 * knob keeps allocations that small in internal RAM. Only the fields the radar shows are kept. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {                              /* rj_ac_t.have */
    RJ_POS = 1 << 0, RJ_ALT = 1 << 1, RJ_GS = 1 << 2, RJ_TRK = 1 << 3, RJ_RATE = 1 << 4,
    RJ_VS = 1 << 5, RJ_TAS = 1 << 6, RJ_MACH = 1 << 7, RJ_HDG = 1 << 8, RJ_NAV_ALT = 1 << 9,
    RJ_WIND = 1 << 10, RJ_SEEN_POS = 1 << 11, RJ_IAS = 1 << 12, RJ_OAT = 1 << 13,
};

#define RJ_HEX_OTHER 0x1000000u     /* '~' hex: not an ICAO address (TIS-B) */

typedef struct {
    uint32_t hex, have;
    char flight[9], reg[12], type[5], squawk[5], cat[3];
    char desc[28], op[28];
    bool ground, emergency;         /* emergency: "emergency" isn't "none" */
    double lat, lon;
    int32_t alt, nav_alt;           /* ft */
    float gs, tas, ias, mach, trk, hdg, rate, vs;   /* kt, kt, kt, -, deg, deg, deg/s, ft/min */
    float wd, ws, oat;              /* wind from (deg), kt; outside air, C */
    float seen_pos;                 /* s since the position */
} rj_ac_t;

typedef void (*rj_cb_t)(const rj_ac_t *ac, void *ctx);

/* each aircraft to cb; returns how many, -1 if it isn't such a response. *now_s: its "now"
 * (s; 0 if none) */
int rj_parse(const char *json, size_t len, rj_cb_t cb, void *ctx, double *now_s);
