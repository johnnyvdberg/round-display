/* radar_ui.c — see radar_ui.h.
 *
 * Drawing is split by how often things change. The background picture (360 x 360 RGB565 in
 * PSRAM) holds what changes on a zoom or a poll: the prebaked water, range rings, compass,
 * runways, active approaches, paths and history dots; it is drawn by radar_gfx.c, not LVGL. Over
 * it one object draws the aircraft, their labels and vectors, and the airport names. A timer
 * (Settings > Motion: 20, 30 or 60 times a second) dead-reckons every aircraft and invalidates
 * only the small boxes of those that moved (a whole pixel, or with Settings > Fine a quarter of
 * one) or turned to the next pre-rotated symbol (10 degrees, or 5), so LVGL redraws a few small
 * areas a frame rather than the scope. Labels are placed (decluttered) only on a poll or a zoom.
 * The Weather layer's rain (radar_wxmap.c) is drawn into the background, under everything else. */
#include "radar_ui.h"
#include <math.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_timer.h"
#include "lvgl.h"
#include "lvgl_private.h"   /* the layer's draw buffer and tasks: fg_blit */
#include "palette.h"
#include "radar_gfx.h"
#include "radar_mem.h"
#include "radar_photo.h"
#include "radar_prof.h"
#include "radar_types.h"
#include "radar_airlines.h"
#include "radar_wxmap.h"

LV_FONT_DECLARE(jost_12)
LV_FONT_DECLARE(jost_14)
LV_FONT_DECLARE(jost_16)
LV_FONT_DECLARE(jost_20)
LV_FONT_DECLARE(jost_medium_14)
LV_FONT_DECLARE(jost_light_26)
LV_FONT_DECLARE(jost_light_44)
LV_FONT_DECLARE(icons_26)

#define S        360
#define C        180
#define FLASH_MS 1400
#define ROTS      72                  /* symbols every 5 degrees (Fine), or every other one */
#define FINE_SPR  (GFX_SPRITE + 1)    /* Fine: a symbol up to 3/4 px past its pixel */
#define WX_OPACITY 150                /* the rain over the map: the aircraft stay clear over it */
#define LBL_W     60
#define LBL_H     28
#define HIDDEN    INT16_MIN
#define NO_LABEL  0xFF
#define VECTOR_S  60                  /* a vector shows where it will be in a minute */
#define DIRTY_MAX 28                  /* LVGL keeps 32 dirty areas a frame and past that redraws the
                                       * whole screen: the scope hands it at most this many a tick */

/* the knob's palette (ui.c) */
/* the colours: palette.h's, chosen in the knob's Settings > Display */
#define C_ACCENT (pal()->accent)
#define C_TEXT   (pal()->text)
#define C_MUTED  (pal()->muted)
#define C_FAINT  (pal()->faint)
#define C_CORAL  (pal()->limit)
#define C_LAND   0x000000
#define C_WATER  (pal()->water)
#define C_COAST  (pal()->coast)
#define C_RING   (pal()->ring)
#define C_RWY    (pal()->rwy)
#define C_RWY_SOFT (pal()->rwy_soft)
#define C_CARD   pal_mix(pal()->seg, 0x000000, 128)   /* a card over the scope */
#define COL(c)   lv_color_hex(c)

#define ICON_FLIGHT  "\xEE\x94\xB9"   /* U+E539 */
#define ICON_LAND    "\xEE\xA4\x84"   /* U+E904 */
#define ICON_ROUTE   "\xEE\xAB\x8D"   /* U+EACD */
#define ICON_VECTOR  "\xEE\x95\x9D"   /* U+E55D navigation */
#define ICON_LABEL   "\xEE\xA2\x92"   /* U+E892 */
#define ICON_EXIT    "\xEE\xA6\xBA"   /* U+E9BA logout */
#define ICON_CENTRE  "\xEE\x95\x9C"   /* U+E55C my_location */
#define ICON_LAYERS  "\xEE\x94\xBB"   /* U+E53B layers */
#define ICON_HOME    "\xEE\xA2\x8A"   /* U+E88A home */
#define ICON_SETTINGS "\xEE\xA2\xB8"  /* U+E8B8 settings */
#define ICON_INFO    "\xEE\xA2\x8E"   /* U+E88E info */
#define ICON_SPEED   "\xEE\xA7\xA4"   /* U+E9E4 speed */
#define ICON_ZOOM    "\xEE\xA3\xBF"   /* U+E8FF zoom_in */
#define ICON_RAIN    "\xEF\x85\xB6"   /* U+F176 rainy */
#define ICON_MOTION  "\xEF\x83\x90"   /* U+F0D0 motion */
#define ICON_FINE    "\xEE\x8E\xA5"   /* U+E3A5 blur_on */
#define UP   "\xE2\x86\x91"
#define DOWN "\xE2\x86\x93"

enum { L_AIRPORTS, L_APPROACHES, L_PATHS, L_VECTORS, L_LABELS, L_WEATHER, L_N };
static bool s_layer[L_N] = { true, true, false, false, true, true };
static radar_prefs_t s_prefs = { .layers = 0x33, .status = true, .zoom = true, .limit = RADAR_LIMITS - 1,
                                  .motion = RADAR_MOTIONS - 1, .fine = true };
static const uint16_t TICK_MS[RADAR_MOTIONS] = { 50, 33, 16 };   /* Settings > Motion: 20, 30, 60 a second */
static const uint8_t MOTION_NAME[RADAR_MOTIONS] = { 20, 30, 60 };  /* TICK_MS's, as Settings says them */

static const radar_ui_cb_t *s_cb;
static const rmap_t *s_map;
static rm_t *s_m;
static lv_obj_t *s_scr, *s_pic, *s_load, *s_row_dot[RADAR_ROWS], *s_row_txt[RADAR_ROWS];
static lv_obj_t *s_bg, *s_fg, *s_range, *s_status, *s_flash, *s_flash_n;
static lv_obj_t *s_card, *s_card_id, *s_card_txt, *s_card_csrow, *s_card_cs, *s_card_reg, *s_card_type, *s_card_op, *s_card_credit, *s_card_img;
static lv_obj_t *s_card_cols, *s_card_v[2], *s_card_c[2];
static lv_obj_t *s_det, *s_det_cs, *s_det_type, *s_det_sub, *s_det_c[10], *s_det_v[10];
static lv_obj_t *s_apc, *s_apc_id, *s_apc_name, *s_apc_rwy, *s_apc_use, *s_apc_go;   /* an airport's card */
static int s_apt = -1;                /* the airport tapped, rmap_t.apt */
static int s_row_state[RADAR_ROWS];
static char s_row_text[RADAR_ROWS][32];
static int s_centre;                  /* rmap_t.centre the scope is on, 0 home */
static geo_home_t s_me;               /* home: its dot, and FROM YOU */
static lv_timer_t *s_tick;
static uint16_t *s_px;                /* the background */
static lv_image_dsc_t s_bg_dsc;
static lv_image_dsc_t *s_spr;         /* [kind * ROTS + rot], made when first drawn (s_spr_ok) */
static uint8_t *s_spr_px[GFX_KINDS];  /* [rot] a kind's whole-pixel symbols, from its first */
static uint64_t *s_mask[GFX_KINDS];   /* [rot] GFX_MASK rows: a kind's symbols, finely sampled */
static uint8_t *s_spr_ok;             /* [kind * ROTS + rot] its mask and whole-pixel sprite are made */
static gfx_box_t *s_spr_box;          /* [kind * ROTS + rot] where its sprite has anything (gfx_trim) */
static uint8_t *s_fine_px;            /* Fine: each aircraft's own sprite, [i] FINE_SPR x FINE_SPR */
static lv_image_dsc_t *s_fine_dsc;
static uint32_t *s_fine_key;          /* what s_fine_px[i] shows (fine_key), 0: nothing */
static gfx_box_t *s_fine_box;         /* [i] where it has anything */
/* What each aircraft covers this frame, by bands of the screen: LVGL asks for up to 32 areas a
 * frame (in strips of the draw buffer), and each looked at every aircraft (in PSRAM) */
#define BAND_SH 4
#define BANDS   ((S >> BAND_SH) + 1)
static lv_area_t *s_box;              /* [i] its ac_box, this frame */
static int16_t *s_band_ac;            /* the aircraft in band b: [s_band_at[b] .. s_band_at[b + 1]) */
static int16_t *s_pick;               /* the ones an area draws */
static uint16_t s_band_at[BANDS + 1];
static uint32_t s_frame = 1, s_band_frame;
static bool s_direct = true;          /* symbols blitted (fg_target), false: LVGL draws them (radar set blit) */
static wx_grid_t *s_wx;               /* the rain radar's picture (radar_ui_wx), referenced */
static char s_wx_why[48];             /* why there is none */
static float *s_apt_xy;               /* NM from the centre, 2 an airport */
static int16_t *s_apt_px;             /* where it is on screen at this zoom, HIDDEN: not named */
static int16_t *s_order;              /* declutter scratch */
static int s_zoom, s_wdx, s_wdy;
static float s_ppn;                   /* px a NM */
static uint32_t s_sel, s_flash_until, s_card_ms;
static bool s_card_top;
static uint16_t *s_photo_px;          /* the selected aircraft's photo (radar_ui_photo), PSRAM */
static lv_image_dsc_t s_photo_dsc;
static uint32_t s_photo_hex;          /* whose it is, 0: none */
static char s_photo_credit[PHOTO_CREDIT];
static char s_why[48];

static void status_update(void);
static void wx_tell(void);
static void set_zoom(int z);
static void centre_on(int k);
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
    float d = (a->d.have & RJ_GS ? a->d.gs : 0) / 3600.0f * VECTOR_S * s_ppn, t = a->ui_rot * (360.0f / ROTS) * (float)GEO_RAD;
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

/* The background is opaque and whole: it covers what is under it, which then isn't drawn. LVGL's
 * image takes only an image with an opaque bg style as covering (lv_obj's check comes first),
 * and drew the screen's fill under every area for nothing */
static void bg_cover_cb(lv_event_t *e)
{
    lv_cover_check_info_t *info = lv_event_get_param(e);
    lv_area_t c;
    lv_obj_get_coords(lv_event_get_current_target(e), &c);
    if (info->res != LV_COVER_RES_MASKED && lv_area_is_in(info->area, &c, 0)) info->res = LV_COVER_RES_COVER;
}

