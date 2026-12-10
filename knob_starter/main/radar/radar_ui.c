/* radar_ui.c — see radar_ui.h.
 *
 * Drawing is split by how often things change. The background picture (360 x 360 RGB565 in
 * PSRAM) holds what changes on a zoom or a poll: the prebaked water, range rings, compass,
 * runways, active approaches, paths and history dots; it is drawn by radar_gfx.c, not LVGL. Over
 * it one object draws the aircraft, their labels and vectors, and the airport names. A 50 ms
 * timer dead-reckons every aircraft and invalidates only the small boxes of those that moved a
 * whole pixel or turned to the next of 36 pre-rotated symbols, so LVGL redraws a few small areas
 * a frame rather than the scope. Labels are placed (decluttered) only on a poll or a zoom. */
#include "radar_ui.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_timer.h"
#include "lvgl.h"
#include "radar_gfx.h"
#include "radar_mem.h"

LV_FONT_DECLARE(jost_12)
LV_FONT_DECLARE(jost_14)
LV_FONT_DECLARE(jost_16)
LV_FONT_DECLARE(jost_20)
LV_FONT_DECLARE(jost_light_26)
LV_FONT_DECLARE(jost_light_44)
LV_FONT_DECLARE(icons_26)

#define S        360
#define C        180
#define TICK_MS   50
#define FLASH_MS 1400
#define ROTS      36                  /* symbols every 10 degrees */
#define LBL_W     60
#define LBL_H     28
#define HIDDEN    INT16_MIN
#define NO_LABEL  0xFF
#define VECTOR_S  60                  /* a vector shows where it will be in a minute */
#define DIRTY_MAX 28                  /* LVGL keeps 32 dirty areas a frame and past that redraws the
                                       * whole screen: the scope hands it at most this many a tick */

/* the knob's palette (ui.c) */
#define C_ACCENT 0x5FD4CC
#define C_TEXT   0xF5F1EC
#define C_MUTED  0x9C978F
#define C_FAINT  0x5C5853
#define C_CORAL  0xFF7A5C
#define C_LAND   0x000000
#define C_WATER  0x0B1A1E
#define C_COAST  0x3A5456
#define C_RING   0x2E2C29
#define C_RWY    0x8F8A83
#define C_RWY_SOFT 0x5A5650
#define COL(c)   lv_color_hex(c)

#define ICON_FLIGHT  "\xEE\x94\xB9"   /* U+E539 */
#define ICON_LAND    "\xEE\xA4\x84"   /* U+E904 */
#define ICON_ROUTE   "\xEE\xAB\x8D"   /* U+EACD */
#define ICON_VECTOR  "\xEE\x95\x9D"   /* U+E55D navigation */
#define ICON_LABEL   "\xEE\xA2\x92"   /* U+E892 */
#define ICON_EXIT    "\xEE\xA6\xBA"   /* U+E9BA logout */
#define ICON_CENTRE  "\xEE\x95\x9C"   /* U+E55C my_location */
#define UP   "\xE2\x86\x91"
#define DOWN "\xE2\x86\x93"

enum { L_AIRPORTS, L_APPROACHES, L_PATHS, L_VECTORS, L_LABELS, L_N };
static bool s_layer[L_N] = { true, true, false, false, true };

static const radar_ui_cb_t *s_cb;
static const rmap_t *s_map;
static rm_t *s_m;
static lv_obj_t *s_scr, *s_load, *s_row_dot[RADAR_ROWS], *s_row_txt[RADAR_ROWS];
static lv_obj_t *s_bg, *s_fg, *s_range, *s_status, *s_flash, *s_flash_n;
static lv_obj_t *s_card, *s_card_cs, *s_card_sub, *s_card_v[3], *s_card_c[3];
static lv_obj_t *s_det, *s_det_cs, *s_det_sub, *s_det_c[10], *s_det_v[10];
static lv_obj_t *s_menu, *s_menu_btn[L_N], *s_menu_ctr;
static lv_obj_t *s_pick, *s_roller;   /* the list of centres */
static lv_obj_t *s_apc, *s_apc_id, *s_apc_name, *s_apc_rwy, *s_apc_use, *s_apc_go;   /* an airport's card */
static int s_apt = -1;                /* the airport tapped, rmap_t.apt */
static int s_row_state[RADAR_ROWS];
static char s_row_text[RADAR_ROWS][32];
static int s_centre;                  /* rmap_t.centre the scope is on, 0 home */
static geo_home_t s_me;               /* home: its dot, and FROM YOU */
static lv_timer_t *s_tick;
static uint16_t *s_px;                /* the background */
static lv_image_dsc_t s_bg_dsc;
static lv_image_dsc_t *s_spr;         /* [kind * ROTS + rot] */
static uint8_t *s_spr_px;
static float *s_apt_xy;               /* NM from the centre, 2 an airport */
static int16_t *s_apt_px;             /* where it is on screen at this zoom, HIDDEN: not named */
static int16_t *s_order;              /* declutter scratch */
static int s_zoom, s_wdx, s_wdy;
static float s_ppn;                   /* px a NM */
static uint32_t s_sel, s_flash_until, s_card_ms;
static bool s_card_top;
static char s_why[48];

static void status_update(void);
static void set_zoom(int z);
static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static float sx(float x) { return C + x * s_ppn; }
static float sy(float y) { return C - y * s_ppn; }

static void plain(lv_obj_t *o)
{
    lv_obj_remove_style_all(o);
    lv_obj_set_scrollable(o, false);
}

static lv_obj_t *text(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, COL(color), 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(l, "");
    return l;
}

static void range_text(float nm, char *buf, size_t n)
{
    if (nm < 9.95f && fabsf(nm - roundf(nm)) > 0.05f) snprintf(buf, n, "%.1f", nm);
    else snprintf(buf, n, "%.0f", nm);
}

/* ------------------------------------------------------------ aircraft ---- */
static bool emergency(const rm_ac_t *a)
{
    return a->d.emergency || !strcmp(a->d.squawk, "7700") || !strcmp(a->d.squawk, "7600") || !strcmp(a->d.squawk, "7500");
}

static uint32_t ac_color(const rm_ac_t *a)
{
    if (emergency(a)) return C_CORAL;
    if (a->phase != RM_NONE) return C_ACCENT;
    if (a->d.ground) return C_FAINT;
    if ((a->d.have & RJ_ALT) && a->d.alt >= 10000) return C_MUTED;
    return C_TEXT;
}

static bool stale(const rm_ac_t *a, uint32_t now) { return (int32_t)(now - a->fix_ms) > RM_DIM_MS; }

static void callsign(const rm_ac_t *a, char *buf, size_t n)
{
    if (a->d.flight[0]) snprintf(buf, n, "%s", a->d.flight);
    else if (a->d.reg[0]) snprintf(buf, n, "%s", a->d.reg);
    else snprintf(buf, n, "%06lX", (unsigned long)(a->d.hex & 0xFFFFFF));
}

static void label_text(const rm_ac_t *a, char *buf, size_t n)
{
    char cs[16];
    callsign(a, cs, sizeof cs);
    int gs = a->d.have & RJ_GS ? (int)lroundf(a->d.gs) : 0;
    if (a->d.ground) snprintf(buf, n, "%s\nGND %d", cs, gs);
    else if (!(a->d.have & RJ_ALT)) snprintf(buf, n, "%s\n--- %d", cs, gs);
    else {
        float vs = a->d.have & RJ_VS ? a->d.vs : 0;
        snprintf(buf, n, "%s\n%03d%s %d", cs, (int)lroundf(a->d.alt / 100.0f), vs > 300 ? UP : vs < -300 ? DOWN : " ", gs);
    }
}

static lv_area_t label_box(int x, int y, int slot)
{
    int lx = slot & 2 ? x - 10 - LBL_W : x + 10, ly = slot & 1 ? y - LBL_H - 2 : y + 1;
    return (lv_area_t){ lx, ly, lx + LBL_W - 1, ly + LBL_H - 1 };
}

static bool overlap(const lv_area_t *a, const lv_area_t *b)
{
    return a->x1 <= b->x2 && b->x1 <= a->x2 && a->y1 <= b->y2 && b->y1 <= a->y2;
}

static void grow(lv_area_t *a, const lv_area_t *b)
{
    a->x1 = LV_MIN(a->x1, b->x1);
    a->y1 = LV_MIN(a->y1, b->y1);
    a->x2 = LV_MAX(a->x2, b->x2);
    a->y2 = LV_MAX(a->y2, b->y2);
}

