/*
 * radar_web.c — the radar (knob_starter/main/radar) in the web preview: the firmware's own
 * radar_ui.c, radar_model.c, radar_map.c and radar_json.c with the real radar_map.bin, fed with
 * real ADS-B traffic that the page fetches (web/index.html; the feed answers the knob reads), or
 * with made-up traffic (radar_sim.c), as the page's Traffic select says.
 *
 * This is radar.c's part: the loading screen, the map, the model around home; then each answer
 * the page hands over goes through rj_parse into the model, the nearest RM_MAX kept, as body_cb
 * does on the knob. The page asks for the area radar_web_area() gives, every RADAR_POLL_MS. It
 * starts a fresh instance to open the radar and another to leave it, as the knob restarts both
 * ways.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "radar_web.h"
#include "radar/radar_geo.h"
#include "radar/radar_json.h"
#include "radar/radar_map.h"
#include "radar/radar_mem.h"
#include "radar/radar_model.h"
#include "radar/radar_net.h"
#include "radar/radar_ui.h"
#include "radar/radar_wxmap.h"
#include "radar_sim.h"

#define START_ZOOM   17               /* radar.c */
#define BATCH        1200             /* radar.c: read from one answer, before the nearest are kept */
#define ASK_MARGIN   1.15f            /* radar.c: a little past the edge, for aircraft coming in */

static rmap_t s_map;
static rm_t s_m;
static rj_ac_t *s_batch;
static int s_nb;
static double s_lat, s_lon;          /* home */
static double s_clat, s_clon;        /* the centre: home, or an airport */
static float s_range = 20;
static bool s_exit, s_ok, s_sim;
static uint32_t s_next_poll;          /* simulated: the next "answer" */

static void exit_cb(void) { s_exit = true; }
static void zoomed_cb(float range) { s_range = range; if (s_sim) sim_range(range); }
static void centred_cb(int k)
{
    s_clat = k > 0 ? s_map.centre[k].lat / 1e6 : s_lat;
    s_clon = k > 0 ? s_map.centre[k].lon / 1e6 : s_lon;
    rm_centre(&s_m, &s_map, s_clat, s_clon);
    if (s_sim) sim_recentre();
}
/* the rain radar: what the scope shows, for the page to fetch (radar_wx.c's part on the knob) */
static struct { bool on; double lat, lon; float range; } s_wxw;
static void wx_cb(bool on, double lat, double lon, float range)
{
    s_wxw.on = on;
    s_wxw.lat = lat;
    s_wxw.lon = lon;
    s_wxw.range = range;
}
static const radar_ui_cb_t s_cb = { .exit = exit_cb, .zoomed = zoomed_cb, .centred = centred_cb, .wx = wx_cb };

bool radar_web_start(const uint8_t *map, size_t size, bool simulated, uint32_t now_ms)
{
    s_sim = simulated;
    radar_ui_loading(&s_cb);
    radar_ui_row(RADAR_ROW_MAP, RADAR_BUSY, "loading");
    bool ok = map && rmap_load(&s_map, map, size);
    if (ok) {
        s_lat = s_clat = s_map.lat;                   /* home: where the map was baked (Abbenbroek) */
        s_lon = s_clon = s_map.lon;
        s_batch = RADAR_CALLOC(BATCH, sizeof *s_batch);
        ok = s_batch && rm_init(&s_m, &s_map, s_lat, s_lon) && radar_ui_open(&s_map, &s_m, START_ZOOM, 0, s_lat, s_lon);
    }
    char row[32];
    snprintf(row, sizeof row, "%d airports", ok ? s_map.n_apt : 0);
    radar_ui_row(RADAR_ROW_MAP, ok ? RADAR_OK : RADAR_FAILED, ok ? row : "no map");
    radar_ui_row(RADAR_ROW_WIFI, ok ? RADAR_OK : RADAR_WAIT, simulated ? "not needed" : "this browser");
    radar_ui_row(RADAR_ROW_TRAFFIC, ok ? RADAR_BUSY : RADAR_WAIT, simulated ? "simulating" : "asking");
    if (ok) s_range = radar_ui_range();
    if (ok && simulated) {
        sim_start(&s_m, &s_map, s_range, now_ms);
        s_next_poll = now_ms + 1200;                  /* the loading screen for a moment, as on the knob */
    }
    return s_ok = ok;
}

/* simulated: an "answer" every RADAR_POLL_MS */
void radar_web_frame(uint32_t now_ms)
{
    if (!s_ok || !s_sim || (int32_t)(now_ms - s_next_poll) < 0) return;
    s_next_poll = now_ms + RADAR_POLL_MS;
    char row[32];
    snprintf(row, sizeof row, "%d simulated", sim_poll(now_ms));
    radar_ui_row(RADAR_ROW_TRAFFIC, RADAR_OK, row);
    radar_ui_polled(true, NULL);
}