/* a frame starts: nothing moves while it is drawn (the tick, a poll, a turn of the knob are not in it) */
static void frame_cb(lv_event_t *e)
{
    if (!++s_frame) s_frame = 1;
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
    int px, py, rot, sub = 0;
    if (s_prefs.fine) {                             /* quarter pixels, 5 degrees */
        int qx = (int)lroundf(sx(x) * 4), qy = (int)lroundf(sy(y) * 4);
        px = qx >> 2;                               /* arithmetic: floor */
        py = qy >> 2;
        sub = (qx & 3) | (qy & 3) << 2;
        rot = (int)lroundf(trk / (360.0f / ROTS)) % ROTS;
    } else {                                        /* whole pixels, 10 degrees */
        px = (int)lroundf(sx(x));
        py = (int)lroundf(sy(y));
        rot = (int)lroundf(trk / (720.0f / ROTS)) % (ROTS / 2) * 2;
    }
    uint32_t col = ac_color(a);
    int state = (col == C_CORAL ? 1 : col == C_ACCENT ? 2 : col == C_FAINT ? 3 : col == C_MUTED ? 4 : 5) |
                (stale(a, now) ? 8 : 0) | (a->d.hex == s_sel ? 16 : 0);
    int dx = px - C, dy = py - C;
    if (dx * dx + dy * dy > (C + 12) * (C + 12)) px = py = HIDDEN;   /* off the round screen */
    if (a->ui_cull && a->d.hex != s_sel) px = py = HIDDEN;           /* past the limit (cull) */
    if (px == HIDDEN) sub = 0;
    if (px == a->ui_x && py == a->ui_y && rot == a->ui_rot && state == a->ui_state && sub == a->ui_sub) return false;
    bool was = a->ui_x != HIDDEN;
    lv_area_t b = was ? ac_box(a) : (lv_area_t){ 0 };
    a->ui_x = (int16_t)px;
    a->ui_y = (int16_t)py;
    a->ui_rot = (uint8_t)rot;
    a->ui_sub = (uint8_t)sub;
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
static void declutter_(void);
static void declutter(void)
{
    uint32_t t = rp_t0();
    declutter_();
    rp_end(RP_DECLUTTER, t);
}
static void declutter_(void)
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
/* ------------------------------------------------------------ background ----
 * What the background shows is taken from the model as a snapshot, under the display lock (a
 * copy: quick), and drawn from it with no lock held: on the knob by a task of the radar's own on
 * core 0 (radar_ui_bg_work), into the back buffer, swapped in when done (radar_ui_bg_swap). So a
 * poll's paths and dots no longer keep LVGL waiting. A zoom or a new centre draws at once, into
 * the buffer on screen: aircraft and water must change scale together. Without a task (the
 * host, the preview) every draw is at once.
 * Two snapshots: one may be drawn while the other is filled. s_bg_state says which is ready to
 * draw and which is being drawn; one atomic word, so the two sides never take the same one. */
typedef struct { float x, y; uint32_t color; uint16_t first, n; bool sel; } bg_ac_t;
typedef struct {
    uint32_t gen, now;
    int centre, zoom, wdx, wdy;
    float ppn, hx, hy;                    /* px a NM; home, NM from the centre */
    geo_home_t geo;                       /* the centre, for the rain's projection */
    wx_grid_t *wx;                        /* the rain, referenced (NULL: none, or the layer off) */
    uint32_t wx_gen;                      /* which picture that is (radar_ui_wx counts them) */
    bool layer[L_N];
    int n_end, n_ac, n_pt;
    rm_end_t *end;                        /* the runway ends */
    bg_ac_t *ac;                          /* the aircraft, and their path points in pt */
    rm_pt_t *pt;                          /* newest first, as much as is drawn */
} bg_snap_t;

static bg_snap_t s_snap[2];
static int s_end_cap;
static _Atomic int s_bg_state;            /* (ready + 1) | (busy + 1) << 2 */
static uint16_t *s_back;                  /* drawn into, off screen */
static uint32_t s_bg_gen;                 /* the newest snapshot (display lock) */
static uint32_t s_bg_shown;               /* the snapshot on screen (display lock) */
static uint32_t s_back_gen;               /* the one in s_back (the task's) */
/* the task's water and rain, kept while they stay the same: a poll draws its paths over a copy.
 * The rain is most of a background's work and changes every 10 minutes, the paths every poll.
 * The task's alone (one writer); made the first time there is rain to draw */
typedef struct { int centre, zoom, wdx, wdy; float ppn; double lat, lon; uint32_t wx_gen; } base_key_t;
static uint16_t *s_base;
static base_key_t s_base_key;
static bool s_base_ok;
static uint32_t s_wx_gen;                 /* radar_ui_wx's pictures, counted */

static int st_ready(int s) { return (s & 3) - 1; }
static int st_busy(int s) { return ((s >> 2) & 3) - 1; }
static int st(int ready, int busy) { return (ready + 1) | (busy + 1) << 2; }

static float bx(const bg_snap_t *p, float x) { return C + x * p->ppn; }
static float by(const bg_snap_t *p, float y) { return C - y * p->ppn; }

static void approaches(gfx_t *g, const bg_snap_t *p)
{
    for (int k = 0; k < p->n_end; k++) {
        const rm_end_t *e = &p->end[k];
        if (!rm_active(e, p->now, true)) continue;
        float x0 = bx(p, e->tx), y0 = by(p, e->ty), x1 = bx(p, e->tx - 10 * e->ux), y1 = by(p, e->ty - 10 * e->uy);
        gfx_line(g, x0, y0, x1, y1, C_ACCENT, 120);
        float t = fmaxf(3.0f, 0.25f * p->ppn);                /* a tick every 2 NM */
        for (int d = 2; d <= 10 && 2 * p->ppn >= 6; d += 2) {
            float cx = bx(p, e->tx - d * e->ux), cy = by(p, e->ty - d * e->uy);
            gfx_line(g, cx - e->uy * t, cy - e->ux * t, cx + e->uy * t, cy + e->ux * t, C_ACCENT, 120);
        }
    }
}

static void runways(gfx_t *g, const bg_snap_t *p)
{
    float range = rmap_zoom_nm(s_map, p->zoom);
    for (int k = 0; k + 1 < p->n_end; k += 2) {
        const rm_end_t *a = &p->end[k], *b = &p->end[k + 1];
        const rmap_apt_t *ap = &s_map->apt[a->apt];
        const rmap_rwy_t *r = &s_map->rwy[a->rwy];
        if (ap->kind == RMAP_SMALL && range > 40) continue;
        float x0 = bx(p, a->tx), y0 = by(p, a->ty), x1 = bx(p, b->tx), y1 = by(p, b->ty);
        if (fmaxf(x0, x1) < -10 || fminf(x0, x1) > S + 10 || fmaxf(y0, y1) < -10 || fminf(y0, y1) > S + 10) continue;
        float w = fminf(fmaxf(r->width_m / 1852.0f * p->ppn, 1.3f), 4.0f);
        uint32_t c = r->hard ? C_RWY : C_RWY_SOFT;
        int alpha = ap->kind == RMAP_SMALL ? 150 : 255;
        if (hypotf(x1 - x0, y1 - y0) < 2.5f) gfx_dot(g, (x0 + x1) / 2, (y0 + y1) / 2, 1.4f, c, alpha);
        else gfx_thick(g, x0, y0, x1, y1, w, c, alpha);
    }
}

static void paths(gfx_t *g, const bg_snap_t *p)
{
    for (int i = 0; i < p->n_ac; i++) {
        const bg_ac_t *a = &p->ac[i];
        const rm_pt_t *pt = &p->pt[a->first];
        float px = bx(p, a->x), py = by(p, a->y);
        if (p->layer[L_PATHS] || a->sel)
            for (int k = 0; k < a->n; k++) {
                float qx = bx(p, pt[k].x / RM_TRAIL_UNIT), qy = by(p, pt[k].y / RM_TRAIL_UNIT);
                int alpha = (a->sel ? 220 : 110) * (RM_TRAIL - k) / RM_TRAIL;
                gfx_line(g, px, py, qx, qy, a->color, alpha);
                px = qx;
                py = qy;
            }
        for (int k = 0; k < RM_DOTS && k < a->n; k++) {               /* history dots */
            float qx = bx(p, pt[k].x / RM_TRAIL_UNIT), qy = by(p, pt[k].y / RM_TRAIL_UNIT);
            if (hypotf(qx - bx(p, a->x), qy - by(p, a->y)) > 4) gfx_dot(g, qx, qy, 0.9f, a->color, 200 - 30 * k);
        }
    }
}

/* the water and the rain of snapshot p into px */
static void bg_base(const bg_snap_t *p, uint16_t *px)
{
    gfx_t g = { px, S, S };
    uint16_t shade[16];
    for (int i = 0; i < 16; i++)                   /* the bake: water cover * 4 + coast */
        shade[i] = gfx_565s(gfx_mix(gfx_mix(C_LAND, C_WATER, (i / 4) * 255 / 3), C_COAST, (i % 4) * 255 / 3));
    uint32_t t = rp_t0();
    if (!rmap_water(s_map, p->centre, p->zoom, shade, px, p->wdx, p->wdy))
        for (int i = 0; i < S * S; i++) px[i] = shade[0];
    rp_end(RP_WATER, t);
    if (p->wx) {
        t = rp_t0();
        wx_draw(&g, p->wx, &p->geo, p->ppn, WX_OPACITY);   /* under the rings and runways */
        rp_end(RP_WX, t);
    }
}

/* the background of snapshot p into px: no lock needed, nothing but p and the map is read.
 * cached (the task only): the water and rain from s_base when they haven't changed */
static void bg_render(const bg_snap_t *p, uint16_t *px, bool cached)
{
    gfx_t g = { px, S, S };
    if (cached && p->wx && !s_base) s_base = RADAR_CALLOC(S * S, sizeof *s_base);
    if (cached && p->wx && s_base) {
        base_key_t key;
        memset(&key, 0, sizeof key);                  /* its padding too: compared as bytes */
        key.centre = p->centre;
        key.zoom = p->zoom;
        key.wdx = p->wdx;
        key.wdy = p->wdy;
        key.ppn = p->ppn;
        key.lat = p->geo.lat;
        key.lon = p->geo.lon;
        key.wx_gen = p->wx_gen;
        if (!s_base_ok || memcmp(&key, &s_base_key, sizeof key)) {
            bg_base(p, s_base);
            s_base_key = key;
            s_base_ok = true;
        }
        uint32_t t = rp_t0();
        memcpy(px, s_base, S * S * sizeof *px);
        rp_end(RP_BASE, t);
    } else {
        bg_base(p, px);
    }
    uint32_t t = rp_t0();
    /* range rings, a nice step at least 50 px apart */
    static const float STEP[] = { 0.5f, 1, 2, 5, 10, 20, 25, 50, 100 };
    float step = 100;
    for (unsigned k = 0; k < sizeof STEP / sizeof STEP[0]; k++)
        if (STEP[k] * p->ppn >= 50) { step = STEP[k]; break; }
    for (float d = step; d * p->ppn < C - 4; d += step) gfx_ring(&g, C, C, d * p->ppn, C_RING, 255);
    for (int deg = 0; deg < 360; deg += 5) {        /* compass */
        float t = deg * (float)GEO_RAD, s = sinf(t), c = cosf(t), len = deg % 90 == 0 ? 9 : deg % 30 == 0 ? 6 : 3;
        gfx_line(&g, C + s * (C - 1), C - c * (C - 1), C + s * (C - 1 - len), C - c * (C - 1 - len),
                 deg == 0 ? C_ACCENT : C_FAINT, deg % 30 == 0 ? 220 : 120);
    }
    if (p->layer[L_APPROACHES]) approaches(&g, p);
    if (p->layer[L_AIRPORTS]) runways(&g, p);
    paths(&g, p);
    float hx = bx(p, p->hx), hy = by(p, p->hy);     /* home: the centre, unless on an airport */
    if (hypotf(hx - C, hy - C) < C - 6) gfx_dot(&g, hx, hy, 1.6f, C_ACCENT, 255);
    rp_end(RP_OVERLAY, t);
}

/* display lock held: a snapshot to fill, the one not being drawn; one waiting to be drawn is
 * given up (this one is newer) */
static bg_snap_t *snap_claim(int *slot)
{
    int s = atomic_load(&s_bg_state), w;
    do w = st_busy(s) == 0 ? 1 : 0;
    while (!atomic_compare_exchange_weak(&s_bg_state, &s, st(-1, st_busy(s))));
    *slot = w;
    return &s_snap[w];
}

/* display lock held: what the background shows now (the rain: if rain) */
static void snap_fill(bg_snap_t *p, bool rain)
{
    p->gen = ++s_bg_gen;
    p->now = now_ms();
    p->centre = s_centre;
    p->zoom = s_zoom;
    p->wdx = s_wdx;
    p->wdy = s_wdy;
    p->ppn = s_ppn;
    memcpy(p->layer, s_layer, sizeof p->layer);
    p->geo = s_m->home;
    wx_unref(p->wx);                      /* this one isn't being drawn (snap_claim): its rain goes */
    p->wx = rain && s_layer[L_WEATHER] ? wx_ref(s_wx) : NULL;
    p->wx_gen = s_wx_gen;
    geo_xy(&s_m->home, s_me.lat, s_me.lon, &p->hx, &p->hy);
    p->n_end = s_m->n_end < s_end_cap ? s_m->n_end : s_end_cap;
    memcpy(p->end, s_m->end, (size_t)p->n_end * sizeof *p->end);
    p->n_ac = p->n_pt = 0;
    for (int i = 0; i < s_m->n && i < RM_MAX; i++) {
        const rm_ac_t *a = &s_m->ac[i];
        bg_ac_t *b = &p->ac[p->n_ac++];
        b->sel = a->d.hex == s_sel;
        int n = s_layer[L_PATHS] || b->sel ? a->trail_n : a->trail_n < RM_DOTS ? a->trail_n : RM_DOTS;
        *b = (bg_ac_t){ .x = a->x, .y = a->y, .color = ac_color(a), .first = (uint16_t)p->n_pt, .n = (uint16_t)n, .sel = b->sel };
        for (int k = 0; k < n; k++) p->pt[p->n_pt++] = a->trail[(a->trail_head + RM_TRAIL - 1 - k) % RM_TRAIL];
    }
}

/* The background again. On the knob it is drawn in the radar's task, unless now (a zoom, a new
 * centre): then here, into the buffer on screen, and whatever the task is drawing is older.
 * The rain is most of the work of a background (several times the rest), and a zoom waits for
 * what is drawn now: so now is without it, and the task draws it all again straight after. */
static void bg_draw_at(bool now)
{
    bool task = s_cb && s_cb->bg;
    if (!task) now = true;
    bool rain_later = now && task && s_layer[L_WEATHER] && s_wx;
    int w;
    bg_snap_t *p = snap_claim(&w);
    snap_fill(p, !rain_later);
    if (now) {
        uint32_t t = rp_t0();
        bg_render(p, s_px, false);
        rp_end(RP_BG_NOW, t);
        s_bg_shown = p->gen;
        /* LV_CACHE_DEF_SIZE is 0: the buffer is drawn straight from s_bg_dsc, no cache to drop */
        lv_obj_invalidate(s_bg);
        if (rain_later) bg_draw_at(false);
        return;
    }
    int s = atomic_load(&s_bg_state);
    while (!atomic_compare_exchange_weak(&s_bg_state, &s, st(w, st_busy(s))));
    s_cb->bg();
}

static void bg_draw(void) { bg_draw_at(false); }

bool radar_ui_bg_work(void)
{
    int s = atomic_load(&s_bg_state), r;
    do {
        r = st_ready(s);
        if (r < 0 || !s_back) return false;
    } while (!atomic_compare_exchange_weak(&s_bg_state, &s, st(-1, r)));
    uint32_t t = rp_t0();
    bg_render(&s_snap[r], s_back, true);
    rp_end(RP_BG_TASK, t);
    s_back_gen = s_snap[r].gen;
    s = atomic_load(&s_bg_state);
    while (!atomic_compare_exchange_weak(&s_bg_state, &s, st(st_ready(s), -1)));
    return true;
}

void radar_ui_bg_swap(void)
{
    if (!s_bg || s_back_gen <= s_bg_shown) return;      /* something newer was drawn at once */
    uint16_t *t = s_px;
    s_px = s_back;
    s_back = t;
    s_bg_dsc.data = (const uint8_t *)s_px;
    s_bg_shown = s_back_gen;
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

/* the symbol of kind at rot (whole pixels), made the first time it is drawn: its fine mask too.
 * A kind's memory comes with its first symbol (most never fly by); NULL without it */
static const uint64_t *mask_of(int kind, int rot)
{
    kind = kind < GFX_KINDS ? kind : 0;
    rot %= ROTS;
    if (!s_mask[kind]) {
        s_mask[kind] = RADAR_CALLOC((size_t)ROTS * GFX_MASK, sizeof *s_mask[kind]);
        s_spr_px[kind] = RADAR_CALLOC(ROTS, GFX_SPRITE * GFX_SPRITE);
        if (!s_mask[kind] || !s_spr_px[kind]) {
            RADAR_FREE(s_mask[kind]);
            RADAR_FREE(s_spr_px[kind]);
            s_mask[kind] = NULL;
            s_spr_px[kind] = NULL;
            return NULL;
        }
    }
    int k = kind * ROTS + rot;
    uint64_t *mask = &s_mask[kind][rot * GFX_MASK];
    if (!s_spr_ok[k]) {
        uint32_t t = rp_t0();
        gfx_plane_mask(mask, kind, rot * (360.0f / ROTS));
        uint8_t *px = s_spr_px[kind] + rot * GFX_SPRITE * GFX_SPRITE;
        s_spr_box[k] = gfx_plane_from(px, GFX_SPRITE, mask, 0, 0);
        s_spr[k] = (lv_image_dsc_t){ .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8,
                                                 .w = GFX_SPRITE, .h = GFX_SPRITE, .stride = GFX_SPRITE },
                                     .data_size = GFX_SPRITE * GFX_SPRITE, .data = px };
        s_spr_ok[k] = 1;
        rp_end(RP_SPRITE, t);
    }
    return mask;
}

static const lv_image_dsc_t *sprite(int kind, int rot)
{
    if (!mask_of(kind, rot)) return NULL;
    return &s_spr[(kind < GFX_KINDS ? kind : 0) * ROTS + rot % ROTS];
}

/* Fine: aircraft i's own sprite, a quarter pixel at a time; made again when it changes. LVGL
 * keeps no image cache (LV_CACHE_DEF_SIZE 0), and a frame draws each aircraft's the same */
static const lv_image_dsc_t *fine_sprite(int i, const rm_ac_t *a)
{
    uint32_t key = 1u << 31 | (uint32_t)a->kind << 16 | (uint32_t)a->ui_rot << 8 | a->ui_sub;
    lv_image_dsc_t *d = &s_fine_dsc[i];
    if (s_fine_key[i] != key) {
        const uint64_t *mask = mask_of(a->kind, a->ui_rot);
        if (!mask) return NULL;
        uint32_t t = rp_t0();
        uint8_t *px = s_fine_px + (size_t)i * FINE_SPR * FINE_SPR;
        s_fine_box[i] = gfx_plane_from(px, FINE_SPR, mask, a->ui_sub & 3, a->ui_sub >> 2);
        rp_end(RP_FINE, t);
        *d = (lv_image_dsc_t){ .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8,
                                           .w = FINE_SPR, .h = FINE_SPR, .stride = FINE_SPR },
                               .data_size = FINE_SPR * FINE_SPR, .data = px };
        s_fine_key[i] = key;
    }
    return d;
}