static void vector_end(const rm_ac_t *a, int *vx, int *vy)
{
    float d = (a->d.have & RJ_GS ? a->d.gs : 0) / 3600.0f * VECTOR_S * s_ppn, t = a->ui_rot * 10 * (float)GEO_RAD;
    *vx = a->ui_x + (int)lroundf(d * sinf(t));
    *vy = a->ui_y - (int)lroundf(d * cosf(t));
}

/* everything drawn for a, where it was last placed */
static lv_area_t ac_box(const rm_ac_t *a)
{
    int r = a->d.hex == s_sel ? 14 : 9;
    lv_area_t b = { a->ui_x - r, a->ui_y - r, a->ui_x + r, a->ui_y + r };
    if ((s_layer[L_LABELS] || a->d.hex == s_sel) && a->ui_label != NO_LABEL) {
        lv_area_t l = label_box(a->ui_x, a->ui_y, a->ui_label);
        grow(&b, &l);
    }
    if (s_layer[L_VECTORS] && !a->d.ground) {
        int vx, vy;
        vector_end(a, &vx, &vy);
        lv_area_t v = { LV_MIN(vx, a->ui_x) - 2, LV_MIN(vy, a->ui_y) - 2, LV_MAX(vx, a->ui_x) + 2, LV_MAX(vy, a->ui_y) + 2 };
        grow(&b, &v);
    }
    return b;
}

static void invalidate_ac(const rm_ac_t *a)
{
    if (a->ui_x == HIDDEN) return;
    lv_area_t b = ac_box(a);
    lv_obj_invalidate_area(s_fg, &b);
}

/* What moved in one tick, handed to LVGL at its end, in at most DIRTY_MAX boxes: two become one
 * when that is no bigger (LVGL's own rule), and when the list is full a box goes into the one it
 * grows least. Busy close-in traffic then redraws a little more than moved, not the screen. */
static lv_area_t s_dirty[DIRTY_MAX];
static int s_ndirty;
static bool s_batching;

static uint32_t grown(const lv_area_t *a, const lv_area_t *b)  /* what a's box gains taking b */
{
    lv_area_t u = *a;
    grow(&u, b);
    return lv_area_get_size(&u) - lv_area_get_size(a);
}

static void dirty(const lv_area_t *b)
{
    if (!s_batching) {
        lv_obj_invalidate_area(s_fg, b);
        return;
    }
    int best = 0;
    uint32_t least = UINT32_MAX;
    for (int k = 0; k < s_ndirty; k++) {
        uint32_t g = grown(&s_dirty[k], b);
        if (g <= lv_area_get_size(b)) {               /* no bigger than both: one box */
            grow(&s_dirty[k], b);
            return;
        }
        if (g < least) {
            least = g;
            best = k;
        }
    }
    if (s_ndirty < DIRTY_MAX) s_dirty[s_ndirty++] = *b;
    else grow(&s_dirty[best], b);
}

static void dirty_flush(void)
{
    for (int k = 0; k < s_ndirty; k++) lv_obj_invalidate_area(s_fg, &s_dirty[k]);
    s_ndirty = 0;
}

/* where every aircraft is now: true if it moved a pixel, turned or changed colour */
static bool place(rm_ac_t *a, uint32_t now)
{
    float x, y, trk;
    rm_pos(a, now, &x, &y, &trk);
    int px = (int)lroundf(sx(x)), py = (int)lroundf(sy(y));
    int rot = (int)lroundf(trk / 10) % ROTS;
    uint32_t col = ac_color(a);
    int state = (col == C_CORAL ? 1 : col == C_ACCENT ? 2 : col == C_FAINT ? 3 : col == C_MUTED ? 4 : 5) |
                (stale(a, now) ? 8 : 0) | (a->d.hex == s_sel ? 16 : 0);
    int dx = px - C, dy = py - C;
    if (dx * dx + dy * dy > (C + 12) * (C + 12)) px = py = HIDDEN;   /* off the round screen */
    if (px == a->ui_x && py == a->ui_y && rot == a->ui_rot && state == a->ui_state) return false;
    bool was = a->ui_x != HIDDEN;
    lv_area_t b = was ? ac_box(a) : (lv_area_t){ 0 };
    a->ui_x = (int16_t)px;
    a->ui_y = (int16_t)py;
    a->ui_rot = (uint8_t)rot;
    a->ui_state = (uint8_t)state;
    if (px != HIDDEN) {                             /* where it was and where it is: one box */
        lv_area_t n = ac_box(a);
        if (was) grow(&b, &n);
        else b = n;
        was = true;
    }
    if (was) dirty(&b);
    return true;
}

static int prio(const rm_ac_t *a)       /* lower: labelled first */
{
    if (a->d.hex == s_sel) return -1000000;
    if (emergency(a)) return -900000;
    if (a->phase != RM_NONE) return -800000 + (a->d.alt > 0 ? a->d.alt : 0);
    return a->d.have & RJ_ALT ? a->d.alt : 50000;
}

static int by_prio(const void *x, const void *y)
{
    int a = prio(&s_m->ac[*(const int16_t *)x]), b = prio(&s_m->ac[*(const int16_t *)y]);
    return (a > b) - (a < b);
}

/* labels where they cover no other label or symbol, the important first; the rest go */
static void declutter(void)
{
    uint32_t now = now_ms();
    int n = 0;
    for (int i = 0; i < s_m->n; i++) {
        rm_ac_t *a = &s_m->ac[i];
        place(a, now);
        a->ui_label = NO_LABEL;
        if (a->ui_x != HIDDEN) s_order[n++] = (int16_t)i;
    }
    qsort(s_order, n, sizeof *s_order, by_prio);
    for (int k = 0; k < n; k++) {
        rm_ac_t *a = &s_m->ac[s_order[k]];
        if (!s_layer[L_LABELS] && a->d.hex != s_sel) continue;
        for (int slot = 0; slot < 4 && a->ui_label == NO_LABEL; slot++) {
            lv_area_t b = label_box(a->ui_x, a->ui_y, slot);
            int cx = (b.x1 + b.x2) / 2 - C, cy = (b.y1 + b.y2) / 2 - C;
            bool ok = cx * cx + cy * cy < 150 * 150 || a->d.hex == s_sel;
            for (int j = 0; ok && j < n; j++) {
                const rm_ac_t *o = &s_m->ac[s_order[j]];
                lv_area_t sym = { o->ui_x - 8, o->ui_y - 8, o->ui_x + 8, o->ui_y + 8 };
                if (o != a && overlap(&b, &sym)) ok = false;
                if (j < k && o->ui_label != NO_LABEL) {
                    lv_area_t ol = label_box(o->ui_x, o->ui_y, o->ui_label);
                    if (overlap(&b, &ol)) ok = false;
                }
            }
            if (ok) a->ui_label = (uint8_t)slot;
        }
    }
}

/* ---------------------------------------------------------- background ---- */
static void approaches(gfx_t *g, uint32_t now)
{
    for (int k = 0; k < s_m->n_end; k++) {
        const rm_end_t *e = &s_m->end[k];
        if (!rm_active(e, now, true)) continue;
        float x0 = sx(e->tx), y0 = sy(e->ty), x1 = sx(e->tx - 10 * e->ux), y1 = sy(e->ty - 10 * e->uy);
        gfx_line(g, x0, y0, x1, y1, C_ACCENT, 120);
        float t = fmaxf(3.0f, 0.25f * s_ppn);                 /* a tick every 2 NM */
        for (int d = 2; d <= 10 && 2 * s_ppn >= 6; d += 2) {
            float cx = sx(e->tx - d * e->ux), cy = sy(e->ty - d * e->uy);
            gfx_line(g, cx - e->uy * t, cy - e->ux * t, cx + e->uy * t, cy + e->ux * t, C_ACCENT, 120);
        }
    }
}

static void runways(gfx_t *g)
{
    float range = rmap_zoom_nm(s_map, s_zoom);
    for (int k = 0; k + 1 < s_m->n_end; k += 2) {
        const rm_end_t *a = &s_m->end[k], *b = &s_m->end[k + 1];
        const rmap_apt_t *ap = &s_map->apt[a->apt];
        const rmap_rwy_t *r = &s_map->rwy[a->rwy];
        if (ap->kind == RMAP_SMALL && range > 40) continue;
        float x0 = sx(a->tx), y0 = sy(a->ty), x1 = sx(b->tx), y1 = sy(b->ty);
        if (fmaxf(x0, x1) < -10 || fminf(x0, x1) > S + 10 || fmaxf(y0, y1) < -10 || fminf(y0, y1) > S + 10) continue;
        float w = fminf(fmaxf(r->width_m / 1852.0f * s_ppn, 1.3f), 4.0f);
        uint32_t c = r->hard ? C_RWY : C_RWY_SOFT;
        int alpha = ap->kind == RMAP_SMALL ? 150 : 255;
        if (hypotf(x1 - x0, y1 - y0) < 2.5f) gfx_dot(g, (x0 + x1) / 2, (y0 + y1) / 2, 1.4f, c, alpha);
        else gfx_thick(g, x0, y0, x1, y1, w, c, alpha);
    }
}