void radar_web_area(double *lat, double *lon, int *radius_nm)
{
    *lat = s_clat;
    *lon = s_clon;
    int r = (int)(s_range * ASK_MARGIN + 1 + 0.99f);  /* radar_net_area */
    *radius_nm = r < 5 ? 5 : r > 250 ? 250 : r;
}

static void collect(const rj_ac_t *a, void *ctx)
{
    (void)ctx;
    if (s_nb < BATCH && (a->have & RJ_POS)) s_batch[s_nb++] = *a;
}

static double s_k;                    /* for the sort: cos(lat) */
static double dist2(const rj_ac_t *a)
{
    double dy = a->lat - s_clat, dx = (a->lon - s_clon) * s_k;
    return dx * dx + dy * dy;
}
static int nearer(const void *x, const void *y)
{
    double a = dist2(x), b = dist2(y);
    return (a > b) - (a < b);
}

void radar_web_failed(const char *why)
{
    if (!s_ok) return;
    radar_ui_row(RADAR_ROW_TRAFFIC, RADAR_FAILED, why);
    radar_ui_polled(false, why);
}

/* body_cb */
bool radar_web_body(const char *json, size_t len, uint32_t now_ms, const char *source)
{
    if (!s_ok) return false;
    s_nb = 0;
    double t;
    if (rj_parse(json, len, collect, NULL, &t) < 0) {
        char why[48];
        snprintf(why, sizeof why, "%s: not a feed answer", source);
        radar_web_failed(why);
        return false;
    }
    if (s_nb > RM_MAX) {
        s_k = cos(s_clat * GEO_RAD);
        qsort(s_batch, (size_t)s_nb, sizeof *s_batch, nearer);
        s_nb = RM_MAX;
    }
    rm_answer(&s_m, s_batch, s_nb, t, now_ms, now_ms);   /* the page knows no first byte: its clock maps */
    char row[32];
    snprintf(row, sizeof row, "%d aircraft", s_m.n);
    radar_ui_row(RADAR_ROW_TRAFFIC, RADAR_OK, row);
    radar_ui_polled(true, NULL);
    return true;
}

bool radar_web_knob(int delta) { return radar_ui_knob(delta); }
bool radar_web_exit(void) { return s_exit; }
size_t radar_web_describe(char *buf, size_t n, int what) { return radar_ui_describe(buf, n, what); }

/* ------------------------------------------------------------ rain radar ----
 * As radar_wx.c on the knob, with the page fetching: two grids, the one handed over last kept
 * for its tiles, the other filled only when nothing draws from it (here: at once, always) */
static wx_grid_t *s_wxg[2], *s_wx_pub, *s_wx_build;
static uint8_t *s_wx_rgba;

bool radar_web_wx_need(uint32_t time, int32_t *out)
{
    if (!s_ok || !s_wxw.on) return false;
    int z = wx_zoom(s_wxw.range, s_wxw.lat), tx0, ty0, nx, ny;
    wx_span(s_wxw.lat, s_wxw.lon, s_wxw.range, z, &tx0, &ty0, &nx, &ny);
    out[0] = z, out[1] = tx0, out[2] = ty0, out[3] = nx, out[4] = ny;
    return !time || !wx_covers(s_wx_pub, time, z, tx0, ty0, nx, ny);
}

uint8_t *radar_web_wx_begin(uint32_t time, int z, int tx0, int ty0, int nx, int ny)
{
    if (!s_ok) return NULL;
    for (int k = 0; k < 2; k++)
        if (!s_wxg[k] && !(s_wxg[k] = RADAR_CALLOC(1, sizeof *s_wxg[k]))) return NULL;
    if (!s_wx_rgba && !(s_wx_rgba = RADAR_CALLOC(WX_TILE * WX_TILE, 4))) return NULL;
    s_wx_build = NULL;
    for (int k = 0; k < 2 && !s_wx_build; k++)
        if (s_wxg[k] != s_wx_pub && atomic_load(&s_wxg[k]->refs) == 0) s_wx_build = s_wxg[k];
    if (!s_wx_build) return NULL;
    wx_begin(s_wx_build, time, z, tx0, ty0, nx, ny);
    return s_wx_rgba;
}

bool radar_web_wx_copy(int tx, int ty) { return s_wx_build && wx_copy(s_wx_build, s_wx_pub, tx, ty); }
bool radar_web_wx_put(int tx, int ty) { return s_wx_build && wx_put(s_wx_build, tx, ty, s_wx_rgba, WX_TILE, WX_TILE); }

void radar_web_wx_done(const char *why)
{
    if (!s_ok) return;
    if (why || !s_wx_build) {
        radar_ui_wx(NULL, why ? why : "Rain: no picture");
    } else {
        s_wx_pub = s_wx_build;
        radar_ui_wx(s_wx_pub, NULL);
    }
    s_wx_build = NULL;
}