/* The aircraft's symbols straight into the layer's buffer: one loop, no LVGL image draw (a draw
 * task, its descriptor, a decoder and a dispatch) for each, the cost of many aircraft. Only
 * where LVGL has drawn everything before them (it draws as it is asked: LV_USE_OS none) into
 * a plain RGB565 buffer; else NULL and they go through lv_draw_image */
static lv_draw_buf_t *fg_target(lv_layer_t *layer, int *swapped)
{
    lv_draw_buf_t *b = layer->draw_buf;
    if (!b || !b->data) return NULL;
    lv_color_format_t cf = b->header.cf;
    if (cf != LV_COLOR_FORMAT_RGB565 && cf != LV_COLOR_FORMAT_RGB565_SWAPPED) return NULL;
    for (const lv_draw_task_t *t = layer->draw_task_head; t; t = t->next)
        if (t->state != LV_DRAW_TASK_STATE_FINISHED) return NULL;
    *swapped = cf == LV_COLOR_FORMAT_RGB565_SWAPPED;
    return b;
}

static lv_area_t apt_label_box(int x, int y) { return (lv_area_t){ x + 5, y + 2, x + 5 + 36, y + 2 + 15 }; }

static void bands_build(void)
{
    uint16_t n[BANDS] = { 0 };
    for (int pass = 0; pass < 2; pass++) {
        if (pass) {                                     /* counted: where each band starts */
            s_band_at[0] = 0;
            for (int b = 0; b < BANDS; b++) s_band_at[b + 1] = (uint16_t)(s_band_at[b] + n[b]);
            memset(n, 0, sizeof n);
        }
        for (int i = 0; i < s_m->n; i++) {
            const rm_ac_t *a = &s_m->ac[i];
            if (a->ui_x == HIDDEN) continue;
            if (!pass) s_box[i] = ac_box(a);
            const lv_area_t *b = &s_box[i];
            if (b->x2 < 0 || b->x1 >= S || b->y2 < 0 || b->y1 >= S) continue;
            for (int k = LV_MAX(b->y1, 0) >> BAND_SH; k <= LV_MIN(b->y2, S - 1) >> BAND_SH; k++) {
                if (pass) s_band_ac[s_band_at[k] + n[k]] = (int16_t)i;
                n[k]++;
            }
        }
    }
    s_band_frame = s_frame;
}