static void paths(gfx_t *g)
{
    for (int i = 0; i < s_m->n; i++) {
        const rm_ac_t *a = &s_m->ac[i];
        bool sel = a->d.hex == s_sel;
        uint32_t c = ac_color(a);
        float px = sx(a->x), py = sy(a->y), x, y;
        if (s_layer[L_PATHS] || sel)
            for (int k = 0; rm_trail(a, k, &x, &y); k++) {
                float qx = sx(x), qy = sy(y);
                int alpha = (sel ? 220 : 110) * (RM_TRAIL - k) / RM_TRAIL;
                gfx_line(g, px, py, qx, qy, c, alpha);
                px = qx;
                py = qy;
            }
        for (int k = 0; k < RM_DOTS && rm_trail(a, k, &x, &y); k++)   /* history dots */
            if (hypotf(sx(x) - sx(a->x), sy(y) - sy(a->y)) > 4) gfx_dot(g, sx(x), sy(y), 0.9f, c, 200 - 30 * k);
    }
}

static void bg_draw(void)
{
    gfx_t g = { s_px, S, S };
    uint16_t pal[16];
    for (int i = 0; i < 16; i++)                   /* the bake: water cover * 4 + coast */
        pal[i] = gfx_565s(gfx_mix(gfx_mix(C_LAND, C_WATER, (i / 4) * 255 / 3), C_COAST, (i % 4) * 255 / 3));
    if (!rmap_water(s_map, s_centre, s_zoom, pal, s_px, s_wdx, s_wdy))
        for (int i = 0; i < S * S; i++) s_px[i] = pal[0];
    /* range rings, a nice step at least 50 px apart */
    static const float STEP[] = { 0.5f, 1, 2, 5, 10, 20, 25, 50, 100 };
    float step = 100;
    for (unsigned k = 0; k < sizeof STEP / sizeof STEP[0]; k++)
        if (STEP[k] * s_ppn >= 50) { step = STEP[k]; break; }
    for (float d = step; d * s_ppn < C - 4; d += step) gfx_ring(&g, C, C, d * s_ppn, C_RING, 255);
    for (int deg = 0; deg < 360; deg += 5) {        /* compass */
        float t = deg * (float)GEO_RAD, s = sinf(t), c = cosf(t), len = deg % 90 == 0 ? 9 : deg % 30 == 0 ? 6 : 3;
        gfx_line(&g, C + s * (C - 1), C - c * (C - 1), C + s * (C - 1 - len), C - c * (C - 1 - len),
                 deg == 0 ? C_ACCENT : C_FAINT, deg % 30 == 0 ? 220 : 120);
    }
    uint32_t now = now_ms();
    if (s_layer[L_APPROACHES]) approaches(&g, now);
    if (s_layer[L_AIRPORTS]) runways(&g);
    paths(&g);
    float hx, hy;                                  /* home: the centre, unless on an airport */
    geo_xy(&s_m->home, s_me.lat, s_me.lon, &hx, &hy);
    if (hypotf(sx(hx) - C, sy(hy) - C) < C - 6) gfx_dot(&g, sx(hx), sy(hy), 1.6f, C_ACCENT, 255);
    /* LV_CACHE_DEF_SIZE is 0: the buffer is drawn straight from s_bg_dsc, no cache to drop */
    lv_obj_invalidate(s_bg);
}

/* ----------------------------------------------------------- foreground ---- */
/* airport i named on the scope at this zoom, and where it is */
static bool apt_shown(int i, int *x, int *y)
{
    if (!s_layer[L_AIRPORTS] || s_apt_px[2 * i] == HIDDEN) return false;
    *x = s_apt_px[2 * i];
    *y = s_apt_px[2 * i + 1];
    return true;
}

/* where each airport is named at this zoom, once: not in every draw call */
static void apt_place(void)
{
    float range = rmap_zoom_nm(s_map, s_zoom);
    for (int i = 0; i < s_map->n_apt; i++) {
        const rmap_apt_t *ap = &s_map->apt[i];
        int x = (int)lroundf(sx(s_apt_xy[2 * i])), y = (int)lroundf(sy(s_apt_xy[2 * i + 1]));
        bool named = !((ap->kind == RMAP_SMALL && range > 20) || (ap->kind == RMAP_MEDIUM && range > 80) || range > 135) &&
                     (x - C) * (x - C) + (y - C) * (y - C) <= 160 * 160;
        s_apt_px[2 * i] = named ? (int16_t)x : HIDDEN;
        s_apt_px[2 * i + 1] = (int16_t)y;
    }
}

static lv_area_t apt_label_box(int x, int y) { return (lv_area_t){ x + 5, y + 2, x + 5 + 36, y + 2 + 15 }; }

static void fg_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    const lv_area_t *clip = &layer->_clip_area;
    char buf[40];
    lv_draw_label_dsc_t t;
    lv_draw_label_dsc_init(&t);
    t.font = &jost_12;
    t.text_local = 1;
    for (int i = 0; s_layer[L_AIRPORTS] && i < s_map->n_apt; i++) {   /* airport names */
            int x, y;
            if (!apt_shown(i, &x, &y)) continue;
            lv_area_t a = apt_label_box(x, y);
            if (!overlap(&a, clip)) continue;
            snprintf(buf, sizeof buf, "%.4s", s_map->apt[i].ident);
            t.text = buf;
            t.color = COL(i == s_apt ? C_ACCENT : C_FAINT);
            t.align = LV_TEXT_ALIGN_LEFT;
            lv_draw_label(layer, &t, &a);
        }
    uint32_t now = now_ms();
    for (int i = 0; i < s_m->n; i++) {
        const rm_ac_t *a = &s_m->ac[i];
        if (a->ui_x == HIDDEN) continue;
        lv_area_t box = ac_box(a);
        if (!overlap(&box, clip)) continue;
        lv_color_t col = COL(ac_color(a));
        lv_opa_t opa = stale(a, now) ? LV_OPA_40 : LV_OPA_COVER;
        bool sel = a->d.hex == s_sel;
        if (s_layer[L_VECTORS] && !a->d.ground) {
            int vx, vy;
            vector_end(a, &vx, &vy);
            lv_draw_line_dsc_t l;
            lv_draw_line_dsc_init(&l);
            l.p1.x = a->ui_x;
            l.p1.y = a->ui_y;
            l.p2.x = vx;
            l.p2.y = vy;
            l.width = 1;
            l.color = col;
            l.opa = opa * 6 / 10;
            lv_draw_line(layer, &l);
        }
        if (sel) {
            lv_draw_arc_dsc_t r;
            lv_draw_arc_dsc_init(&r);
            r.center.x = a->ui_x;
            r.center.y = a->ui_y;
            r.radius = 13;
            r.width = 2;
            r.start_angle = 0;
            r.end_angle = 360;
            r.color = COL(C_ACCENT);
            lv_draw_arc(layer, &r);
        }
        lv_draw_image_dsc_t d;
        lv_draw_image_dsc_init(&d);
        d.src = &s_spr[a->kind * ROTS + a->ui_rot];
        d.recolor = col;
        d.recolor_opa = LV_OPA_COVER;
        d.opa = opa;
        lv_area_t sa = { a->ui_x - 8, a->ui_y - 8, a->ui_x + 7, a->ui_y + 7 };
        lv_draw_image(layer, &d, &sa);
        if ((s_layer[L_LABELS] || sel) && a->ui_label != NO_LABEL) {
            lv_area_t la = label_box(a->ui_x, a->ui_y, a->ui_label);
            if (!overlap(&la, clip)) continue;
            label_text(a, buf, sizeof buf);
            t.text = buf;
            t.color = col;
            t.opa = opa;
            t.align = a->ui_label & 2 ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_LEFT;
            lv_draw_label(layer, &t, &la);
        }
    }
}

/* -------------------------------------------------------- card, details ---- */
static int sel_index(void) { return s_sel ? rm_find(s_m, s_sel) : -1; }