static void fg_draw_(lv_event_t *e);
static void fg_draw_cb(lv_event_t *e)
{
    uint32_t t = rp_t0();
    fg_draw_(e);
    rp_end(RP_FG, t);
}
static void fg_draw_(lv_event_t *e)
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
    if (s_band_frame != s_frame) bands_build();
    uint32_t want[(RM_MAX + 31) / 32] = { 0 };          /* the aircraft in the clip's bands, in order */
    if (clip->y2 >= 0 && clip->y1 < S)
        for (int k = LV_MAX(clip->y1, 0) >> BAND_SH; k <= LV_MIN(clip->y2, S - 1) >> BAND_SH; k++)
            for (int j = s_band_at[k]; j < s_band_at[k + 1]; j++) want[s_band_ac[j] >> 5] |= 1u << (s_band_ac[j] & 31);
    int swapped = 0;
    lv_draw_buf_t *db;
    gfx_area_t gclip = { clip->x1, clip->y1, clip->x2, clip->y2 };
    int np = 0;
    for (int w = 0; w < (s_m->n + 31) / 32; w++)
        for (uint32_t bits = want[w]; bits; bits &= bits - 1) s_pick[np++] = (int16_t)(w * 32 + __builtin_ctz(bits));
    for (int k = 0; k < np; k++) {
        int i = s_pick[k];
        const rm_ac_t *a = &s_m->ac[i];
        if (!overlap(&s_box[i], clip)) continue;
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
        bool fine = s_prefs.fine && s_fine_px;
        const lv_image_dsc_t *src = fine ? fine_sprite(i, a) : sprite(a->kind, a->ui_rot);
        gfx_box_t sbox = !src ? (gfx_box_t){ 0 } : fine ? s_fine_box[i] : s_spr_box[(a->kind < GFX_KINDS ? a->kind : 0) * ROTS + a->ui_rot % ROTS];
        if (src && s_direct && (db = fg_target(layer, &swapped))) {   /* checked each time: a line, a ring or a label before it is drawn first */
            uint32_t tb = rp_t0();
            gfx_blit_a8(db->data, (int)db->header.stride, layer->buf_area.x1, layer->buf_area.y1, swapped, &gclip,
                        src->data, src->header.w, sbox, a->ui_x - 8, a->ui_y - 8, lv_color_to_u16(col), opa);
            rp_end(RP_BLIT, tb);
        } else if (src) {
            lv_draw_image_dsc_t d;
            lv_draw_image_dsc_init(&d);
            d.src = src;
            d.recolor = col;
            d.recolor_opa = LV_OPA_COVER;
            d.opa = opa;
            lv_area_t sa = { a->ui_x - 8, a->ui_y - 8, a->ui_x + src->header.w - 9, a->ui_y + src->header.h - 9 };
            lv_draw_image(layer, &d, &sa);
        }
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

static void fmt_from_you(const rm_ac_t *a, char *buf, size_t n)
{
    float x, y, t;
    double lat, lon;
    rm_pos(a, now_ms(), &x, &y, &t);
    geo_ll(&s_m->home, x, y, &lat, &lon);          /* the centre's NM, then home's */
    geo_xy(&s_me, lat, lon, &x, &y);
    float d = hypotf(x, y), b = fmodf(atan2f(x, y) / (float)GEO_RAD + 360, 360);
    snprintf(buf, n, d < 10 ? "%.1f NM %03.0f\xC2\xB0" : "%.0f NM %03.0f\xC2\xB0", d, b);
}

/* the type, spelt out: the feed's description, or the designator's name, or the designator */
static const char *type_text(const rm_ac_t *a)
{
    const char *name = rt_name(a->d.type);
    return name ? name : a->d.desc[0] ? a->d.desc : a->d.type;
}

/* the registration under the callsign (none when it is the title: no callsign) */
static const char *reg_text(const rm_ac_t *a) { return a->d.flight[0] ? a->d.reg : ""; }

/* who flies it: the feed's operator, or the airline of the callsign (radar_airlines.h), or "" */
static const char *op_name(const rm_ac_t *a)
{
    const char *name = a->d.op[0] ? a->d.op : ra_operator(a->d.flight);
    return name ? name : "";
}

/* operator and registration */
static void op_text(const rm_ac_t *a, char *buf, size_t n)
{
    const char *op = op_name(a), *reg = reg_text(a);
    snprintf(buf, n, "%s%s%s", op, op[0] && reg[0] ? " \xC2\xB7 " : "", reg);
}

/* only when it changed: a label set again is laid out and drawn again */
static void set_text(lv_obj_t *l, const char *t)
{
    if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t);
}

static void set_hidden(lv_obj_t *o, bool h)
{
    if (lv_obj_is_hidden(o) != h) lv_obj_set_hidden(o, h);
}

/* The card: callsign and registration, type (whole: wrapped, never cut), operator (and with a
 * photo, the photo beside them and its photographer), then feet, knots and NM away. It goes on the half of the screen the
 * aircraft isn't on, the names on the inside, where the round screen is widest. */