static void fmt_alt(const rm_ac_t *a, char *buf, size_t n)
{
    if (a->d.ground) snprintf(buf, n, "GND");
    else if (!(a->d.have & RJ_ALT)) snprintf(buf, n, "-");
    else snprintf(buf, n, "%d,%03d", (int)(a->d.alt / 1000), abs((int)(a->d.alt % 1000)));
    if ((a->d.have & RJ_ALT) && !a->d.ground && a->d.alt < 1000) snprintf(buf, n, "%d", (int)a->d.alt);
}

static void fmt_from_you(const rm_ac_t *a, char *buf, size_t n, bool bearing)
{
    float x, y, t;
    double lat, lon;
    rm_pos(a, now_ms(), &x, &y, &t);
    geo_ll(&s_m->home, x, y, &lat, &lon);          /* the centre's NM, then home's */
    geo_xy(&s_me, lat, lon, &x, &y);
    float d = hypotf(x, y), b = fmodf(atan2f(x, y) / (float)GEO_RAD + 360, 360);
    if (bearing) snprintf(buf, n, d < 10 ? "%.1f NM %03.0f\xC2\xB0" : "%.0f NM %03.0f\xC2\xB0", d, b);
    else snprintf(buf, n, d < 10 ? "%.1f" : "%.0f", d);
}

static void sub_text(const rm_ac_t *a, char *buf, size_t n)
{
    const char *parts[3] = { a->d.desc[0] ? a->d.desc : a->d.type, a->d.op, a->d.reg };
    size_t k = 0;
    buf[0] = 0;
    for (int i = 0; i < 3; i++) {
        if (!parts[i][0] || (i == 2 && !a->d.flight[0])) continue;      /* the reg is the title then */
        k += snprintf(buf + k, k < n ? n - k : 0, "%s%s", k ? " \xC2\xB7 " : "", parts[i]);
    }
}

static void card_update(void)
{
    int i = sel_index();
    if (i < 0) {
        lv_obj_set_hidden(s_card, true);
        return;
    }
    const rm_ac_t *a = &s_m->ac[i];
    char buf[64];
    callsign(a, buf, sizeof buf);
    lv_label_set_text(s_card_cs, buf);
    sub_text(a, buf, sizeof buf);
    lv_label_set_text(s_card_sub, buf);
    fmt_alt(a, buf, sizeof buf);
    lv_label_set_text(s_card_v[0], buf);
    snprintf(buf, sizeof buf, a->d.have & RJ_GS ? "%.0f" : "-", a->d.gs);
    lv_label_set_text(s_card_v[1], buf);
    fmt_from_you(a, buf, sizeof buf, false);
    lv_label_set_text(s_card_v[2], buf);
    lv_obj_set_y(s_card, s_card_top ? 0 : S - lv_obj_get_height(s_card));
    lv_obj_set_style_pad_top(s_card, s_card_top ? 56 : 16, 0);
    lv_obj_set_hidden(s_card, false);
}

static void select_ac(uint32_t hex)
{
    if (hex == s_sel) {                             /* the same, or nothing again: no redraw */
        card_update();
        return;
    }
    int old = sel_index();
    if (old >= 0) invalidate_ac(&s_m->ac[old]);
    s_sel = hex;
    int i = sel_index();
    if (i >= 0) {
        s_card_top = s_m->ac[i].ui_y > C;          /* the card on the half the aircraft isn't */
        place(&s_m->ac[i], now_ms());
    }
    declutter();                                    /* its label first, or the label it had gone */
    bg_draw();                                      /* its path */
    lv_obj_invalidate(s_fg);
    card_update();
}

static void det_update(void)
{
    int i = sel_index();
    if (i < 0) {
        lv_obj_set_hidden(s_det, true);
        return;
    }
    const rm_ac_t *a = &s_m->ac[i];
    const rj_ac_t *d = &a->d;
    char buf[48];
    callsign(a, buf, sizeof buf);
    lv_label_set_text(s_det_cs, buf);
    sub_text(a, buf, sizeof buf);
    lv_label_set_text(s_det_sub, buf);
    char v[10][32];
    fmt_alt(a, v[0], sizeof v[0]);
    if (d->have & RJ_ALT && !d->ground) strncat(v[0], " ft", sizeof v[0] - strlen(v[0]) - 1);
    if (d->have & RJ_VS) snprintf(v[1], sizeof v[1], "%+.0f ft/min", d->vs);
    else snprintf(v[1], sizeof v[1], "-");
    snprintf(v[2], sizeof v[2], d->have & RJ_GS ? "%.0f kt" : "-", d->gs);
    if (d->have & RJ_TAS && d->have & RJ_MACH) snprintf(v[3], sizeof v[3], "%.0f kt \xC2\xB7 M%.2f", d->tas, d->mach);
    else if (d->have & RJ_TAS) snprintf(v[3], sizeof v[3], "%.0f kt", d->tas);
    else if (d->have & RJ_IAS) snprintf(v[3], sizeof v[3], "%.0f kt IAS", d->ias);
    else snprintf(v[3], sizeof v[3], "-");
    snprintf(v[4], sizeof v[4], d->have & RJ_TRK ? "%03.0f\xC2\xB0" : "-", d->trk);
    snprintf(v[5], sizeof v[5], d->have & RJ_HDG ? "%03.0f\xC2\xB0" : "-", d->hdg);
    if (d->have & RJ_WIND) {
        snprintf(v[6], sizeof v[6], "%03.0f\xC2\xB0 %.0f kt", d->wd, d->ws);
    } else if ((d->have & (RJ_TAS | RJ_HDG | RJ_GS | RJ_TRK)) == (RJ_TAS | RJ_HDG | RJ_GS | RJ_TRK)) {
        /* ground velocity - air velocity: the wind blows that way */
        float gx = d->gs * sinf(d->trk * (float)GEO_RAD), gy = d->gs * cosf(d->trk * (float)GEO_RAD);
        float wx = gx - d->tas * sinf(d->hdg * (float)GEO_RAD), wy = gy - d->tas * cosf(d->hdg * (float)GEO_RAD);
        snprintf(v[6], sizeof v[6], "%03.0f\xC2\xB0 %.0f kt", fmodf(atan2f(-wx, -wy) / (float)GEO_RAD + 360, 360), hypotf(wx, wy));
    } else {
        snprintf(v[6], sizeof v[6], "-");
    }
    snprintf(v[7], sizeof v[7], "%s", d->squawk[0] ? d->squawk : "-");
    fmt_from_you(a, v[8], sizeof v[8], true);
    snprintf(v[9], sizeof v[9], "%.0f s ago", (int32_t)(now_ms() - a->fix_ms) / 1000.0f);
    for (int k = 0; k < 10; k++) {
        lv_label_set_text(s_det_v[k], v[k]);
        lv_obj_set_style_text_color(s_det_v[k], COL(k == 7 && emergency(a) ? C_CORAL : C_TEXT), 0);
    }
}

static void det_close_cb(lv_event_t *e) { lv_obj_set_hidden(s_det, true); }
static void card_cb(lv_event_t *e)
{
    det_update();
    lv_obj_set_hidden(s_det, false);
}

/* --------------------------------------------------------- layer menu ---- */
static const struct { const char *icon, *name; int x, y; } MENU[L_N] = {
    [L_AIRPORTS] = { ICON_FLIGHT, "Airports", 30, 222 },
    [L_APPROACHES] = { ICON_LAND, "Approaches", 26, 82 },
    [L_PATHS] = { ICON_ROUTE, "Paths", 148, 10 },
    [L_VECTORS] = { ICON_VECTOR, "Vectors", 266, 82 },
    [L_LABELS] = { ICON_LABEL, "Labels", 266, 222 },
};

static void menu_paint(void)
{
    for (int k = 0; k < L_N; k++)
        lv_obj_set_style_text_color(s_menu_btn[k], COL(s_layer[k] ? C_ACCENT : C_MUTED), LV_PART_MAIN);
}

static void redraw_all(void)
{
    declutter();
    bg_draw();
    lv_obj_invalidate(s_fg);
}

static void menu_toggle_cb(lv_event_t *e)
{
    int k = (int)(intptr_t)lv_event_get_user_data(e);
    s_layer[k] = !s_layer[k];
    menu_paint();
    redraw_all();
}

static void menu_close_cb(lv_event_t *e) { lv_obj_set_hidden(s_menu, true); }
static void menu_exit_cb(lv_event_t *e)
{
    if (s_cb && s_cb->exit) s_cb->exit();
}

static lv_obj_t *menu_button(lv_obj_t *parent, const char *icon, const char *name, int x, int y, int w)
{
    lv_obj_t *b = lv_obj_create(parent);
    plain(b);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, 56);
    lv_obj_set_clickable(b, true);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(b, 2, 0);
    lv_obj_t *i = lv_label_create(b);
    lv_obj_set_style_text_font(i, &icons_26, 0);
    lv_label_set_text(i, icon);
    lv_obj_t *t = lv_label_create(b);
    lv_obj_set_style_text_font(t, &jost_12, 0);
    lv_label_set_text(t, name);
    return b;
}

/* ------------------------------------------------------------- centres ---- */
static void apt_xy(void)
{
    for (int i = 0; i < s_map->n_apt; i++)
        geo_xy(&s_m->home, s_map->apt[i].lat / 1e6, s_map->apt[i].lon / 1e6, &s_apt_xy[2 * i], &s_apt_xy[2 * i + 1]);
}

static void centre_name(void)
{
    lv_label_set_text(lv_obj_get_child(s_menu_ctr, 1), s_map->centre[s_centre].name);
}

static void pick_close_cb(lv_event_t *e) { lv_obj_set_hidden(s_pick, true); }

static void apt_select(int i);

static void centre_on(int k)
{
    if (k == s_centre || k < 0 || k >= s_map->n_centre) return;
    apt_select(-1);
    if (s_cb && s_cb->centred) s_cb->centred(k);   /* the model, around the new centre */
    s_centre = k;
    apt_xy();
    for (int i = 0; i < s_m->n; i++) s_m->ac[i].ui_x = HIDDEN;   /* placed afresh */
    centre_name();
    set_zoom(s_zoom);                              /* its water, the label, the feed's area */
    redraw_all();
}

static void pick_go_cb(lv_event_t *e)
{
    lv_obj_set_hidden(s_pick, true);
    lv_obj_set_hidden(s_menu, true);
    centre_on((int)lv_roller_get_selected(s_roller));
}

static void menu_centre_cb(lv_event_t *e)
{
    lv_roller_set_selected(s_roller, (uint32_t)s_centre, LV_ANIM_OFF);
    lv_obj_set_hidden(s_pick, false);
}