static void card_update(void)
{
    int i = sel_index();
    if (i < 0) {
        set_hidden(s_card, true);
        return;
    }
    const rm_ac_t *a = &s_m->ac[i];
    bool photo = s_photo_hex == s_sel;
    char buf[64];
    callsign(a, buf, sizeof buf);
    set_text(s_card_cs, buf);
    set_text(s_card_reg, reg_text(a));
    set_hidden(s_card_reg, !reg_text(a)[0]);
    set_text(s_card_type, type_text(a));
    set_hidden(s_card_type, !lv_label_get_text(s_card_type)[0]);
    set_text(s_card_op, op_name(a));
    set_hidden(s_card_op, !op_name(a)[0]);
    set_hidden(s_card_img, !photo);
    set_text(s_card_credit, photo ? s_photo_credit : "");
    set_hidden(s_card_credit, !photo || !s_photo_credit[0]);
    lv_text_align_t al = photo ? LV_TEXT_ALIGN_LEFT : LV_TEXT_ALIGN_CENTER;
    if (lv_obj_get_style_text_align(s_card_txt, 0) != al) {
        lv_obj_set_style_text_align(s_card_txt, al, 0);
        lv_flex_align_t fa = photo ? LV_FLEX_ALIGN_START : LV_FLEX_ALIGN_CENTER;
        lv_obj_set_flex_align(s_card_txt, LV_FLEX_ALIGN_START, fa, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_flex_align(s_card_csrow, fa, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
        lv_obj_set_width(s_card_txt, photo ? 186 : 290);
    }
    fmt_alt(a, buf, sizeof buf);
    set_text(s_card_v[0], buf);
    snprintf(buf, sizeof buf, a->d.have & RJ_GS ? "%.0f" : "-", a->d.gs);
    set_text(s_card_v[1], buf);
    /* on top, mirrored: the numbers at the narrow top, the names on the inside */
    lv_obj_set_flex_flow(s_card, s_card_top ? LV_FLEX_FLOW_COLUMN_REVERSE : LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_top(s_card, s_card_top ? 38 : 10, 0);
    lv_obj_set_style_pad_bottom(s_card, s_card_top ? 8 : 30, 0);
    lv_obj_set_style_pad_top(s_card_cols, s_card_top ? 0 : 4, 0);
    lv_obj_set_style_pad_bottom(s_card_cols, s_card_top ? 4 : 0, 0);
    set_hidden(s_card, false);
    lv_obj_update_layout(s_card);
    lv_obj_set_y(s_card, s_card_top ? 0 : S - lv_obj_get_height(s_card));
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
    if (s_photo_hex != hex) s_photo_hex = 0;
    if (s_cb && s_cb->photo) s_cb->photo(i >= 0 ? hex : 0, i >= 0 ? s_m->ac[i].d.reg : "");   /* fetched elsewhere */
    declutter();                                    /* its label first, or the label it had gone */
    bg_draw();                                      /* its path */
    lv_obj_invalidate(s_fg);
    card_update();
}

void radar_ui_photo(uint32_t hex, const uint16_t *px, int w, int h, const char *credit)
{
    if (!s_card || hex != s_sel) return;            /* another one since: not this one's */
    if (!s_photo_px) s_photo_px = RADAR_CALLOC(PHOTO_W * PHOTO_H, 2);
    if (!px || w < 1 || h < 1 || w > PHOTO_W || h > PHOTO_H || !s_photo_px) {
        s_photo_hex = 0;
    } else {
        memcpy(s_photo_px, px, (size_t)w * h * 2);
        s_photo_dsc = (lv_image_dsc_t){ .header = { .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565_SWAPPED,
                                                    .w = (uint32_t)w, .h = (uint32_t)h, .stride = (uint32_t)w * 2 },
                                        .data_size = (uint32_t)(w * h * 2), .data = (const uint8_t *)s_photo_px };
        snprintf(s_photo_credit, sizeof s_photo_credit, "%s", credit ? credit : "");
        lv_image_set_src(s_card_img, NULL);         /* the same address, new pixels: read again */
        lv_image_set_src(s_card_img, &s_photo_dsc);
        s_photo_hex = hex;
    }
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
    set_text(s_det_cs, buf);
    set_text(s_det_type, type_text(a));
    op_text(a, buf, sizeof buf);
    set_text(s_det_sub, buf);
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
    fmt_from_you(a, v[8], sizeof v[8]);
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

/* -------------------------------------------------------------- rings ----
 * Like the knob's own menu (ui.c): a long press opens the radar's ring and, while the same
 * finger stays down, the segment under it lights and the middle says what it is; lifting picks
 * it, lifting in the middle picks nothing. Exit is at the bottom, then clockwise Layers,
 * Position and Settings. Those three open a ring of their own, worked the same way or by taps:
 * a layer goes on or off, the scope moves to home or an airport, a setting changes. Lifting in
 * the middle closes it. One object draws a ring; a change redraws only the segments involved. */
#define RING_R_OUT   172
#define RING_R_IN    94
#define RING_R_HIT   64                   /* nearer the middle than this: nothing */
#define RING_GAP     3                    /* degrees between segments */
#define RING_MAX     24
#define RING_ICONS   8                    /* more segments than this: names only */
#define C_SEG        (pal()->seg)
#define C_SEG_ON     pal_mix(pal()->accent, 0x000000, 90)   /* a layer or setting that is on, the centre in use */
#define C_ON_ACC     (pal()->on_acc)

enum { RING_NONE, RING_MAIN, RING_LAYERS, RING_POSITION, RING_SETTINGS };
enum { M_EXIT, M_LAYERS, M_POSITION, M_SETTINGS, M_N };
enum { S_STATUS, S_FPS, S_ZOOM, S_LIMIT, S_MOTION, S_FINE, S_N };
static const char *const RING_NAME[] = { "-", "menu", "layers", "position", "settings" };
static const int LIMITS[RADAR_LIMITS] = { 50, 100, 200, 0 };   /* aircraft shown; 0: all */

static lv_obj_t *s_ring, *s_ring_draw, *s_ring_title, *s_ring_value;
static lv_obj_t *s_ring_icon[RING_MAX], *s_ring_lbl[RING_MAX];
static int s_ring_kind, s_ring_n, s_ring_hover = -1;
static lv_obj_t *s_fps;
static int s_shown;                   /* aircraft drawn, after the limit */

static const struct { const char *icon, *name; } LAYER[L_N] = {
    [L_AIRPORTS] = { ICON_FLIGHT, "Airports" },
    [L_APPROACHES] = { ICON_LAND, "Approaches" },
    [L_PATHS] = { ICON_ROUTE, "Paths" },
    [L_VECTORS] = { ICON_VECTOR, "Vectors" },
    [L_LABELS] = { ICON_LABEL, "Labels" },
    [L_WEATHER] = { ICON_RAIN, "Weather" },
};

static void redraw_all(void)
{
    declutter();
    bg_draw();
    lv_obj_invalidate(s_fg);
}

/* a new scale or centre: the water and the aircraft change together, so it is drawn at once */
static void redraw_all_now(void)
{
    declutter();
    bg_draw_at(true);
    lv_obj_invalidate(s_fg);
}

static void prefs_changed(void)
{
    s_prefs.layers = 0;
    for (int k = 0; k < L_N; k++) s_prefs.layers |= (uint8_t)(s_layer[k] << k);
    if (s_cb && s_cb->prefs) s_cb->prefs(&s_prefs);
}

/* which aircraft are drawn: past the limit, the small ones go first (the selected one, an
 * emergency and traffic on an approach or departure never), then the far ones */
static int keep_rank(const rm_ac_t *a)
{
    if (a->d.hex == s_sel || emergency(a)) return 100;
    if (a->phase != RM_NONE) return 50;
    if (a->d.ground) return 0;
    static const int8_t KIND[GFX_KINDS] = { [GFX_GROUND] = 0, [GFX_DRONE] = 0, [GFX_LIGHT] = 1, [GFX_GLIDER] = 1,
                                            [GFX_BALLOON] = 1, [GFX_HELI] = 2, [GFX_TWIN] = 2, [GFX_BIZJET] = 3,
                                            [GFX_TPROP] = 3, [GFX_REAR] = 3, [GFX_FIGHTER] = 3, [GFX_JET] = 3,
                                            [GFX_HEAVY] = 4, [GFX_QUAD] = 4 };
    return a->kind < GFX_KINDS ? KIND[a->kind] : 1;
}
static int by_keep(const void *x, const void *y)
{
    const rm_ac_t *a = &s_m->ac[*(const int16_t *)x], *b = &s_m->ac[*(const int16_t *)y];
    int ra = keep_rank(a), rb = keep_rank(b);
    if (ra != rb) return rb - ra;
    float da = a->x * a->x + a->y * a->y, db = b->x * b->x + b->y * b->y;
    return (da > db) - (da < db);
}
static void cull(void)
{
    int lim = LIMITS[s_prefs.limit < RADAR_LIMITS ? s_prefs.limit : RADAR_LIMITS - 1];
    for (int i = 0; i < s_m->n; i++) s_m->ac[i].ui_cull = 0;
    s_shown = s_m->n;
    if (!lim || s_m->n <= lim) return;
    for (int i = 0; i < s_m->n; i++) s_order[i] = (int16_t)i;
    qsort(s_order, s_m->n, sizeof *s_order, by_keep);
    for (int k = lim; k < s_m->n; k++) s_m->ac[s_order[k]].ui_cull = 1;
    s_shown = lim;
}

static float deg360(float d) { return d >= 360.0f ? d - 360.0f : d < 0 ? d + 360.0f : d; }
static float seg_mid(int k) { return 90.0f + 360.0f * (float)k / (float)s_ring_n; }   /* 0: bottom */

static void seg_area(int k, lv_area_t *a)       /* segment k's bounding box, absolute */
{
    float half = 180.0f / (float)s_ring_n;
    a->x1 = a->y1 = INT16_MAX;
    a->x2 = a->y2 = INT16_MIN;
    for (int i = 0; i <= 8; i++) {
        float deg = (seg_mid(k) - half + 2.0f * half * (float)i / 8.0f) * (float)M_PI / 180.0f;
        for (int r = RING_R_IN; r <= RING_R_OUT; r += RING_R_OUT - RING_R_IN) {
            int x = C + (int)lroundf(r * cosf(deg)), y = C + (int)lroundf(r * sinf(deg));
            a->x1 = LV_MIN(a->x1, x - 2); a->x2 = LV_MAX(a->x2, x + 2);
            a->y1 = LV_MIN(a->y1, y - 2); a->y2 = LV_MAX(a->y2, y + 2);
        }
    }
}

static bool seg_on(int k)                       /* filled: a layer or setting that is on, the centre in use */
{
    switch (s_ring_kind) {
    case RING_LAYERS:   return s_layer[k];
    case RING_POSITION: return k == s_centre;
    case RING_SETTINGS: return k == S_STATUS ? s_prefs.status : k == S_FPS ? s_prefs.fps
                             : k == S_ZOOM ? s_prefs.zoom : k == S_MOTION ? s_prefs.motion > 0
                             : k == S_FINE ? s_prefs.fine : LIMITS[s_prefs.limit] != 0;
    default:            return false;
    }
}

static void seg_text(int k, const char **icon, char *name, size_t n)
{
    static const char *const MAIN_ICON[M_N] = { ICON_EXIT, ICON_LAYERS, ICON_CENTRE, ICON_SETTINGS };
    static const char *const MAIN_NAME[M_N] = { "Exit", "Layers", "Position", "Settings" };
    static const char *const SET_ICON[S_N] = { ICON_INFO, ICON_SPEED, ICON_ZOOM, ICON_FLIGHT, ICON_MOTION, ICON_FINE };
    static const char *const SET_NAME[S_N] = { "Status", "FPS", "Zoom", "", "", "Fine" };
    switch (s_ring_kind) {
    case RING_MAIN:
        *icon = MAIN_ICON[k];
        snprintf(name, n, "%s", MAIN_NAME[k]);
        break;
    case RING_LAYERS:
        *icon = LAYER[k].icon;
        snprintf(name, n, "%s", LAYER[k].name);
        break;
    case RING_POSITION:
        *icon = k ? ICON_FLIGHT : ICON_HOME;
        if (k) snprintf(name, n, "%.4s", s_map->centre[k].ident);
        else snprintf(name, n, "Home");
        break;
    default:
        *icon = SET_ICON[k];
        if (k == S_LIMIT && LIMITS[s_prefs.limit]) snprintf(name, n, "Max %d", LIMITS[s_prefs.limit]);
        else if (k == S_MOTION) snprintf(name, n, "%d/s", MOTION_NAME[s_prefs.motion % RADAR_MOTIONS]);
        else snprintf(name, n, "%s", k == S_LIMIT ? "All" : SET_NAME[k]);
        break;
    }
}

static void ring_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.center.x = C;
    d.center.y = C;
    d.radius = RING_R_OUT;
    d.width = RING_R_OUT - RING_R_IN;
    float half = 180.0f / (float)s_ring_n;
    for (int k = 0; k < s_ring_n; k++) {
        float mid = seg_mid(k);
        d.start_angle = (lv_value_precise_t)deg360(mid - half + RING_GAP / 2.0f);   /* wraps through 0 */
        d.end_angle = (lv_value_precise_t)deg360(mid + half - RING_GAP / 2.0f);
        d.color = COL(k == s_ring_hover ? C_ACCENT : seg_on(k) ? C_SEG_ON : C_SEG);
        lv_draw_arc(layer, &d);
    }
}

/* the middle: what is under the finger, else what this ring is */
static void ring_middle(void)
{
    static const char *const TITLE[] = { "", "RADAR", "LAYERS", "POSITION", "SETTINGS" };
    char v[40] = "";
    const char *t = TITLE[s_ring_kind];
    int k = s_ring_hover;
    if (s_ring_kind == RING_MAIN && k >= 0) {
        static const char *const NAME[M_N] = { "EXIT", "LAYERS", "POSITION", "SETTINGS" };
        t = NAME[k];
        if (k == M_LAYERS) {
            int on = 0;
            for (int i = 0; i < L_N; i++) on += s_layer[i];
            snprintf(v, sizeof v, "%d of %d on", on, L_N);
        } else if (k == M_POSITION) {
            snprintf(v, sizeof v, "%s", s_map->centre[s_centre].name);
        }
    } else if (s_ring_kind == RING_LAYERS && k >= 0) {
        if (k == L_WEATHER) snprintf(v, sizeof v, "Rain radar %s", s_layer[k] ? "on" : "off");
        else snprintf(v, sizeof v, "%s %s", LAYER[k].name, s_layer[k] ? "on" : "off");
    } else if (s_ring_kind == RING_POSITION) {
        snprintf(v, sizeof v, "%s", s_map->centre[k >= 0 ? k : s_centre].name);
    } else if (s_ring_kind == RING_SETTINGS && k >= 0) {
        static const char *const WHAT[S_N] = { "Aircraft and age", "Frames a second", "Range on zoom", "", "",
                                               "Quarter pixels" };
        if (k == S_MOTION) {
            snprintf(v, sizeof v, "Moving %d times a second", MOTION_NAME[s_prefs.motion % RADAR_MOTIONS]);
        } else if (k == S_LIMIT) {
            if (LIMITS[s_prefs.limit]) snprintf(v, sizeof v, "At most %d aircraft", LIMITS[s_prefs.limit]);
            else snprintf(v, sizeof v, "All aircraft");
        } else {
            snprintf(v, sizeof v, "%s %s", WHAT[k], seg_on(k) ? "on" : "off");
        }
    }
    lv_label_set_text(s_ring_title, t);
    lv_label_set_text(s_ring_value, v);
}

static void seg_style(int k)                    /* its colours, after a hover or a change */
{
    lv_area_t a;
    seg_area(k, &a);
    lv_obj_invalidate_area(s_ring_draw, &a);
    bool lit = k == s_ring_hover, on = seg_on(k);
    uint32_t c = lit ? C_ON_ACC : on ? C_ACCENT : s_ring_kind == RING_MAIN && k == M_EXIT ? C_CORAL : C_TEXT;
    lv_obj_set_style_text_color(s_ring_icon[k], COL(c), 0);
    lv_obj_set_style_text_color(s_ring_lbl[k], COL(lit ? C_ON_ACC : on ? C_TEXT : C_MUTED), 0);
    const char *icon;
    char name[16];
    seg_text(k, &icon, name, sizeof name);
    if (strcmp(lv_label_get_text(s_ring_lbl[k]), name)) lv_label_set_text(s_ring_lbl[k], name);
}

static void ring_hover(int k)
{
    if (k == s_ring_hover) return;
    int old = s_ring_hover;
    s_ring_hover = k;
    if (old >= 0) seg_style(old);
    if (k >= 0) seg_style(k);
    ring_middle();
}

static int ring_hit(const lv_point_t *p)
{
    int dx = p->x - C, dy = p->y - C;
    if (dx * dx + dy * dy < RING_R_HIT * RING_R_HIT) return -1;
    int deg = ((int)lv_atan2(dy, dx) + 270) % 360;         /* 0 = bottom, clockwise, like the segments */
    return (deg * s_ring_n + 180) / 360 % s_ring_n;
}

static void ring_close(void)
{
    if (!s_ring) return;
    lv_obj_delete(s_ring);
    s_ring = NULL;
    s_ring_kind = RING_NONE;
    s_ring_hover = -1;
    lv_obj_invalidate(s_fg);                          /* the scope as it is now */
}

static void ring_input_cb(lv_event_t *e);

/* a ring of `kind` over the scope; the main one follows the finger that opened it */
static void ring_open(int kind)
{
    ring_close();
    s_ring_kind = kind;
    s_ring_n = kind == RING_MAIN ? M_N : kind == RING_LAYERS ? L_N : kind == RING_SETTINGS ? S_N : s_map->n_centre;
    if (s_ring_n > RING_MAX) s_ring_n = RING_MAX;
    s_ring_hover = -1;
    s_ring = lv_obj_create(s_scr);
    plain(s_ring);
    lv_obj_set_size(s_ring, S, S);
    lv_obj_set_style_bg_color(s_ring, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_ring, LV_OPA_COVER, 0);  /* opaque: nothing under it is drawn */
    /* the main ring: the finger stays on the scope, which keeps getting its events; the others
     * take their own */
    lv_obj_set_clickable(s_ring, kind != RING_MAIN);
    if (kind != RING_MAIN) {
        lv_obj_add_event_cb(s_ring, ring_input_cb, LV_EVENT_PRESSING, NULL);
        lv_obj_add_event_cb(s_ring, ring_input_cb, LV_EVENT_RELEASED, NULL);
        lv_obj_add_event_cb(s_ring, ring_input_cb, LV_EVENT_PRESS_LOST, NULL);
    }
    s_ring_draw = lv_obj_create(s_ring);
    plain(s_ring_draw);
    lv_obj_set_size(s_ring_draw, S, S);
    lv_obj_set_clickable(s_ring_draw, false);
    lv_obj_add_event_cb(s_ring_draw, ring_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    const int r_mid = (RING_R_OUT + RING_R_IN) / 2;
    bool icons = s_ring_n <= RING_ICONS;
    for (int k = 0; k < s_ring_n; k++) {
        float rad = seg_mid(k) * (float)M_PI / 180.0f;
        int x = (int)lroundf(r_mid * cosf(rad)), y = (int)lroundf(r_mid * sinf(rad));
        const char *icon;
        char name[16];
        seg_text(k, &icon, name, sizeof name);
        s_ring_icon[k] = text(s_ring, &icons_26, C_TEXT);
        lv_label_set_text(s_ring_icon[k], icon);
        lv_obj_align(s_ring_icon[k], LV_ALIGN_CENTER, x, y - 10);
        lv_obj_set_hidden(s_ring_icon[k], !icons);
        s_ring_lbl[k] = text(s_ring, icons ? &jost_12 : &jost_14, C_MUTED);
        lv_obj_set_width(s_ring_lbl[k], 76);
        lv_label_set_long_mode(s_ring_lbl[k], LV_LABEL_LONG_MODE_DOTS);
        lv_label_set_text(s_ring_lbl[k], name);
        lv_obj_align(s_ring_lbl[k], LV_ALIGN_CENTER, x, icons ? y + 14 : y);
        seg_style(k);
    }
    s_ring_title = text(s_ring, &jost_medium_14, C_MUTED);
    lv_obj_set_style_text_letter_space(s_ring_title, 3, 0);
    lv_obj_align(s_ring_title, LV_ALIGN_CENTER, 0, -14);
    s_ring_value = text(s_ring, &jost_16, C_TEXT);
    lv_obj_set_width(s_ring_value, 150);
    lv_label_set_long_mode(s_ring_value, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(s_ring_value, LV_ALIGN_CENTER, 0, 12);
    ring_middle();
    lv_obj_update_layout(s_ring);                     /* hit tests from the next event on */
}

static void settings_apply(void);

/* lifted on segment k (-1: the middle) */
static void ring_pick(int k)
{
    int kind = s_ring_kind;
    if (k < 0) { ring_close(); return; }
    switch (kind) {
    case RING_MAIN:
        if (k == M_EXIT) { ring_close(); if (s_cb && s_cb->exit) s_cb->exit(); return; }
        ring_open(k == M_LAYERS ? RING_LAYERS : k == M_POSITION ? RING_POSITION : RING_SETTINGS);
        return;
    case RING_LAYERS:
        s_layer[k] = !s_layer[k];
        prefs_changed();
        if (k == L_WEATHER) wx_tell();
        redraw_all();                                   /* under the ring: shown when it closes */
        if (k == L_WEATHER) status_update();
        break;
    case RING_POSITION:
        ring_close();
        centre_on(k);
        return;
    case RING_SETTINGS:
        if (k == S_STATUS) s_prefs.status = !s_prefs.status;
        if (k == S_FPS) s_prefs.fps = !s_prefs.fps;
        if (k == S_ZOOM) s_prefs.zoom = !s_prefs.zoom;
        if (k == S_LIMIT) s_prefs.limit = (uint8_t)((s_prefs.limit + 1) % RADAR_LIMITS);
        if (k == S_MOTION) s_prefs.motion = (uint8_t)((s_prefs.motion + 1) % RADAR_MOTIONS);
        if (k == S_FINE) s_prefs.fine = !s_prefs.fine;
        prefs_changed();
        settings_apply();
        break;
    }
    int lit = s_ring_hover;
    s_ring_hover = -1;                                  /* the change shows, not the finger */
    if (lit >= 0) seg_style(lit);
    seg_style(k);
    s_ring_hover = k;
    ring_middle();
    s_ring_hover = -1;
}

/* the finger on a ring: the scope's for the main ring (it opened it), the ring's own else */
static void ring_input_cb(lv_event_t *e)
{
    if (!s_ring) return;
    lv_event_code_t code = lv_event_get_code(e);
    lv_point_t p;
    lv_indev_get_point(lv_indev_active(), &p);
    if (code == LV_EVENT_PRESSING) ring_hover(ring_hit(&p));
    else if (code == LV_EVENT_RELEASED) ring_pick(ring_hit(&p));
    else if (code == LV_EVENT_PRESS_LOST) ring_hover(-1);
}

/* ------------------------------------------------------------- centres ---- */
static void apt_xy(void)
{
    for (int i = 0; i < s_map->n_apt; i++)
        geo_xy(&s_m->home, s_map->apt[i].lat / 1e6, s_map->apt[i].lon / 1e6, &s_apt_xy[2 * i], &s_apt_xy[2 * i + 1]);
}

static void apt_select(int i);

static void centre_on(int k)
{
    if (k == s_centre || k < 0 || k >= s_map->n_centre) return;
    apt_select(-1);
    if (s_cb && s_cb->centred) s_cb->centred(k);   /* the model, around the new centre */
    s_centre = k;
    apt_xy();
    for (int i = 0; i < s_m->n; i++) s_m->ac[i].ui_x = HIDDEN;   /* placed afresh */
    cull();                                        /* the far ones are others now */
    set_zoom(s_zoom);                              /* its water, the label, the feed's area */
    redraw_all_now();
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
    lv_obj_set_style_bg_color(s_apc, COL(C_CARD), 0);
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
    lv_obj_set_style_bg_color(s_apc_go, COL(C_SEG_ON), 0);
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

static void long_cb(lv_event_t *e) { ring_open(RING_MAIN); }
static void scope_press_cb(lv_event_t *e)        /* the finger that opened the main ring */
{
    if (s_ring_kind == RING_MAIN) ring_input_cb(e);
}

/* the scope can't be seen: the details, or the menu or list over it (they would be redrawn
 * under every aircraft box for nothing) */
static bool covered(void)
{
    return !lv_obj_is_hidden(s_det) || s_ring;
}

static void tick_(void);
static void tick_cb(lv_timer_t *timer)
{
    uint32_t t = rp_t0();
    tick_();
    rp_end(RP_TICK, t);
}
static void tick_(void)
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

/* Opening shows the home cover's picture, then the scope as soon as the map is in; the rows
 * (Wi-Fi, Map, Traffic) come up only when one of them fails before the first traffic. */
void radar_ui_loading(const radar_ui_cb_t *cb)
{
    s_cb = cb;
    s_scr = lv_obj_create(NULL);
    plain(s_scr);
    lv_obj_set_style_bg_color(s_scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    s_pic = lv_image_create(s_scr);
    const lv_image_dsc_t *pic = palette_radar_cover();
    if (pic) lv_image_set_src(s_pic, pic);
    lv_obj_center(s_pic);
    lv_obj_t *pc = text(s_pic, &jost_12, C_MUTED);   /* the map's credit, as on the rows */
    lv_label_set_text(pc, "\xC2\xA9 OpenMapTiles \xC2\xA9 OpenStreetMap contributors");
    lv_obj_align(pc, LV_ALIGN_BOTTOM_MID, 0, -40);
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
    lv_obj_set_style_arc_color(sp, lv_color_hex(pal()->button), LV_PART_MAIN);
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
    lv_label_set_text(credit, "\xC2\xA9 OpenMapTiles \xC2\xA9 OpenStreetMap contributors\nOurAirports \xC2\xB7 airplanes.live \xC2\xB7 adsb.lol\nRainViewer");
    lv_obj_align(credit, LV_ALIGN_CENTER, 0, 96);
    lv_obj_set_hidden(s_load, true);
    lv_screen_load(s_scr);
}

void radar_ui_row(int row, int state, const char *txt)
{
    if (row < 0 || row >= RADAR_ROWS) return;
    s_row_state[row] = state;
    snprintf(s_row_text[row], sizeof s_row_text[row], "%s", txt);
    if (!s_load) return;
    const uint32_t DOT[] = { pal_mix(C_FAINT, 0x000000, 160), C_ACCENT, C_ACCENT, C_CORAL };
    lv_obj_set_style_bg_color(s_row_dot[row], COL(DOT[state]), 0);
    lv_obj_set_style_bg_opa(s_row_dot[row], state == RADAR_BUSY ? LV_OPA_60 : LV_OPA_COVER, 0);
    lv_label_set_text(s_row_txt[row], txt);
    lv_obj_set_style_text_color(s_row_txt[row], COL(state == RADAR_FAILED ? C_CORAL : C_MUTED), 0);
    if (state == RADAR_FAILED) {                     /* no traffic yet and trouble: say what */
        lv_obj_set_hidden(s_load, false);
        lv_obj_move_foreground(s_load);
    }
    if (s_fg) status_update();                       /* the status line says what it is doing */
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
    wx_tell();
}

/* the rain radar: what the scope shows now (it fetches what it hasn't got) */
static void wx_tell(void)
{
    if (s_cb && s_cb->wx && s_m) s_cb->wx(s_layer[L_WEATHER], s_m->home.lat, s_m->home.lon, rmap_zoom_nm(s_map, s_zoom));
}

void radar_ui_wx(wx_grid_t *g, const char *why)
{
    if (!s_fg) return;
    if (g) {
        wx_ref(g);
        wx_unref(s_wx);
        s_wx = g;
        s_wx_gen++;
        s_wx_why[0] = 0;
        if (s_layer[L_WEATHER]) bg_draw();
    } else {
        snprintf(s_wx_why, sizeof s_wx_why, "%s", why ? why : "No rain radar");
    }
    status_update();
}

bool radar_ui_open(const rmap_t *map, rm_t *model, int zoom, int centre, double lat, double lon)
{
    s_map = map;
    s_m = model;
    s_centre = centre >= 0 && centre < map->n_centre ? centre : 0;
    geo_home(&s_me, lat, lon);
    s_px = RADAR_CALLOC(S * S, sizeof *s_px);
    s_spr = RADAR_CALLOC(GFX_KINDS * ROTS, sizeof *s_spr);
    s_spr_ok = RADAR_CALLOC(GFX_KINDS * ROTS, 1);
    s_spr_box = RADAR_CALLOC(GFX_KINDS * ROTS, sizeof *s_spr_box);
    s_fine_px = RADAR_CALLOC(RM_MAX, FINE_SPR * FINE_SPR);
    s_fine_dsc = RADAR_CALLOC(RM_MAX, sizeof *s_fine_dsc);
    s_fine_key = RADAR_CALLOC(RM_MAX, sizeof *s_fine_key);
    s_fine_box = RADAR_CALLOC(RM_MAX, sizeof *s_fine_box);
    s_box = RADAR_CALLOC(RM_MAX, sizeof *s_box);
    s_band_ac = RADAR_CALLOC((size_t)RM_MAX * BANDS, sizeof *s_band_ac);
    s_pick = RADAR_CALLOC(RM_MAX, sizeof *s_pick);
    s_band_frame = 0;
    s_apt_xy = RADAR_CALLOC(map->n_apt ? 2 * map->n_apt : 1, sizeof *s_apt_xy);
    s_apt_px = RADAR_CALLOC(map->n_apt ? 2 * map->n_apt : 1, sizeof *s_apt_px);
    s_order = RADAR_CALLOC(RM_MAX, sizeof *s_order);
    bool bg_ok = true;                               /* the background's snapshots, its back buffer */
    s_end_cap = map->n_rwy ? 2 * map->n_rwy : 1;
    for (int k = 0; k < 2; k++) {
        s_snap[k].end = RADAR_CALLOC(s_end_cap, sizeof *s_snap[k].end);
        s_snap[k].ac = RADAR_CALLOC(RM_MAX, sizeof *s_snap[k].ac);
        s_snap[k].pt = RADAR_CALLOC(RM_MAX * RM_TRAIL, sizeof *s_snap[k].pt);
        bg_ok = bg_ok && s_snap[k].end && s_snap[k].ac && s_snap[k].pt;
    }
    if (s_cb && s_cb->bg) {
        s_back = RADAR_CALLOC(S * S, sizeof *s_back);
        bg_ok = bg_ok && s_back;
    }
    atomic_store(&s_bg_state, st(-1, -1));
    if (!s_px || !s_spr || !s_spr_ok || !s_fine_px || !s_fine_dsc || !s_fine_key || !s_fine_box || !s_box || !s_band_ac || !s_pick || !s_spr_box || !s_apt_xy ||
        !s_apt_px || !s_order || !bg_ok) {
        radar_ui_close();
        return false;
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
    lv_obj_add_event_cb(s_bg, bg_cover_cb, LV_EVENT_COVER_CHECK, NULL);
    s_fg = lv_obj_create(s_scr);
    plain(s_fg);
    lv_obj_set_size(s_fg, S, S);
    lv_obj_set_clickable(s_fg, true);
    lv_obj_move_to_index(s_fg, 1);
    lv_obj_add_event_cb(s_fg, fg_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    lv_display_add_event_cb(lv_obj_get_display(s_fg), frame_cb, LV_EVENT_REFR_START, NULL);
    lv_obj_add_event_cb(s_fg, tap_cb, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(s_fg, long_cb, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_add_event_cb(s_fg, scope_press_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_fg, scope_press_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_fg, scope_press_cb, LV_EVENT_PRESS_LOST, NULL);
    s_range = text(s_fg, &jost_14, C_MUTED);
    lv_obj_align(s_range, LV_ALIGN_TOP_MID, 0, 16);
    s_status = text(s_fg, &jost_12, C_MUTED);
    lv_obj_align(s_status, LV_ALIGN_BOTTOM_MID, 0, -14);
    s_fps = text(s_fg, &jost_12, C_MUTED);           /* Settings > FPS: under the range */
    lv_obj_set_style_bg_color(s_fps, lv_color_black(), 0);   /* readable over traffic */
    lv_obj_set_style_bg_opa(s_fps, LV_OPA_70, 0);
    lv_obj_set_style_radius(s_fps, 6, 0);
    lv_obj_set_style_pad_hor(s_fps, 6, 0);
    lv_obj_align(s_fps, LV_ALIGN_TOP_MID, 0, 36);
    lv_obj_set_hidden(s_fps, !s_prefs.fps);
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
    lv_obj_set_size(s_card, S, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(s_card, COL(C_CARD), 0);
    lv_obj_set_style_bg_opa(s_card, LV_OPA_COVER, 0);   /* opaque: LVGL draws nothing under it */
    lv_obj_set_clickable(s_card, true);
    lv_obj_set_flex_flow(s_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    s_card_id = lv_obj_create(s_card);              /* the photo, if any, beside the names */
    plain(s_card_id);
    lv_obj_set_clickable(s_card_id, false);         /* a tap anywhere on the card is the card's */
    lv_obj_set_size(s_card_id, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_card_id, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_card_id, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_card_id, 10, 0);
    s_card_img = lv_image_create(s_card_id);
    lv_obj_set_clickable(s_card_img, false);
    lv_obj_set_style_radius(s_card_img, 6, 0);
    lv_obj_set_style_clip_corner(s_card_img, true, 0);
    lv_obj_set_hidden(s_card_img, true);
    s_card_txt = lv_obj_create(s_card_id);
    plain(s_card_txt);
    lv_obj_set_clickable(s_card_txt, false);
    lv_obj_set_size(s_card_txt, 290, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_card_txt, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_card_txt, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_text_align(s_card_txt, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_row(s_card_txt, -2, 0);
    s_card_csrow = lv_obj_create(s_card_txt);       /* the callsign, the registration after it */
    plain(s_card_csrow);
    lv_obj_set_clickable(s_card_csrow, false);
    lv_obj_set_size(s_card_csrow, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_card_csrow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_card_csrow, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(s_card_csrow, 8, 0);
    s_card_cs = text(s_card_csrow, &jost_20, C_TEXT);
    s_card_reg = text(s_card_csrow, &jost_14, C_MUTED);
    lv_obj_set_style_pad_bottom(s_card_reg, 2, 0);  /* on the callsign's baseline */
    s_card_type = text(s_card_txt, &jost_14, C_TEXT);
    s_card_op = text(s_card_txt, &jost_14, C_MUTED);
    s_card_credit = text(s_card_txt, &jost_14, C_FAINT); /* the photographer: jost_12 lacks accents */
    lv_obj_t *const tl[3] = { s_card_type, s_card_op, s_card_credit };
    for (int k = 0; k < 3; k++) {
        lv_obj_set_width(tl[k], LV_PCT(100));
        lv_obj_remove_local_style_prop(tl[k], LV_STYLE_TEXT_ALIGN, 0);   /* the column's: centred, or left by a photo */
        lv_label_set_long_mode(tl[k], k == 0 ? LV_LABEL_LONG_MODE_WRAP : LV_LABEL_LONG_MODE_DOTS);
        if (k) lv_obj_set_height(tl[k], 20);       /* one line, cut short with dots */
    }
    lv_obj_t *cols = s_card_cols = lv_obj_create(s_card);
    plain(cols);
    lv_obj_set_clickable(cols, false);              /* a tap anywhere on the card is the card's */
    lv_obj_set_size(cols, 210, LV_SIZE_CONTENT);   /* two, near the middle: clear of the round edge */
    lv_obj_set_flex_flow(cols, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(cols, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    static const char *const CAP[2] = { "FEET", "KNOTS" };   /* how far: the details' FROM YOU */
    for (int k = 0; k < 2; k++) {
        lv_obj_t *c = lv_obj_create(cols);
        plain(c);
        lv_obj_set_clickable(c, false);
        lv_obj_set_size(c, 100, LV_SIZE_CONTENT);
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
    lv_obj_align(s_det_cs, LV_ALIGN_TOP_MID, 0, 26);
    s_det_type = text(s_det, &jost_14, C_TEXT);
    lv_obj_set_width(s_det_type, 250);
    lv_label_set_long_mode(s_det_type, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(s_det_type, LV_ALIGN_TOP_MID, 0, 62);
    s_det_sub = text(s_det, &jost_14, C_MUTED);
    lv_obj_set_width(s_det_sub, 280);
    lv_label_set_long_mode(s_det_sub, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(s_det_sub, LV_ALIGN_TOP_MID, 0, 80);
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
    for (int k = 0; k < L_N; k++) s_layer[k] = (s_prefs.layers >> k) & 1;
    cull();
    if (s_pic) {                                     /* the map is in: the scope from now */
        lv_obj_delete(s_pic);
        s_pic = NULL;
        palette_radar_cover_free();                  /* its memory, for the scope's */
    }
    if (s_load) lv_obj_move_foreground(s_load);
    set_zoom(zoom);
    redraw_all_now();
    s_tick = lv_timer_create(tick_cb, TICK_MS[s_prefs.motion % RADAR_MOTIONS], NULL);
    return true;
}

/* on the knob the radar never closes (its Exit restarts): nothing waits for the background task */
void radar_ui_close(void)
{
    if (s_fg) lv_display_remove_event_cb_with_user_data(lv_obj_get_display(s_fg), frame_cb, NULL);
    if (s_tick) lv_timer_delete(s_tick);
    s_tick = NULL;
    for (int k = 0; k < 2; k++) {
        RADAR_FREE(s_snap[k].end);
        RADAR_FREE(s_snap[k].ac);
        RADAR_FREE(s_snap[k].pt);
        wx_unref(s_snap[k].wx);
        s_snap[k] = (bg_snap_t){ 0 };
    }
    RADAR_FREE(s_back);
    s_back = NULL;
    RADAR_FREE(s_base);
    s_base = NULL;
    s_base_ok = false;
    s_back_gen = s_bg_shown = 0;
    RADAR_FREE(s_px);
    RADAR_FREE(s_spr);
    for (int k = 0; k < GFX_KINDS; k++) {
        RADAR_FREE(s_spr_px[k]);
        RADAR_FREE(s_mask[k]);
        s_spr_px[k] = NULL;
        s_mask[k] = NULL;
    }
    RADAR_FREE(s_spr_ok);
    RADAR_FREE(s_fine_px);
    RADAR_FREE(s_fine_dsc);
    RADAR_FREE(s_fine_key);
    RADAR_FREE(s_fine_box);
    RADAR_FREE(s_box);
    RADAR_FREE(s_band_ac);
    RADAR_FREE(s_pick);
    RADAR_FREE(s_spr_box);
    s_spr_ok = NULL;
    s_fine_px = NULL;
    s_fine_dsc = NULL;
    s_fine_key = NULL;
    s_fine_box = NULL;
    s_box = NULL;
    s_band_ac = NULL;
    s_pick = NULL;
    s_spr_box = NULL;
    wx_unref(s_wx);
    s_wx = NULL;
    s_wx_why[0] = 0;
    RADAR_FREE(s_apt_xy);
    RADAR_FREE(s_apt_px);
    RADAR_FREE(s_order);
    RADAR_FREE(s_photo_px);
    s_photo_px = NULL;
    s_photo_hex = 0;
    s_card = NULL;
    s_px = NULL;
    s_spr = NULL;
    s_apt_xy = NULL;
    s_apt_px = NULL;
    s_order = NULL;
    s_bg = s_fg = NULL;
    s_apt = -1;
    s_ring = NULL;                                      /* went with the screen */
    s_ring_kind = RING_NONE;
    s_ring_hover = -1;
}

bool radar_ui_knob(int delta)
{
    if (!s_fg || s_ring) return false;                 /* a ring: touch only */
    int z = s_zoom - delta;                            /* clockwise: in */
    if (z < 0) z = 0;
    if (z > s_map->n_zoom - 1) z = s_map->n_zoom - 1;
    if (z == s_zoom) return false;
    uint32_t t = rp_t0();
    set_zoom(z);
    redraw_all_now();
    rp_end(RP_KNOB, t);
    if (s_prefs.zoom) {                                /* Settings > Zoom: the range, big, a moment */
        lv_obj_set_hidden(s_flash, false);
        s_flash_until = now_ms() + FLASH_MS;
    }
    return true;
}

/* the rain radar's line, over the status: its credit and how old the picture is, or why there is
 * none ("" while the layer is off, or before the first) */
static void wx_line(char *buf, size_t n)
{
    buf[0] = 0;
    if (!s_layer[L_WEATHER]) return;
    if (s_wx_why[0] && !s_wx) {
        snprintf(buf, n, "%s", s_wx_why);
    } else if (s_wx) {
        /* the knob's clock on the feed's (rm_answer_ms): wall time, once a poll has set it */
        if (s_m->clk_ms) {
            double unix_s = ((double)now_ms() + s_m->clk_off) / 1000.0;
            int min = (int)((unix_s - s_wx->time) / 60);
            snprintf(buf, n, "RainViewer \xC2\xB7 %d min", min < 0 ? 0 : min);
        } else {
            snprintf(buf, n, "RainViewer");
        }
    }
}

static void status_update(void)
{
    uint32_t now = now_ms();
    int age = s_m->poll_ms ? (int)((now - s_m->poll_ms) / 1000) : -1;
    bool bad = s_why[0] || age < 0 || age > 30;
    char main[64], wx[48], buf[116];
    if (s_why[0]) snprintf(main, sizeof main, "%s", s_why);
    else if (age < 0)                                /* starting: what it is doing */
        snprintf(main, sizeof main, "%s", s_row_state[RADAR_ROW_MAP] == RADAR_BUSY ? "Loading the map"
                                          : s_row_state[RADAR_ROW_WIFI] != RADAR_OK ? "Joining Wi-Fi"
                                          : s_row_state[RADAR_ROW_TRAFFIC] == RADAR_BUSY ? "Asking for traffic"
                                          : "Waiting for traffic");
    else if (s_shown < s_m->n) snprintf(main, sizeof main, "%d of %d aircraft \xC2\xB7 %d s", s_shown, s_m->n, age);
    else snprintf(main, sizeof main, "%d aircraft \xC2\xB7 %d s", s_m->n, age);
    wx_line(wx, sizeof wx);
    bool show = s_prefs.status || bad;               /* Settings > Status; trouble always shows */
    /* the rain's credit shows with the rain, Status or not; the line above, where the round
     * screen is wider */
    if (show && wx[0]) snprintf(buf, sizeof buf, "%s\n%s", wx, main);
    else snprintf(buf, sizeof buf, "%s", show ? main : wx);
    set_text(s_status, buf);
    lv_obj_set_style_text_color(s_status, COL(s_why[0] || age > 30 ? C_CORAL : C_MUTED), 0);
    lv_obj_set_hidden(s_status, !show && !wx[0]);
}

/* after a setting changed: what it shows */
static void settings_apply(void)
{
    lv_obj_set_hidden(s_fps, !s_prefs.fps);
    if (!s_prefs.fps) lv_label_set_text(s_fps, "");
    if (!s_prefs.zoom) lv_obj_set_hidden(s_flash, true);
    if (s_tick) lv_timer_set_period(s_tick, TICK_MS[s_prefs.motion % RADAR_MOTIONS]);
    cull();
    redraw_all();
    status_update();
}

void radar_ui_prefs(const radar_prefs_t *p)
{
    s_prefs = *p;
    if (s_prefs.limit >= RADAR_LIMITS) s_prefs.limit = RADAR_LIMITS - 1;
    if (s_prefs.motion >= RADAR_MOTIONS) s_prefs.motion = RADAR_MOTIONS - 1;
    for (int k = 0; k < L_N; k++) s_layer[k] = (s_prefs.layers >> k) & 1;
}

static const char *const LAYER_KEY[L_N] = { "airports", "approaches", "paths", "vectors", "labels", "weather" };

const char *radar_ui_set(const char *what, const char *value)
{
    static const char USAGE[] = "radar set <airports|approaches|paths|vectors|labels|weather|status|fps|zoom|fine|blit> "
                                "<on|off>, motion <20|30|60>, limit <50|100|200|0>";
    if (!s_fg) return "the scope isn't open";
    if (!what || !value) return USAGE;
    bool on = !strcmp(value, "on") || !strcmp(value, "1"), off = !strcmp(value, "off") || !strcmp(value, "0");
    int v = atoi(value);
    for (int k = 0; k < L_N; k++)
        if (!strcmp(what, LAYER_KEY[k])) {
            if (!on && !off) return USAGE;
            s_layer[k] = on;
            prefs_changed();
            if (k == L_WEATHER) wx_tell();
            redraw_all();
            status_update();
            return NULL;
        }
    if (!strcmp(what, "blit")) {                    /* a debugging switch, not kept: fg_target */
        if (!on && !off) return USAGE;
        s_direct = on;
        redraw_all();
        return NULL;
    }
    if (!strcmp(what, "motion")) {
        int m = -1;
        for (int k = 0; k < RADAR_MOTIONS; k++)
            if (v == MOTION_NAME[k]) m = k;
        if (m < 0) return "radar set motion <20|30|60>";
        s_prefs.motion = (uint8_t)m;
    } else if (!strcmp(what, "limit")) {
        int m = -1;
        for (int k = 0; k < RADAR_LIMITS; k++)
            if (LIMITS[k] == v && (v || value[0] == '0')) m = k;
        if (m < 0) return "radar set limit <50|100|200|0>";
        s_prefs.limit = (uint8_t)m;
    } else {
        bool *b = !strcmp(what, "status") ? &s_prefs.status : !strcmp(what, "fps") ? &s_prefs.fps
                : !strcmp(what, "zoom") ? &s_prefs.zoom : !strcmp(what, "fine") ? &s_prefs.fine : NULL;
        if (!b || (!on && !off)) return USAGE;
        *b = on;
    }
    prefs_changed();
    settings_apply();
    return NULL;
}

size_t radar_ui_settings_text(char *buf, size_t n)
{
    size_t k = 0;
    if (!n) return 0;
    buf[0] = 0;
    for (int i = 0; i < L_N && k < n; i++)
        k += (size_t)snprintf(buf + k, n - k, "%s %s  ", LAYER_KEY[i], s_layer[i] ? "on" : "off");
    if (k < n)
        k += (size_t)snprintf(buf + k, n - k, "\nstatus %s  fps %s  zoom %s  fine %s  motion %d  limit %d  blit %s\n",
                              s_prefs.status ? "on" : "off", s_prefs.fps ? "on" : "off", s_prefs.zoom ? "on" : "off",
                              s_prefs.fine ? "on" : "off", MOTION_NAME[s_prefs.motion % RADAR_MOTIONS],
                              LIMITS[s_prefs.limit % RADAR_LIMITS], s_direct ? "on" : "off");
    return k < n ? k : n - 1;
}

bool radar_ui_fps_wanted(void) { return s_fg && s_prefs.fps; }

void radar_ui_fps(const char *text)
{
    if (s_fps && s_prefs.fps && strcmp(lv_label_get_text(s_fps), text)) lv_label_set_text(s_fps, text);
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
        cull();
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
        bool rows = s_load && !lv_obj_is_hidden(s_load);
        k = put(buf, n, k, "radar %s", rows ? "status" : s_fg ? "scope" : "loading");
        if (s_fg) {
            const char *top = !lv_obj_is_hidden(s_det) ? "details" : s_ring ? RING_NAME[s_ring_kind]
                            : !lv_obj_is_hidden(s_apc) ? "airport" : !lv_obj_is_hidden(s_card) ? "card" : "-";
            char lay[L_N + 1];
            for (int i = 0; i < L_N; i++) lay[i] = s_layer[i] ? '1' : '0';
            lay[L_N] = 0;
            int age = s_m->poll_ms ? (int)((now_ms() - s_m->poll_ms) / 1000) : -1;
            k = put(buf, n, k, "  zoom %d  range %.1f  centre %.4s  aircraft %d  poll %d  sel %06lX  airport %.4s"
                    "  open %s  hover %d  layers %s  shown %d  status %d  fps %d  zoomlabel %d  limit %d  motion %d"
                    "  fine %d\n", s_zoom,
                    rmap_zoom_nm(s_map, s_zoom), s_map->centre[s_centre].ident, s_m->n, age,
                    (unsigned long)(s_sel & 0xFFFFFF), s_apt >= 0 ? s_map->apt[s_apt].ident : "-", top, s_ring_hover, lay,
                    s_shown, s_prefs.status, s_prefs.fps, s_prefs.zoom, LIMITS[s_prefs.limit],
                    1000 / TICK_MS[s_prefs.motion % RADAR_MOTIONS], s_prefs.fine);
            const char *line = lv_obj_is_hidden(s_status) ? "-" : lv_label_get_text(s_status), *nl = strchr(line, '\n');
            if (nl) k = put(buf, n, k, "line %.*s | %s\n", (int)(nl - line), line, nl + 1);   /* the rain's, then the status */
            else k = put(buf, n, k, "line %s\n", line);
            if (s_wx) k = put(buf, n, k, "wx %lu z%d %dx%d colours %d\n", (unsigned long)s_wx->time, s_wx->z, s_wx->nx,
                              s_wx->ny, s_wx->n_pal);
            else if (s_wx_why[0]) k = put(buf, n, k, "wx - %s\n", s_wx_why);
            if (!lv_obj_is_hidden(s_card))                /* where it is, its photo, its type */
                k = put(buf, n, k, "card %d %d photo %d type %s\n", (int)lv_obj_get_y(s_card),
                        (int)(lv_obj_get_y(s_card) + lv_obj_get_height(s_card)), !lv_obj_is_hidden(s_card_img),
                        lv_label_get_text(s_card_type));
            if (!lv_obj_is_hidden(s_card)) k = put(buf, n, k, "card_op %s\n", lv_label_get_text(s_card_op));
            k = put(buf, n, k, "bg %lu %lu\n", (unsigned long)s_bg_shown, (unsigned long)s_bg_gen);   /* shown, newest */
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