static void pick_build(void)
{
    s_pick = lv_obj_create(s_scr);
    plain(s_pick);
    lv_obj_set_size(s_pick, S, S);
    lv_obj_set_style_bg_color(s_pick, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_pick, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_pick, true);
    lv_obj_add_event_cb(s_pick, pick_close_cb, LV_EVENT_CLICKED, NULL);   /* anywhere else: back */
    lv_obj_t *t = text(s_pick, &jost_16, C_MUTED);
    lv_label_set_text(t, "Centre on");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 44);
    size_t n = 1;
    for (int k = 0; k < s_map->n_centre; k++) n += strlen(s_map->centre[k].name) + 1;
    char *opts = RADAR_CALLOC(n, 1);
    if (opts) {
        for (int k = 0; k < s_map->n_centre; k++) {
            strcat(opts, s_map->centre[k].name);
            if (k < s_map->n_centre - 1) strcat(opts, "\n");
        }
    }
    s_roller = lv_roller_create(s_pick);
    lv_roller_set_options(s_roller, opts ? opts : "Home", LV_ROLLER_MODE_NORMAL);   /* copied */
    RADAR_FREE(opts);
    lv_roller_set_visible_row_count(s_roller, 5);
    lv_obj_set_width(s_roller, 260);
    lv_obj_set_style_text_font(s_roller, &jost_16, 0);
    lv_obj_set_style_text_color(s_roller, COL(C_MUTED), 0);
    lv_obj_set_style_text_align(s_roller, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_line_space(s_roller, 14, 0);
    lv_obj_set_style_bg_opa(s_roller, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_roller, 0, 0);
    lv_obj_set_style_text_font(s_roller, &jost_20, LV_PART_SELECTED);
    lv_obj_set_style_text_color(s_roller, COL(C_ACCENT), LV_PART_SELECTED);
    lv_obj_set_style_bg_opa(s_roller, LV_OPA_TRANSP, LV_PART_SELECTED);
    lv_obj_align(s_roller, LV_ALIGN_CENTER, 0, -6);
    lv_obj_t *go = lv_obj_create(s_pick);
    plain(go);
    lv_obj_set_size(go, 120, 44);
    lv_obj_set_style_radius(go, 22, 0);
    lv_obj_set_style_bg_color(go, lv_color_hex(0x214B48), 0);
    lv_obj_set_style_bg_opa(go, LV_OPA_COVER, 0);
    lv_obj_set_clickable(go, true);
    lv_obj_align(go, LV_ALIGN_BOTTOM_MID, 0, -40);
    lv_obj_t *gl = text(go, &jost_16, C_TEXT);
    lv_label_set_text(gl, "Show");
    lv_obj_center(gl);
    lv_obj_add_event_cb(go, pick_go_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_set_hidden(s_pick, true);
}

static void menu_build(void)
{
    s_menu = lv_obj_create(s_scr);
    plain(s_menu);
    lv_obj_set_size(s_menu, S, S);
    lv_obj_set_style_bg_color(s_menu, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_menu, 214, 0);
    lv_obj_set_clickable(s_menu, true);
    for (int k = 0; k < L_N; k++) {
        s_menu_btn[k] = menu_button(s_menu, MENU[k].icon, MENU[k].name, MENU[k].x, MENU[k].y, k == L_APPROACHES ? 72 : 64);
        lv_obj_add_event_cb(s_menu_btn[k], menu_toggle_cb, LV_EVENT_CLICKED, (void *)(intptr_t)k);
    }
    lv_obj_t *x = menu_button(s_menu, ICON_EXIT, "Exit", 152, 293, 56);
    lv_obj_set_style_text_color(x, COL(C_CORAL), 0);
    lv_obj_add_event_cb(x, menu_exit_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *c = text(s_menu, &jost_16, C_TEXT);
    lv_label_set_text(c, "Layers");
    lv_obj_align(c, LV_ALIGN_CENTER, 0, -46);
    s_menu_ctr = menu_button(s_menu, ICON_CENTRE, "", 120, 148, 120);      /* the centre: the list */
    lv_obj_set_style_text_color(s_menu_ctr, COL(C_ACCENT), 0);
    lv_obj_add_event_cb(s_menu_ctr, menu_centre_cb, LV_EVENT_CLICKED, NULL);
    centre_name();
    lv_obj_add_event_cb(s_menu, menu_close_cb, LV_EVENT_CLICKED, NULL);   /* anywhere else */
    menu_paint();
    lv_obj_set_hidden(s_menu, true);
}

/* -------------------------------------------------------- airport card ---- */
static bool s_apc_top;

static int apt_centre(int i)                       /* the map centre airport i is, 0: none */
{
    for (int k = 1; k < s_map->n_centre; k++)
        if (!memcmp(s_map->centre[k].ident, s_map->apt[i].ident, 4)) return k;
    return 0;
}

static void ids(char *buf, size_t n, size_t *k, const char *id)   /* "24", "24 · 18R" */
{
    if (*k + 12 < n) *k += snprintf(buf + *k, n - *k, "%s%.4s", *k ? " \xC2\xB7 " : "", id);
}

static void apc_update(void)
{
    if (s_apt < 0) {
        lv_obj_set_hidden(s_apc, true);
        return;
    }
    const rmap_apt_t *ap = &s_map->apt[s_apt];
    char buf[112], arr[32] = "", dep[32] = "";
    if (ap->iata[0]) snprintf(buf, sizeof buf, "%.4s \xC2\xB7 %.3s", ap->ident, ap->iata);
    else snprintf(buf, sizeof buf, "%.4s", ap->ident);
    lv_label_set_text(s_apc_id, buf);
    float x, y;
    geo_xy(&s_me, ap->lat / 1e6, ap->lon / 1e6, &x, &y);
    float d = hypotf(x, y);
    snprintf(buf, sizeof buf, d < 10 ? "%.24s \xC2\xB7 %.1f NM" : "%.24s \xC2\xB7 %.0f NM", ap->name, d);
    lv_label_set_text(s_apc_name, buf);
    size_t k = 0;
    buf[0] = 0;
    for (int r = 0; r < ap->n_rwy && k + 14 < sizeof buf; r++) {
        const rmap_rwy_t *w = &s_map->rwy[ap->first_rwy + r];
        k += snprintf(buf + k, sizeof buf - k, "%s%.4s/%.4s", k ? "   " : "", w->le_id, w->he_id);
    }
    lv_label_set_text(s_apc_rwy, ap->n_rwy ? buf : "No runways");
    uint32_t now = now_ms();
    size_t ka = 0, kd = 0;
    for (int i = 0; i < s_m->n_end; i++) {          /* the runways in use, as seen from the traffic */
        const rm_end_t *e = &s_m->end[i];
        if (e->apt != s_apt) continue;
        if (rm_active(e, now, true)) ids(arr, sizeof arr, &ka, e->id);
        if (rm_active(e, now, false)) ids(dep, sizeof dep, &kd, e->id);
    }
    if (ka && kd) snprintf(buf, sizeof buf, "Landing %s  \xC2\xB7  Taking off %s", arr, dep);
    else if (ka) snprintf(buf, sizeof buf, "Landing %s", arr);
    else if (kd) snprintf(buf, sizeof buf, "Taking off %s", dep);
    else snprintf(buf, sizeof buf, "No runway in use seen");
    lv_label_set_text(s_apc_use, buf);
    lv_obj_set_style_text_color(s_apc_use, COL(ka || kd ? C_ACCENT : C_FAINT), 0);
    int c = apt_centre(s_apt);
    lv_obj_set_hidden(s_apc_go, !c || c == s_centre);
    lv_obj_set_style_pad_top(s_apc, s_apc_top ? 52 : 16, 0);
    lv_obj_set_style_pad_bottom(s_apc, s_apc_top ? 16 : 34, 0);
    lv_obj_set_hidden(s_apc, false);
    lv_obj_update_layout(s_apc);
    lv_obj_set_y(s_apc, s_apc_top ? 0 : S - lv_obj_get_height(s_apc));
}

static void apt_invalidate(int i)
{
    int x, y;
    if (i < 0 || !apt_shown(i, &x, &y)) return;
    lv_area_t a = apt_label_box(x, y);
    lv_obj_invalidate_area(s_fg, &a);
}

static void apt_select(int i)
{
    if (i != s_apt) {
        apt_invalidate(s_apt);
        s_apt = i;
        apt_invalidate(i);
    }
    int x, y;
    if (i >= 0) s_apc_top = !apt_shown(i, &x, &y) || y > C;   /* the half the airport isn't */
    apc_update();
}

static void apc_close_cb(lv_event_t *e) { apt_select(-1); }
static void apc_go_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    if (s_apt >= 0) centre_on(apt_centre(s_apt));
}

static void apc_build(void)
{
    s_apc = lv_obj_create(s_scr);
    plain(s_apc);
    lv_obj_set_size(s_apc, S, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(s_apc, lv_color_hex(0x090908), 0);
    lv_obj_set_style_bg_opa(s_apc, LV_OPA_COVER, 0);     /* opaque: LVGL draws nothing under it */
    lv_obj_set_clickable(s_apc, true);
    lv_obj_set_flex_flow(s_apc, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_apc, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_apc, 3, 0);
    s_apc_id = text(s_apc, &jost_20, C_TEXT);
    s_apc_name = text(s_apc, &jost_14, C_MUTED);
    s_apc_rwy = text(s_apc, &jost_14, C_TEXT);
    s_apc_use = text(s_apc, &jost_14, C_FAINT);
    lv_obj_t *const wide[] = { s_apc_name, s_apc_rwy, s_apc_use };
    for (int k = 0; k < 3; k++) {
        lv_obj_set_width(wide[k], 260);
        lv_label_set_long_mode(wide[k], LV_LABEL_LONG_MODE_DOTS);
    }
    s_apc_go = lv_obj_create(s_apc);
    plain(s_apc_go);
    lv_obj_set_size(s_apc_go, 132, 38);
    lv_obj_set_style_margin_top(s_apc_go, 6, 0);
    lv_obj_set_style_radius(s_apc_go, 19, 0);
    lv_obj_set_style_bg_color(s_apc_go, lv_color_hex(0x214B48), 0);
    lv_obj_set_style_bg_opa(s_apc_go, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_apc_go, true);
    lv_obj_t *gl = text(s_apc_go, &jost_16, C_TEXT);
    lv_label_set_text(gl, "Centre here");
    lv_obj_center(gl);
    lv_obj_add_event_cb(s_apc_go, apc_go_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(s_apc, apc_close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_set_hidden(s_apc, true);
}

/* the airport named nearest p (its dot or its name), -1 */
static int apt_at(int px, int py)
{
    int best = -1, bd = 20 * 20;
    for (int i = 0; i < s_map->n_apt; i++) {
        int x, y;
        if (!apt_shown(i, &x, &y)) continue;
        int d0 = (x - px) * (x - px) + (y - py) * (y - py);
        int d1 = (x + 23 - px) * (x + 23 - px) + (y + 10 - py) * (y + 10 - py);
        int d = d0 < d1 ? d0 : d1;
        if (d < bd) {
            bd = d;
            best = i;
        }
    }
    return best;
}

/* -------------------------------------------------------------- input ---- */
static void tap_cb(lv_event_t *e)
{
    lv_point_t p;
    lv_indev_get_point(lv_indev_active(), &p);
    uint32_t best = 0;
    int bd = 22 * 22;
    for (int i = 0; i < s_m->n; i++) {
        const rm_ac_t *a = &s_m->ac[i];
        if (a->ui_x == HIDDEN) continue;
        int d = (a->ui_x - p.x) * (a->ui_x - p.x) + (a->ui_y - p.y) * (a->ui_y - p.y);
        if (d < bd) {
            bd = d;
            best = a->d.hex;
        }
    }
    if (best) {                                     /* an aircraft first: they are what moves */
        apt_select(-1);
        select_ac(best);
        return;
    }
    select_ac(0);
    apt_select(apt_at(p.x, p.y));                   /* an airport, or nothing: both cards go */
}

static void long_cb(lv_event_t *e) { lv_obj_set_hidden(s_menu, false); }

/* the scope can't be seen: the details, or the menu or list over it (they would be redrawn
 * under every aircraft box for nothing) */
static bool covered(void)
{
    return !lv_obj_is_hidden(s_det) || !lv_obj_is_hidden(s_menu) || !lv_obj_is_hidden(s_pick);
}

static void tick_cb(lv_timer_t *t)
{
    uint32_t now = now_ms();
    if (!covered()) {                                  /* when it is again, they move on from there */
        s_batching = true;
        for (int i = 0; i < s_m->n; i++) place(&s_m->ac[i], now);
        s_batching = false;
        dirty_flush();
    }
    if (s_flash_until && (int32_t)(now - s_flash_until) >= 0) {
        lv_obj_set_hidden(s_flash, true);
        s_flash_until = 0;
    }
    if ((int32_t)(now - s_card_ms) >= 1000) {
        s_card_ms = now;
        if (s_sel && sel_index() < 0) select_ac(0);    /* it went */
        if (!lv_obj_is_hidden(s_card)) card_update();
        if (!lv_obj_is_hidden(s_det)) det_update();
        if (!lv_obj_is_hidden(s_apc)) apc_update();      /* the runways in use */
        status_update();                                /* the age */
    }
}

/* ---------------------------------------------------------- the screens ---- */
static const char *const ROW_NAME[RADAR_ROWS] = { "Wi-Fi", "Map", "Traffic" };

void radar_ui_loading(const radar_ui_cb_t *cb)
{
    s_cb = cb;
    s_scr = lv_obj_create(NULL);
    plain(s_scr);
    lv_obj_set_style_bg_color(s_scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    s_load = lv_obj_create(s_scr);
    plain(s_load);
    lv_obj_set_size(s_load, S, S);
    lv_obj_set_style_bg_color(s_load, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_load, LV_OPA_COVER, 0);
    lv_obj_t *sp = lv_spinner_create(s_load);
    lv_spinner_set_anim_params(sp, 1400, 60);
    lv_obj_set_size(sp, S - 14, S - 14);
    lv_obj_center(sp);
    lv_obj_set_style_arc_width(sp, 2, LV_PART_MAIN);
    lv_obj_set_style_arc_color(sp, lv_color_hex(0x1C1B19), LV_PART_MAIN);
    lv_obj_set_style_arc_width(sp, 2, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(sp, COL(C_ACCENT), LV_PART_INDICATOR);
    lv_obj_t *title = text(s_load, &jost_light_26, C_TEXT);
    lv_label_set_text(title, "Radar");
    lv_obj_align(title, LV_ALIGN_CENTER, 0, -78);
    for (int r = 0; r < RADAR_ROWS; r++) {
        lv_obj_t *row = lv_obj_create(s_load);
        plain(row);
        lv_obj_set_size(row, 220, 24);
        lv_obj_align(row, LV_ALIGN_CENTER, 0, -26 + 32 * r);
        s_row_dot[r] = lv_obj_create(row);
        plain(s_row_dot[r]);
        lv_obj_set_size(s_row_dot[r], 7, 7);
        lv_obj_set_style_radius(s_row_dot[r], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(s_row_dot[r], LV_OPA_COVER, 0);
        lv_obj_align(s_row_dot[r], LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_t *n = text(row, &jost_16, C_TEXT);
        lv_label_set_text(n, ROW_NAME[r]);
        lv_obj_align(n, LV_ALIGN_LEFT_MID, 16, 0);
        s_row_txt[r] = text(row, &jost_14, C_MUTED);
        lv_obj_set_width(s_row_txt[r], 130);
        lv_label_set_long_mode(s_row_txt[r], LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_align(s_row_txt[r], LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(s_row_txt[r], LV_ALIGN_RIGHT_MID, 0, 0);
        radar_ui_row(r, RADAR_WAIT, "");
    }
    lv_obj_t *credit = text(s_load, &jost_12, C_FAINT);
    lv_label_set_text(credit, "\xC2\xA9 OpenMapTiles \xC2\xA9 OpenStreetMap contributors\nOurAirports \xC2\xB7 airplanes.live \xC2\xB7 adsb.lol");
    lv_obj_align(credit, LV_ALIGN_CENTER, 0, 96);
    lv_screen_load(s_scr);
}

void radar_ui_row(int row, int state, const char *txt)
{
    if (row < 0 || row >= RADAR_ROWS) return;
    s_row_state[row] = state;
    snprintf(s_row_text[row], sizeof s_row_text[row], "%s", txt);
    if (!s_load) return;
    static const uint32_t DOT[] = { 0x3A3734, C_ACCENT, C_ACCENT, C_CORAL };
    lv_obj_set_style_bg_color(s_row_dot[row], COL(DOT[state]), 0);
    lv_obj_set_style_bg_opa(s_row_dot[row], state == RADAR_BUSY ? LV_OPA_60 : LV_OPA_COVER, 0);
    lv_label_set_text(s_row_txt[row], txt);
    lv_obj_set_style_text_color(s_row_txt[row], COL(state == RADAR_FAILED ? C_CORAL : C_MUTED), 0);
}

static void set_zoom(int z)
{
    if (z < 0) z = 0;
    if (z > s_map->n_zoom - 1) z = s_map->n_zoom - 1;
    s_zoom = z;
    float range = rmap_zoom_nm(s_map, z);
    s_ppn = C / range;
    float bx, by;                                    /* where the water was baked from */
    const rmap_centre_t *ct = &s_map->centre[s_centre];
    geo_xy(&s_m->home, ct->lat / 1e6, ct->lon / 1e6, &bx, &by);
    apt_place();
    s_wdx = (int)lroundf(bx * s_ppn);
    s_wdy = (int)lroundf(-by * s_ppn);
    char buf[16];
    range_text(range, buf, sizeof buf);
    if (s_centre) lv_label_set_text_fmt(s_range, "%.4s \xC2\xB7 %s NM", ct->ident, buf);
    else lv_label_set_text_fmt(s_range, "%s NM", buf);
    lv_label_set_text(s_flash_n, buf);
    if (s_cb && s_cb->zoomed) s_cb->zoomed(range);
}

bool radar_ui_open(const rmap_t *map, rm_t *model, int zoom, int centre, double lat, double lon)
{
    s_map = map;
    s_m = model;
    s_centre = centre >= 0 && centre < map->n_centre ? centre : 0;
    geo_home(&s_me, lat, lon);
    s_px = RADAR_CALLOC(S * S, sizeof *s_px);
    s_spr = RADAR_CALLOC(GFX_KINDS * ROTS, sizeof *s_spr);
    s_spr_px = RADAR_CALLOC(GFX_KINDS * ROTS, GFX_SPRITE * GFX_SPRITE);
    s_apt_xy = RADAR_CALLOC(map->n_apt ? 2 * map->n_apt : 1, sizeof *s_apt_xy);
    s_apt_px = RADAR_CALLOC(map->n_apt ? 2 * map->n_apt : 1, sizeof *s_apt_px);
    s_order = RADAR_CALLOC(RM_MAX, sizeof *s_order);
    if (!s_px || !s_spr || !s_spr_px || !s_apt_xy || !s_apt_px || !s_order) {
        radar_ui_close();
        return false;
    }
    for (int k = 0; k < GFX_KINDS * ROTS; k++) {
        uint8_t *px = s_spr_px + k * GFX_SPRITE * GFX_SPRITE;
        gfx_plane(px, k / ROTS, (k % ROTS) * 10.0f);
        lv_image_dsc_t *d = &s_spr[k];
        d->header.magic = LV_IMAGE_HEADER_MAGIC;
        d->header.cf = LV_COLOR_FORMAT_A8;
        d->header.w = d->header.h = GFX_SPRITE;
        d->header.stride = GFX_SPRITE;
        d->data_size = GFX_SPRITE * GFX_SPRITE;
        d->data = px;
    }
    apt_xy();
    s_bg_dsc = (lv_image_dsc_t){ 0 };
    s_bg_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_bg_dsc.header.cf = LV_COLOR_FORMAT_RGB565_SWAPPED;
    s_bg_dsc.header.w = s_bg_dsc.header.h = S;
    s_bg_dsc.header.stride = S * 2;
    s_bg_dsc.data_size = S * S * 2;
    s_bg_dsc.data = (const uint8_t *)s_px;

    s_bg = lv_image_create(s_scr);
    lv_image_set_src(s_bg, &s_bg_dsc);
    lv_obj_set_pos(s_bg, 0, 0);
    lv_obj_move_to_index(s_bg, 0);
    s_fg = lv_obj_create(s_scr);
    plain(s_fg);
    lv_obj_set_size(s_fg, S, S);
    lv_obj_set_clickable(s_fg, true);
    lv_obj_move_to_index(s_fg, 1);
    lv_obj_add_event_cb(s_fg, fg_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(s_fg, tap_cb, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(s_fg, long_cb, LV_EVENT_LONG_PRESSED, NULL);
    s_range = text(s_fg, &jost_14, C_MUTED);
    lv_obj_align(s_range, LV_ALIGN_TOP_MID, 0, 16);
    s_status = text(s_fg, &jost_12, C_MUTED);
    lv_obj_align(s_status, LV_ALIGN_BOTTOM_MID, 0, -14);
    s_flash = lv_obj_create(s_fg);                  /* the zoom, big, for a moment */
    plain(s_flash);
    lv_obj_set_size(s_flash, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_flash, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_flash, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_clickable(s_flash, false);
    s_flash_n = text(s_flash, &jost_light_44, C_TEXT);
    lv_obj_t *nm = text(s_flash, &jost_16, C_MUTED);
    lv_label_set_text(nm, " NM");
    lv_obj_set_style_pad_bottom(nm, 8, 0);
    lv_obj_align(s_flash, LV_ALIGN_CENTER, 0, -10);
    lv_obj_set_hidden(s_flash, true);

    s_card = lv_obj_create(s_scr);
    plain(s_card);
    lv_obj_set_size(s_card, S, 150);
    lv_obj_set_style_bg_color(s_card, lv_color_hex(0x090908), 0);
    lv_obj_set_style_bg_opa(s_card, LV_OPA_COVER, 0);   /* opaque: LVGL draws nothing under it */
    lv_obj_set_clickable(s_card, true);
    lv_obj_set_flex_flow(s_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    s_card_cs = text(s_card, &jost_20, C_TEXT);
    s_card_sub = text(s_card, &jost_14, C_MUTED);
    lv_obj_set_width(s_card_sub, 240);
    lv_label_set_long_mode(s_card_sub, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_t *cols = lv_obj_create(s_card);
    plain(cols);
    lv_obj_set_clickable(cols, false);              /* a tap anywhere on the card is the card's */
    lv_obj_set_size(cols, 270, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_top(cols, 6, 0);
    lv_obj_set_flex_flow(cols, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(cols, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    static const char *const CAP[3] = { "FEET", "KNOTS", "NM AWAY" };
    for (int k = 0; k < 3; k++) {
        lv_obj_t *c = lv_obj_create(cols);
        plain(c);
        lv_obj_set_clickable(c, false);
        lv_obj_set_size(c, 86, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        s_card_v[k] = text(c, &jost_light_26, C_TEXT);
        s_card_c[k] = text(c, &jost_12, C_FAINT);
        lv_label_set_text(s_card_c[k], CAP[k]);
    }
    lv_obj_add_event_cb(s_card, card_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_set_hidden(s_card, true);

    s_det = lv_obj_create(s_scr);
    plain(s_det);
    lv_obj_set_size(s_det, S, S);
    lv_obj_set_style_bg_color(s_det, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_det, LV_OPA_COVER, 0);
    lv_obj_set_clickable(s_det, true);
    s_det_cs = text(s_det, &jost_light_26, C_TEXT);
    lv_obj_align(s_det_cs, LV_ALIGN_TOP_MID, 0, 40);
    s_det_sub = text(s_det, &jost_14, C_MUTED);
    lv_obj_set_width(s_det_sub, 250);
    lv_label_set_long_mode(s_det_sub, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(s_det_sub, LV_ALIGN_TOP_MID, 0, 74);
    static const char *const DCAP[10] = { "ALTITUDE", "VERTICAL", "GROUND SPEED", "AIRSPEED", "TRACK", "HEADING",
                                          "WIND THERE", "SQUAWK", "FROM YOU", "SEEN" };
    for (int k = 0; k < 10; k++) {
        int x = k % 2 ? 184 : 56, y = 104 + (k / 2) * 40;
        s_det_c[k] = text(s_det, &jost_12, C_FAINT);
        lv_label_set_text(s_det_c[k], DCAP[k]);
        lv_obj_set_style_text_align(s_det_c[k], LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_pos(s_det_c[k], x, y);
        s_det_v[k] = text(s_det, &jost_16, C_TEXT);
        lv_obj_set_style_text_align(s_det_v[k], LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_pos(s_det_v[k], x, y + 14);
    }
    lv_obj_add_event_cb(s_det, det_close_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_set_hidden(s_det, true);

    apc_build();
    menu_build();
    pick_build();
    if (s_load) lv_obj_move_foreground(s_load);
    set_zoom(zoom);
    redraw_all();
    s_tick = lv_timer_create(tick_cb, TICK_MS, NULL);
    return true;
}

void radar_ui_close(void)
{
    if (s_tick) lv_timer_delete(s_tick);
    s_tick = NULL;
    RADAR_FREE(s_px);
    RADAR_FREE(s_spr);
    RADAR_FREE(s_spr_px);
    RADAR_FREE(s_apt_xy);
    RADAR_FREE(s_apt_px);
    RADAR_FREE(s_order);
    s_px = NULL;
    s_spr = NULL;
    s_spr_px = NULL;
    s_apt_xy = NULL;
    s_apt_px = NULL;
    s_order = NULL;
    s_bg = s_fg = NULL;
    s_apt = -1;
}

bool radar_ui_knob(int delta)
{
    if (!s_fg) return false;
    if (!lv_obj_is_hidden(s_pick)) {                   /* the list: clockwise goes down it */
        int n = s_map->n_centre, k = (int)lv_roller_get_selected(s_roller) + delta;
        k = k < 0 ? 0 : k > n - 1 ? n - 1 : k;
        if (k == (int)lv_roller_get_selected(s_roller)) return false;
        lv_roller_set_selected(s_roller, (uint32_t)k, LV_ANIM_ON);
        return true;
    }
    int z = s_zoom - delta;                            /* clockwise: in */
    if (z < 0) z = 0;
    if (z > s_map->n_zoom - 1) z = s_map->n_zoom - 1;
    if (z == s_zoom) return false;
    set_zoom(z);
    redraw_all();
    lv_obj_set_hidden(s_flash, false);
    s_flash_until = now_ms() + FLASH_MS;
    return true;
}

static void status_update(void)
{
    uint32_t now = now_ms();
    int age = s_m->poll_ms ? (int)((now - s_m->poll_ms) / 1000) : -1;
    if (s_why[0]) lv_label_set_text(s_status, s_why);
    else if (age < 0) lv_label_set_text(s_status, "Waiting for traffic");
    else lv_label_set_text_fmt(s_status, "%d aircraft \xC2\xB7 %d s", s_m->n, age);
    lv_obj_set_style_text_color(s_status, COL(s_why[0] || age > 30 ? C_CORAL : C_MUTED), 0);
}

void radar_ui_polled(bool ok, const char *why)
{
    if (!s_fg) return;
    snprintf(s_why, sizeof s_why, "%s", ok ? "" : why ? why : "No traffic");
    if (ok) {
        if (s_load) {                                   /* the first poll: on to the scope */
            lv_obj_delete(s_load);
            s_load = NULL;
        }
        if (s_sel && sel_index() < 0) select_ac(0);
        redraw_all();
    }
    status_update();
}

float radar_ui_range(void) { return s_map ? rmap_zoom_nm(s_map, s_zoom) : 0; }
int radar_ui_zoom(void) { return s_zoom; }

/* ------------------------------------------------------------ console ---- */
static size_t put(char *buf, size_t n, size_t k, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
static size_t put(char *buf, size_t n, size_t k, const char *fmt, ...)
{
    if (k >= n) return k;
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(buf + k, n - k, fmt, ap);
    va_end(ap);
    return w < 0 ? k : k + (size_t)w;
}

size_t radar_ui_describe(char *buf, size_t n, int what)
{
    static const char *const ROW[] = { "wait", "busy", "ok", "failed" };
    size_t k = 0;
    buf[0] = 0;
    if (what == RADAR_DESCRIBE_STATE) {
        bool scope = s_fg && !s_load;
        k = put(buf, n, k, "radar %s", scope ? "scope" : "loading");
        if (s_fg) {
            const char *top = !lv_obj_is_hidden(s_det) ? "details" : !lv_obj_is_hidden(s_pick) ? "pick"
                            : !lv_obj_is_hidden(s_menu) ? "menu" : !lv_obj_is_hidden(s_apc) ? "airport"
                            : !lv_obj_is_hidden(s_card) ? "card" : "-";
            char lay[L_N + 1];
            for (int i = 0; i < L_N; i++) lay[i] = s_layer[i] ? '1' : '0';
            lay[L_N] = 0;
            int age = s_m->poll_ms ? (int)((now_ms() - s_m->poll_ms) / 1000) : -1;
            k = put(buf, n, k, "  zoom %d  range %.1f  centre %.4s  aircraft %d  poll %d  sel %06lX  airport %.4s"
                    "  open %s  pick %d  layers %s\n", s_zoom, rmap_zoom_nm(s_map, s_zoom), s_map->centre[s_centre].ident,
                    s_m->n, age, (unsigned long)(s_sel & 0xFFFFFF), s_apt >= 0 ? s_map->apt[s_apt].ident : "-", top,
                    (int)lv_roller_get_selected(s_roller), lay);
            if (!lv_obj_is_hidden(s_apc) && !lv_obj_is_hidden(s_apc_go)) {
                lv_area_t a;
                lv_obj_get_coords(s_apc_go, &a);
                k = put(buf, n, k, "centre_here %d %d\n", (int)(a.x1 + a.x2) / 2, (int)(a.y1 + a.y2) / 2);
            }
        } else {
            k = put(buf, n, k, "\n");
        }
        for (int r = 0; r < RADAR_ROWS; r++)
            k = put(buf, n, k, "row %s %s %s\n", r == RADAR_ROW_WIFI ? "wifi" : r == RADAR_ROW_MAP ? "map" : "traffic",
                    ROW[s_row_state[r] & 3], s_row_text[r]);
    } else if (what == RADAR_DESCRIBE_AIRCRAFT && s_fg) {
        for (int i = 0; i < s_m->n; i++) {
            const rm_ac_t *a = &s_m->ac[i];
            if (a->ui_x == HIDDEN) continue;
            char cs[16];
            callsign(a, cs, sizeof cs);
            k = put(buf, n, k, "ac %06lX %d %d %s%s\n", (unsigned long)(a->d.hex & 0xFFFFFF), a->ui_x, a->ui_y, cs,
                    a->ui_label != NO_LABEL ? " labelled" : "");
        }
    } else if (what == RADAR_DESCRIBE_AIRPORTS && s_fg) {
        for (int i = 0; i < s_map->n_apt; i++) {
            int x, y;
            if (!apt_shown(i, &x, &y)) continue;
            int c = apt_centre(i);
            k = put(buf, n, k, "apt %.4s %d %d%s\n", s_map->apt[i].ident, x, y, c ? " centre" : "");
        }
    }
    return k < n ? k : n - 1;
}
