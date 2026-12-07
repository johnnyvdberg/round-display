#include "ui.h"
#include <stddef.h>
#include <string.h>
#include <math.h>
#include "lvgl.h"
#include "usbdisk.h"
#include "netcfg.h"

/* fonts/: Jost (SIL Open Font License) and Material Symbols Rounded (Apache 2.0), converted
 * with lv_font_conv; see fonts/README.md */
LV_FONT_DECLARE(jost_14)
LV_FONT_DECLARE(jost_16)
LV_FONT_DECLARE(jost_20)
LV_FONT_DECLARE(jost_medium_14)
LV_FONT_DECLARE(jost_light_26)
LV_FONT_DECLARE(jost_light_44)
LV_FONT_DECLARE(jost_light_84)
LV_FONT_DECLARE(icons_16)
LV_FONT_DECLARE(icons_26)
LV_FONT_DECLARE(icons_56)

/* Material Symbols code points, UTF-8 */
#define ICON_LIGHT      "\xEE\x83\xB0"   /* U+E0F0 lightbulb */
#define ICON_BLINDS     "\xEE\x8A\x86"   /* U+E286 blinds */
#define ICON_FAN        "\xEF\x85\xA8"   /* U+F168 mode_fan */
#define ICON_SPEAKER    "\xEE\x8C\xAD"   /* U+E32D speaker */
#define ICON_THERMO     "\xEF\x81\xB6"   /* U+F076 thermostat */
#define ICON_TUNE       "\xEE\x90\xA9"   /* U+E429 tune */
#define ICON_HOME       "\xEE\xA2\x8A"   /* U+E88A home */
#define ICON_SETTINGS   "\xEE\xA2\xB8"   /* U+E8B8 settings */
#define ICON_BT         "\xEE\x86\xA7"   /* U+E1A7 bluetooth */
#define ICON_BATTERY    "\xEE\x86\xA4"   /* U+E1A4 battery_full */
#define ICON_CHARGING   "\xEE\x86\xA3"   /* U+E1A3 battery_charging_full */
#define ICON_BOLT       "\xEE\xA8\x8B"   /* U+EA0B bolt */
#define ICON_USB        "\xEE\x87\xA0"   /* U+E1E0 usb */

/* Palette: the housing is bright red, so the screen stays black with warm whites and greys
 * and a single cool accent, teal, the complement of the red. */
#define COLOR_ACCENT  lv_color_hex(0x5FD4CC)
#define COLOR_ON_ACC  lv_color_hex(0x04110F)          /* text on the accent */
#define COLOR_TEXT    lv_color_hex(0xF5F1EC)
#define COLOR_MUTED   lv_color_hex(0x9C978F)
#define COLOR_FAINT   lv_color_hex(0x5C5853)
#define COLOR_LINE    lv_color_hex(0x1F1D1B)          /* dividers */
#define COLOR_OFF     lv_color_hex(0x262422)          /* unlit stripes */
#define COLOR_SEG     lv_color_hex(0x151413)          /* menu segments, buttons */
#define COLOR_BUTTON  lv_color_hex(0x1C1B19)
#define COLOR_LIMIT   lv_color_hex(0xFF7A5C)
#define COLOR_DIM     lv_color_mix(COLOR_ACCENT, lv_color_black(), 90)   /* ~35 % intensity */

static const ui_cb_t *s_cb;
static lv_obj_t *s_main_scr, *s_body, *s_home, *s_dialview;
static bool s_stress;
static lv_obj_t *s_set_scr;              /* settings screen, if open */

/* --------------------------------------------------------------- helpers ---- */
static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, int y)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(l, "");
    lv_obj_align(l, LV_ALIGN_CENTER, 0, y);
    return l;
}

/* one line of at most width px, "..." when longer */
static lv_obj_t *dots_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t color, int y, int width)
{
    lv_obj_t *l = label(parent, font, color, y);
    lv_obj_set_width(l, width);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    return l;
}

/* small capitals line: "LIVING ROOM", spaced */
static lv_obj_t *caps_label(lv_obj_t *parent, int y, int width)
{
    lv_obj_t *l = dots_label(parent, &jost_14, COLOR_MUTED, y, width);
    lv_obj_set_style_text_letter_space(l, 3, 0);
    return l;
}

/* lv_label_set_text() invalidates even when nothing changes; these are called periodically,
 * so an unchanged text must not cost a redraw (and the CPU wake-up that comes with it). */
static void set_text(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text) != 0) lv_label_set_text(label, text);
}

/* upper case for ASCII and Latin-1 ("Küche" -> "KÜCHE"); other letters stay as they are */
static void set_caps(lv_obj_t *label, const char *text)
{
    char buf[48];
    size_t i = 0;
    for (; text[i] && i + 1 < sizeof buf; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c >= 'a' && c <= 'z') c -= 32;
        else if (i > 0 && (unsigned char)text[i - 1] == 0xC3 && c >= 0xA0 && c <= 0xBE && c != 0xB7) c -= 32;
        buf[i] = (char)c;
    }
    while (i && ((unsigned char)buf[i - 1] & 0xC0) == 0xC0) i--;   /* no half character at a cut */
    buf[i] = 0;
    set_text(label, buf);
}

/* A style change always redraws: set colours only when they change. */
static void set_color(lv_obj_t *obj, lv_color_t c)
{
    if (!lv_color_eq(lv_obj_get_style_text_color(obj, LV_PART_MAIN), c)) lv_obj_set_style_text_color(obj, c, 0);
}

static lv_obj_t *container(lv_obj_t *parent)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_set_clickable(c, false);          /* touches go to the screen behind */
    lv_obj_set_scrollable(c, false);
    return c;
}

/* a number with its unit raised beside it: "21.5 °C" */
static lv_obj_t *number_row(lv_obj_t *parent, int y, lv_obj_t **num, lv_obj_t **unit)
{
    lv_obj_t *row = container(parent);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_column(row, 4, 0);
    lv_obj_align(row, LV_ALIGN_CENTER, 0, y);
    *num = lv_label_create(row);
    lv_obj_set_style_text_font(*num, &jost_light_84, 0);
    lv_obj_set_style_text_color(*num, COLOR_TEXT, 0);
    lv_obj_set_style_text_letter_space(*num, -2, 0);
    lv_label_set_text(*num, "");
    *unit = lv_label_create(row);
    lv_obj_set_style_text_font(*unit, &jost_light_26, 0);
    lv_obj_set_style_text_color(*unit, COLOR_MUTED, 0);
    lv_obj_set_style_pad_top(*unit, 22, 0);   /* cap height of the unit level with the digits */
    lv_label_set_text(*unit, "");
    return row;
}

static lv_obj_t *pill(lv_obj_t *parent, const char *text, int w, lv_color_t bg, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, w, 40);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, bg, 0);
    lv_obj_set_style_bg_color(b, COLOR_OFF, LV_STATE_PRESSED);
    lv_obj_set_style_shadow_width(b, 0, 0);      /* a shadow costs CPU on every redraw */
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &jost_16, 0);
    lv_obj_set_style_text_color(l, COLOR_TEXT, 0);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    return b;
}

static void pill_set_text(lv_obj_t *b, const char *text) { lv_label_set_text(lv_obj_get_child(b, 0), text); }

static lv_obj_t *screen_style(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_text_font(scr, &jost_16, 0);
    lv_obj_set_scrollable(scr, false);
    return scr;
}

static lv_obj_t *screen_new(void) { return screen_style(lv_obj_create(NULL)); }

/* back to home or the dial, whichever was showing; the screen we leave is deleted once its
 * event handling is over */
static void screen_close(lv_obj_t **scr)
{
    if (!*scr) return;
    if (lv_screen_active() == *scr) lv_screen_load(s_main_scr);
    lv_obj_delete_async(*scr);
    *scr = NULL;
}

/* ------------------------------------------------------------------ dial ----
 * Radial stripes on a 270-degree arc, open at the bottom. Two values, told apart by intensity:
 *   full accent  0 .. the actual value (what the device reports: ui_set_actual)
 *   dim accent   between the actual and the commanded value (the knob: ui_set_value)
 *   grey         the rest
 * One object draws all stripes. A change invalidates only the stripes whose colour changes, so
 * a knob step sends a few hundred pixels, not the whole ring (see preview/ for the budget). */
#define DIAL_TICKS    51                  /* one stripe per 2 % of the range             */
#define DIAL_R_OUT    168                 /* stripe ends, px from the centre (screen r = 180) */
#define DIAL_R_IN     146
#define DIAL_W        2                   /* stripe width, round caps                */
#define DIAL_START    135                 /* degrees, LVGL convention: 0 = 3 o'clock, clockwise */
#define DIAL_SPAN     270

enum { TICK_OFF, TICK_DIM, TICK_ON, TICK_FLASH, TICK_UNSET = 0xFF };

static lv_obj_t *s_dial, *s_d_room, *s_d_name, *s_d_value, *s_d_unit, *s_d_state;
static lv_point_t s_tick_in[DIAL_TICKS], s_tick_out[DIAL_TICKS];  /* relative to the dial */
static uint8_t s_tick_state[DIAL_TICKS];
static int s_steps = 1;                   /* range of the selected device: 0..s_steps */
static int s_cmd, s_act = -1;             /* step indexes; s_act -1 = unknown */
static bool s_flash;
static lv_timer_t *s_flash_timer;
static char s_actual_text[24], s_state_text[24], s_unit_text[12];

static int ticks_for(int v)               /* how many stripes a value fills */
{
    if (v <= 0 || s_steps <= 0) return 0;
    if (v >= s_steps) return DIAL_TICKS;
    return (v * DIAL_TICKS + s_steps / 2) / s_steps;
}

static void tick_area(int i, lv_area_t *a)  /* absolute coordinates, stroke included */
{
    lv_area_t c;
    lv_obj_get_coords(s_dial, &c);
    const int pad = DIAL_W / 2 + 2;
    a->x1 = c.x1 + LV_MIN(s_tick_in[i].x, s_tick_out[i].x) - pad;
    a->x2 = c.x1 + LV_MAX(s_tick_in[i].x, s_tick_out[i].x) + pad;
    a->y1 = c.y1 + LV_MIN(s_tick_in[i].y, s_tick_out[i].y) - pad;
    a->y2 = c.y1 + LV_MAX(s_tick_in[i].y, s_tick_out[i].y) + pad;
}

static void dial_update(void)
{
    int act = s_act < 0 ? s_cmd : s_act;      /* unknown: show the commanded value bright */
    int lo = ticks_for(LV_MIN(s_cmd, act)), hi = ticks_for(LV_MAX(s_cmd, act));
    int tip = ticks_for(s_cmd);               /* limit flash: the three stripes at the stop */
    int f0 = tip == 0 ? 0 : tip - 3, f1 = tip == 0 ? 2 : tip - 1;
    for (int i = 0; i < DIAL_TICKS; i++) {
        uint8_t st = s_flash && i >= f0 && i <= f1 ? TICK_FLASH
                   : i < lo ? TICK_ON : i < hi ? TICK_DIM : TICK_OFF;
        if (st == s_tick_state[i]) continue;
        s_tick_state[i] = st;
        lv_area_t a;
        tick_area(i, &a);
        lv_obj_invalidate_area(s_dial, &a);
    }
}

static void dial_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(s_dial, &c);
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.width = DIAL_W;
    d.round_start = d.round_end = 1;
    /* lv_draw_line() drops stripes outside the layer's clip area itself, so a partial
     * redraw only rasterises the stripes that changed. */
    for (int i = 0; i < DIAL_TICKS; i++) {
        switch (s_tick_state[i]) {
        case TICK_ON:    d.color = COLOR_ACCENT; break;
        case TICK_DIM:   d.color = COLOR_DIM;    break;
        case TICK_FLASH: d.color = COLOR_LIMIT;  break;
        default:         d.color = COLOR_OFF;    break;
        }
        d.p1.x = c.x1 + s_tick_in[i].x;  d.p1.y = c.y1 + s_tick_in[i].y;
        d.p2.x = c.x1 + s_tick_out[i].x; d.p2.y = c.y1 + s_tick_out[i].y;
        lv_draw_line(layer, &d);
    }
}

static void dial_create(lv_obj_t *parent)
{
    s_dial = lv_obj_create(parent);
    lv_obj_remove_style_all(s_dial);              /* no background: it draws only stripes */
    lv_obj_set_size(s_dial, 2 * DIAL_R_OUT + DIAL_W + 4, 2 * DIAL_R_OUT + DIAL_W + 4);
    lv_obj_center(s_dial);
    lv_obj_set_clickable(s_dial, false);
    lv_obj_set_scrollable(s_dial, false);
    const float cx = (2 * DIAL_R_OUT + DIAL_W + 4) / 2.0f;
    for (int i = 0; i < DIAL_TICKS; i++) {
        float a = (DIAL_START + (float)DIAL_SPAN * i / (DIAL_TICKS - 1)) * (float)M_PI / 180.0f;
        float co = cosf(a), si = sinf(a);
        s_tick_in[i]  = (lv_point_t){ (int32_t)lroundf(cx + DIAL_R_IN * co),  (int32_t)lroundf(cx + DIAL_R_IN * si) };
        s_tick_out[i] = (lv_point_t){ (int32_t)lroundf(cx + DIAL_R_OUT * co), (int32_t)lroundf(cx + DIAL_R_OUT * si) };
        s_tick_state[i] = TICK_OFF;
    }
    lv_obj_add_event_cb(s_dial, dial_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
}

static void flash_end_cb(lv_timer_t *t)
{
    s_flash = false;
    dial_update();
    s_flash_timer = NULL;               /* one-shot timer deletes itself (repeat count 1) */
}

/* the accent line: "now 21" while the device catches up, else its state word */
static void state_line_update(void)
{
    char buf[48];
    if (s_act >= 0 && s_act != s_cmd) {
        lv_snprintf(buf, sizeof buf, "now %s%s", s_actual_text, s_unit_text);
        set_text(s_d_state, buf);
    } else {
        set_text(s_d_state, s_state_text);
    }
}

void ui_set_target(const char *room, const char *name, const char *unit, int steps)
{
    set_caps(s_d_room, room);
    set_text(s_d_name, name);
    lv_strlcpy(s_unit_text, unit, sizeof s_unit_text);
    set_text(s_d_unit, unit);
    s_steps = steps > 0 ? steps : 1;
    s_flash = false;
    s_state_text[0] = 0;
    dial_update();
}

void ui_set_value(int index, const char *text)
{
    s_cmd = index;
    set_text(s_d_value, text);
    state_line_update();
    dial_update();
}

void ui_set_actual(int index, const char *text)
{
    s_act = index;
    lv_strlcpy(s_actual_text, text, sizeof s_actual_text);
    state_line_update();
    dial_update();
}

void ui_set_state(const char *text)
{
    lv_strlcpy(s_state_text, text, sizeof s_state_text);
    state_line_update();
}

void ui_flash_limit(void)
{
    s_flash = true;
    dial_update();
    if (s_flash_timer) {
        lv_timer_reset(s_flash_timer);
    } else {
        s_flash_timer = lv_timer_create(flash_end_cb, 180, NULL);
        lv_timer_set_repeat_count(s_flash_timer, 1);
    }
}

/* -------------------------------------------------------------- curtains ----
 * Like the dial, one object draws every stripe and a change invalidates only the stripes
 * whose colour changes. */
#define RING_TICKS    51
#define RING_SEL_NONE (-1)
#define PILLS_SHOWN   3
#define PILLS_Y       128                 /* in the rings' open gap, instead of the status line */

static lv_obj_t *s_covview, *s_rings, *s_c_room, *s_c_name, *s_c_big, *s_c_numrow, *s_c_value,
                *s_c_unit, *s_c_state, *s_c_legend_row, *s_c_legend[UI_RINGS], *s_c_pills,
                *s_c_pill[PILLS_SHOWN];
static lv_point_t s_r_in[UI_RINGS][RING_TICKS], s_r_out[UI_RINGS][RING_TICKS];
static uint8_t s_r_state[UI_RINGS][RING_TICKS];
static int s_r_count, s_r_sel = RING_SEL_NONE;
static int8_t s_r_act[UI_RINGS], s_r_goal[UI_RINGS];

/* stripe radii {outer, inner} by how many rings there are */
static const uint8_t RING_R[UI_RINGS][UI_RINGS][2] = {
    { { 168, 146 } },
    { { 168, 152 }, { 146, 130 } },
    { { 168, 154 }, { 149, 135 }, { 130, 116 } },
};

static int ring_ticks(int pos)            /* stripes lit for a position 0..100 */
{
    if (pos <= 0) return 0;
    if (pos >= 100) return RING_TICKS;
    return (pos * RING_TICKS + 50) / 100;
}

static lv_color_t ring_color(int k)
{
    if (s_r_sel == k) return COLOR_ACCENT;
    return lv_color_mix(COLOR_TEXT, lv_color_black(), s_r_sel == RING_SEL_NONE ? 190 : 80);
}

static void ring_tick_area(int k, int i, lv_area_t *a)
{
    lv_area_t c;
    lv_obj_get_coords(s_rings, &c);
    const int pad = DIAL_W / 2 + 2;
    a->x1 = c.x1 + LV_MIN(s_r_in[k][i].x, s_r_out[k][i].x) - pad;
    a->x2 = c.x1 + LV_MAX(s_r_in[k][i].x, s_r_out[k][i].x) + pad;
    a->y1 = c.y1 + LV_MIN(s_r_in[k][i].y, s_r_out[k][i].y) - pad;
    a->y2 = c.y1 + LV_MAX(s_r_in[k][i].y, s_r_out[k][i].y) + pad;
}

static void rings_update(void)
{
    for (int k = 0; k < s_r_count; k++) {
        int act = s_r_act[k] < 0 ? 0 : s_r_act[k];
        int goal = s_r_goal[k] < 0 ? act : s_r_goal[k];
        int lo = ring_ticks(LV_MIN(act, goal)), hi = ring_ticks(LV_MAX(act, goal));
        for (int i = 0; i < RING_TICKS; i++) {
            int from_end = RING_TICKS - 1 - i;    /* lit from the right end */
            uint8_t st = from_end < lo ? TICK_ON : from_end < hi ? TICK_DIM : TICK_OFF;
            if (st == s_r_state[k][i]) continue;
            s_r_state[k][i] = st;
            lv_area_t a;
            ring_tick_area(k, i, &a);
            lv_obj_invalidate_area(s_rings, &a);
        }
    }
}

static void rings_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(s_rings, &c);
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.width = DIAL_W;
    d.round_start = d.round_end = 1;
    for (int k = 0; k < s_r_count; k++) {
        lv_color_t on = ring_color(k);
        for (int i = 0; i < RING_TICKS; i++) {
            d.color = s_r_state[k][i] == TICK_ON ? on : s_r_state[k][i] == TICK_DIM ? COLOR_DIM : COLOR_OFF;
            d.p1.x = c.x1 + s_r_in[k][i].x;  d.p1.y = c.y1 + s_r_in[k][i].y;
            d.p2.x = c.x1 + s_r_out[k][i].x; d.p2.y = c.y1 + s_r_out[k][i].y;
            lv_draw_line(layer, &d);
        }
    }
}

static void rings_layout(int count)
{
    s_r_count = count;
    const float cx = (2 * DIAL_R_OUT + DIAL_W + 4) / 2.0f;
    for (int k = 0; k < count; k++) {
        int ro = RING_R[count - 1][k][0], ri = RING_R[count - 1][k][1];
        for (int i = 0; i < RING_TICKS; i++) {
            float a = (DIAL_START + (float)DIAL_SPAN * i / (RING_TICKS - 1)) * (float)M_PI / 180.0f;
            float co = cosf(a), si = sinf(a);
            s_r_in[k][i]  = (lv_point_t){ (int32_t)lroundf(cx + ri * co), (int32_t)lroundf(cx + ri * si) };
            s_r_out[k][i] = (lv_point_t){ (int32_t)lroundf(cx + ro * co), (int32_t)lroundf(cx + ro * si) };
            s_r_state[k][i] = TICK_UNSET;
        }
    }
}

/* the ring under a point, or -1: the middle, the open gap at the bottom */
static int ring_hit(const lv_point_t *p)
{
    lv_area_t c;
    lv_obj_get_coords(s_rings, &c);
    int dx = p->x - (c.x1 + c.x2) / 2, dy = p->y - (c.y1 + c.y2) / 2;
    int deg = ((int)lv_atan2(dy, dx) + 270) % 360;      /* 0 = bottom */
    if (s_r_count == 0 || deg < 45 || deg > 315) return -1;
    int r = (int)lroundf(sqrtf((float)(dx * dx + dy * dy)));
    if (r < RING_R[s_r_count - 1][s_r_count - 1][1] - 8) return -1;
    int best = 0, best_d = INT32_MAX;
    for (int k = 0; k < s_r_count; k++) {
        int mid = (RING_R[s_r_count - 1][k][0] + RING_R[s_r_count - 1][k][1]) / 2;
        int d = LV_ABS(r - mid);
        if (d < best_d) { best_d = d; best = k; }
    }
    return best;
}

static void covers_create(lv_obj_t *parent)
{
    s_covview = container(parent);
    lv_obj_set_size(s_covview, LV_PCT(100), LV_PCT(100));
    s_rings = container(s_covview);
    lv_obj_set_size(s_rings, 2 * DIAL_R_OUT + DIAL_W + 4, 2 * DIAL_R_OUT + DIAL_W + 4);
    lv_obj_center(s_rings);
    lv_obj_add_event_cb(s_rings, rings_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    memset(s_r_act, -1, sizeof s_r_act);
    memset(s_r_goal, -1, sizeof s_r_goal);

    s_c_room = caps_label(s_covview, -80, 140);
    s_c_name = dots_label(s_covview, &jost_20, COLOR_TEXT, -54, 180);
    s_c_big = dots_label(s_covview, &jost_light_44, COLOR_TEXT, -6, 200);
    s_c_numrow = number_row(s_covview, -8, &s_c_value, &s_c_unit);
    s_c_state = dots_label(s_covview, &jost_16, COLOR_ACCENT, 40, 180);

    s_c_legend_row = container(s_covview);
    lv_obj_set_size(s_c_legend_row, 162, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_c_legend_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_c_legend_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_c_legend_row, 6, 0);
    lv_obj_align(s_c_legend_row, LV_ALIGN_CENTER, 0, 68);
    for (int k = 0; k < UI_RINGS; k++) {
        s_c_legend[k] = lv_label_create(s_c_legend_row);
        lv_obj_set_style_text_font(s_c_legend[k], &jost_14, 0);
        lv_label_set_long_mode(s_c_legend[k], LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_height(s_c_legend[k], lv_font_get_line_height(&jost_14));   /* one line */
        lv_label_set_text(s_c_legend[k], "");
    }

    s_c_pills = container(s_covview);
    lv_obj_set_size(s_c_pills, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_c_pills, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(s_c_pills, 2, 0);
    lv_obj_align(s_c_pills, LV_ALIGN_CENTER, 0, PILLS_Y);
    for (int i = 0; i < PILLS_SHOWN; i++) {
        lv_obj_t *l = lv_label_create(s_c_pills);
        lv_obj_set_style_text_font(l, &jost_14, 0);
        lv_obj_set_style_text_letter_space(l, 1, 0);
        lv_obj_set_style_radius(l, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(l, COLOR_ACCENT, 0);
        lv_obj_set_style_pad_hor(l, 9, 0);
        lv_obj_set_style_pad_ver(l, 3, 0);
        lv_label_set_text(l, "");
        s_c_pill[i] = l;
    }
    lv_obj_set_hidden(s_covview, true);
}

void ui_covers_set(const char *room, const char *const *names, int rings, int sel)
{
    rings = LV_CLAMP(0, rings, UI_RINGS);
    if (rings != s_r_count) {
        rings_layout(rings);
        lv_obj_invalidate(s_rings);
    }
    if (sel != s_r_sel) {
        s_r_sel = sel;
        lv_obj_invalidate(s_rings);          /* the lit colour of every ring changes */
    }
    set_caps(s_c_room, room);
    int w = rings ? (162 - 6 * (rings - 1)) / rings : 0;
    for (int k = 0; k < UI_RINGS; k++) {
        bool shown = k < rings && rings > 1;
        lv_obj_set_hidden(s_c_legend[k], !shown);
        if (!shown) continue;
        lv_obj_set_width(s_c_legend[k], w);
        lv_obj_set_style_text_align(s_c_legend[k], LV_TEXT_ALIGN_CENTER, 0);
        set_text(s_c_legend[k], names[k]);
        set_color(s_c_legend[k], sel == k ? COLOR_ACCENT : sel == RING_SEL_NONE ? COLOR_MUTED : COLOR_FAINT);
    }
    rings_update();
}

void ui_covers_ring(int k, int actual, int goal)
{
    if (k < 0 || k >= UI_RINGS) return;
    s_r_act[k] = (int8_t)LV_CLAMP(-1, actual, 100);
    s_r_goal[k] = (int8_t)LV_CLAMP(-1, goal, 100);
    rings_update();
}

void ui_covers_text(const char *name, const char *big, const char *value, const char *state)
{
    set_text(s_c_name, name);
    lv_obj_set_hidden(s_c_big, !big[0]);
    lv_obj_set_hidden(s_c_numrow, big[0] != 0);
    set_text(s_c_big, big);
    set_text(s_c_value, value);
    set_text(s_c_unit, value[0] ? "%" : "");
    set_text(s_c_state, state);
    lv_obj_align(s_c_state, LV_ALIGN_CENTER, 0, big[0] ? 32 : 44);
}

void ui_covers_presets(const char *const *names, int count, int current)
{
    int start = count <= PILLS_SHOWN ? 0 : LV_CLAMP(0, current - 1, count - PILLS_SHOWN);
    for (int i = 0; i < PILLS_SHOWN; i++) {
        int k = start + i;
        lv_obj_t *l = s_c_pill[i];
        lv_obj_set_hidden(l, k >= count);
        if (k >= count) continue;
        set_caps(l, names[k]);
        bool on = k == current;
        set_color(l, on ? COLOR_ON_ACC : COLOR_FAINT);
        if (lv_obj_get_style_bg_opa(l, LV_PART_MAIN) != (on ? LV_OPA_COVER : LV_OPA_TRANSP))
            lv_obj_set_style_bg_opa(l, on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

/* ------------------------------------------------------------------ home ---- */
#define ROW_W     204
#define ROW_STEP  30

static lv_obj_t *s_h_room, *s_h_numrow, *s_h_value, *s_h_unit, *s_h_sub;
static lv_obj_t *s_h_row[UI_ROWS], *s_h_key[UI_ROWS], *s_h_val[UI_ROWS], *s_h_div[UI_ROWS - 1];
static int s_h_rows = -1;

/* Everything moves down by half a row for each row missing, so the block stays centred. */
static void home_layout(int rows)
{
    if (rows == s_h_rows) return;
    s_h_rows = rows;
    int dy = (UI_ROWS - rows) * ROW_STEP / 2;
    lv_obj_align(s_h_room, LV_ALIGN_CENTER, 0, -112 + dy);
    lv_obj_align(s_h_numrow, LV_ALIGN_CENTER, 0, -48 + dy);
    lv_obj_align(s_h_sub, LV_ALIGN_CENTER, 0, 4 + dy);
    for (int i = 0; i < UI_ROWS; i++) {
        lv_obj_align(s_h_row[i], LV_ALIGN_CENTER, 0, 40 + i * ROW_STEP + dy);
        lv_obj_set_hidden(s_h_row[i], i >= rows);
    }
    for (int i = 0; i < UI_ROWS - 1; i++) {
        lv_obj_align(s_h_div[i], LV_ALIGN_CENTER, 0, 40 + i * ROW_STEP + ROW_STEP / 2 + dy);
        lv_obj_set_hidden(s_h_div[i], i + 1 >= rows);
    }
}

static void home_create(lv_obj_t *parent)
{
    s_home = container(parent);
    lv_obj_set_size(s_home, LV_PCT(100), LV_PCT(100));
    s_h_room = caps_label(s_home, -112, 240);
    s_h_numrow = number_row(s_home, -48, &s_h_value, &s_h_unit);
    s_h_sub = label(s_home, &jost_16, COLOR_ACCENT, 4);
    for (int i = 0; i < UI_ROWS; i++) {
        lv_obj_t *row = container(s_home);
        lv_obj_set_size(row, ROW_W, 24);
        s_h_key[i] = dots_label(row, &jost_16, COLOR_MUTED, 0, ROW_W / 2 - 4);
        lv_obj_set_style_text_align(s_h_key[i], LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_align(s_h_key[i], LV_ALIGN_LEFT_MID, 0, 0);
        s_h_val[i] = dots_label(row, &jost_16, COLOR_TEXT, 0, ROW_W / 2 + 20);
        lv_obj_set_style_text_align(s_h_val[i], LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(s_h_val[i], LV_ALIGN_RIGHT_MID, 0, 0);
        s_h_row[i] = row;
    }
    for (int i = 0; i < UI_ROWS - 1; i++) {
        lv_obj_t *d = container(s_home);
        lv_obj_set_size(d, ROW_W, 1);
        lv_obj_set_style_bg_color(d, COLOR_LINE, 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        s_h_div[i] = d;
    }
    home_layout(0);
}

void ui_set_room(const ui_room_t *r)
{
    set_caps(s_h_room, r->room);
    set_text(s_h_value, r->value);
    set_text(s_h_unit, r->unit);
    set_text(s_h_sub, r->sub);
    int rows = r->rows < 0 ? 0 : r->rows > UI_ROWS ? UI_ROWS : r->rows;
    for (int i = 0; i < rows; i++) {
        set_text(s_h_key[i], r->row[i].key);
        set_text(s_h_val[i], r->row[i].val);
    }
    home_layout(rows);
}

static void info_update(void);

static void show_view(lv_obj_t *v)
{
    lv_obj_set_hidden(s_home, v != s_home);
    lv_obj_set_hidden(s_dialview, v != s_dialview);
    lv_obj_set_hidden(s_covview, v != s_covview);
    info_update();
}

void ui_show_home(void) { show_view(s_home); }
void ui_show_dial(void) { show_view(s_dialview); }
void ui_show_covers(void) { show_view(s_covview); }

/* ------------------------------------------------------------ radial menu ----
 * Opened by a long press anywhere on home or the dial. While the same finger stays down, the
 * segment under it lights up and the middle shows what it is; lifting picks it. Settings is
 * always at the bottom, the devices follow it clockwise. One object draws the ring; a hover
 * change redraws the two segments involved. */
#define MENU_R_OUT   172
#define MENU_R_IN    94
#define MENU_R_HIT   64                   /* nearer the middle than this: nothing */
#define MENU_GAP     3                    /* degrees between segments */

static lv_obj_t *s_menu, *s_menu_ring, *s_m_title, *s_m_value, *s_m_state;
static lv_obj_t *s_m_icon[UI_MENU_MAX], *s_m_label[UI_MENU_MAX];
static ui_menu_item_t s_m_items[UI_MENU_MAX];  /* [0] = Settings, then the devices */
static int s_m_count, s_m_hover = -1;
static char s_m_room[28];

static float deg360(float d) { return d >= 360.0f ? d - 360.0f : d < 0 ? d + 360.0f : d; }  /* |d| < 720 */
static float seg_center_deg(int k) { return 90.0f + 360.0f * (float)k / (float)s_m_count; }

static void seg_area(int k, lv_area_t *a)   /* bounding box of segment k, absolute */
{
    lv_area_t c;
    lv_obj_get_coords(s_menu_ring, &c);
    int cx = (c.x1 + c.x2) / 2, cy = (c.y1 + c.y2) / 2;
    float half = 180.0f / (float)s_m_count;
    a->x1 = a->y1 = INT16_MAX;
    a->x2 = a->y2 = INT16_MIN;
    for (int s = 0; s <= 8; s++) {        /* sample the outline */
        float deg = seg_center_deg(k) - half + 2.0f * half * (float)s / 8.0f;
        float co = cosf(deg * (float)M_PI / 180.0f), si = sinf(deg * (float)M_PI / 180.0f);
        for (int r = MENU_R_IN; r <= MENU_R_OUT; r += MENU_R_OUT - MENU_R_IN) {
            int x = cx + (int)lroundf(r * co), y = cy + (int)lroundf(r * si);
            a->x1 = LV_MIN(a->x1, x - 2); a->x2 = LV_MAX(a->x2, x + 2);
            a->y1 = LV_MIN(a->y1, y - 2); a->y2 = LV_MAX(a->y2, y + 2);
        }
    }
}

static void ring_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(s_menu_ring, &c);
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.center.x = (c.x1 + c.x2) / 2;
    d.center.y = (c.y1 + c.y2) / 2;
    d.radius = MENU_R_OUT;
    d.width = MENU_R_OUT - MENU_R_IN;
    float half = 180.0f / (float)s_m_count;
    for (int k = 0; k < s_m_count; k++) {
        float mid = seg_center_deg(k);
        /* lv_draw_arc() wraps through 0 when the start is past the end */
        d.start_angle = (lv_value_precise_t)deg360(mid - half + MENU_GAP / 2.0f);
        d.end_angle = (lv_value_precise_t)deg360(mid + half - MENU_GAP / 2.0f);
        d.color = k == s_m_hover ? COLOR_ACCENT : COLOR_SEG;
        lv_draw_arc(layer, &d);
    }
}

static void menu_center_update(void)
{
    if (s_m_hover < 0) {
        set_caps(s_m_title, s_m_room);
        lv_obj_align(s_m_title, LV_ALIGN_CENTER, 0, 0);
        set_text(s_m_value, "");
        set_text(s_m_state, "");
        return;
    }
    const ui_menu_item_t *it = &s_m_items[s_m_hover];
    set_caps(s_m_title, it->label);
    char v[24];
    lv_snprintf(v, sizeof v, "%s%s", it->value, it->value[0] ? it->unit : "");
    set_text(s_m_value, v);
    set_text(s_m_state, it->state);
    lv_obj_align(s_m_title, LV_ALIGN_CENTER, 0, v[0] ? -36 : 0);
}

/* segment k lit (under the finger) or not: its ring area, icon and label */
static void menu_item_style(int k, bool lit)
{
    lv_area_t a;
    seg_area(k, &a);
    lv_obj_invalidate_area(s_menu_ring, &a);
    lv_obj_set_style_text_color(s_m_icon[k], lit ? COLOR_ON_ACC : COLOR_TEXT, 0);
    lv_obj_set_style_text_color(s_m_label[k], lit ? COLOR_ON_ACC : k == 0 ? COLOR_MUTED : COLOR_TEXT, 0);
    lv_obj_set_style_text_font(s_m_label[k], lit ? &jost_medium_14 : &jost_14, 0);
}

static void menu_hover(int k)
{
    if (k == s_m_hover) return;
    int old = s_m_hover;
    s_m_hover = k;                       /* before the redraws: ring_draw_cb reads it */
    if (old >= 0) menu_item_style(old, false);
    if (k >= 0) {
        menu_item_style(k, true);
        if (s_cb && s_cb->on_menu_hover) s_cb->on_menu_hover(s_m_items[k].id);
    }
    menu_center_update();
}

static int menu_hit(const lv_point_t *p)
{
    lv_area_t c;
    lv_obj_get_coords(s_menu_ring, &c);
    int dx = p->x - (c.x1 + c.x2) / 2, dy = p->y - (c.y1 + c.y2) / 2;
    if (dx * dx + dy * dy < MENU_R_HIT * MENU_R_HIT) return -1;
    int deg = ((int)lv_atan2(dy, dx) + 270) % 360;      /* 0 = bottom, clockwise, like the segments */
    return (deg * s_m_count + 180) / 360 % s_m_count;   /* nearest segment centre */
}

static const char *icon_text(uint8_t icon)
{
    switch (icon) {
    case UI_ICON_LIGHT:    return ICON_LIGHT;
    case UI_ICON_COVER:    return ICON_BLINDS;
    case UI_ICON_FAN:      return ICON_FAN;
    case UI_ICON_MEDIA:    return ICON_SPEAKER;
    case UI_ICON_CLIMATE:  return ICON_THERMO;
    case UI_ICON_NUMBER:   return ICON_TUNE;
    case UI_ICON_SETTINGS: return ICON_SETTINGS;
    default:               return ICON_HOME;
    }
}

static void menu_close(void)
{
    if (!s_menu) return;
    lv_obj_delete(s_menu);
    s_menu = NULL;
    s_m_hover = -1;
    lv_obj_set_hidden(s_body, false);
}

void ui_menu_show(const char *room, const ui_menu_item_t *items, int count)
{
    menu_close();
    if (count > UI_MENU_MAX - 1) count = UI_MENU_MAX - 1;
    s_m_items[0] = (ui_menu_item_t){ .id = UI_MENU_SETTINGS, .icon = UI_ICON_SETTINGS, .label = "Settings" };
    for (int i = 0; i < count; i++) s_m_items[i + 1] = items[i];
    s_m_count = count + 1;
    lv_strlcpy(s_m_room, room, sizeof s_m_room);

    /* On the top layer, opaque: covers home or the dial and the status line. The finger
     * stays on the screen object underneath, which keeps getting the PRESSING events. */
    s_menu = container(lv_layer_top());
    lv_obj_set_size(s_menu, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_menu, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_menu, LV_OPA_COVER, 0);
    lv_obj_set_hidden(s_body, true);

    s_menu_ring = container(s_menu);
    lv_obj_set_size(s_menu_ring, 2 * MENU_R_OUT + 4, 2 * MENU_R_OUT + 4);
    lv_obj_center(s_menu_ring);
    lv_obj_add_event_cb(s_menu_ring, ring_draw_cb, LV_EVENT_DRAW_MAIN, NULL);

    const int r_mid = (MENU_R_OUT + MENU_R_IN) / 2;
    for (int k = 0; k < s_m_count; k++) {
        float rad = seg_center_deg(k) * (float)M_PI / 180.0f;
        int x = (int)lroundf(r_mid * cosf(rad)), y = (int)lroundf(r_mid * sinf(rad));
        s_m_icon[k] = label(s_menu, &icons_26, COLOR_TEXT, y - 10);
        lv_obj_set_x(s_m_icon[k], x);
        lv_label_set_text(s_m_icon[k], icon_text(s_m_items[k].icon));
        s_m_label[k] = dots_label(s_menu, &jost_14, COLOR_TEXT, y + 16, 84);
        lv_obj_set_x(s_m_label[k], x);
        lv_label_set_text(s_m_label[k], s_m_items[k].label);
        menu_item_style(k, false);
    }
    s_m_title = caps_label(s_menu, 0, 140);
    s_m_value = label(s_menu, &jost_light_44, COLOR_ACCENT, 2);
    s_m_state = dots_label(s_menu, &jost_14, COLOR_MUTED, 38, 140);
    s_m_hover = -1;
    menu_center_update();
}

static void menu_release(void)
{
    int k = s_m_hover;
    ui_menu_item_t it = k >= 0 ? s_m_items[k] : (ui_menu_item_t){ .id = -1 };
    menu_close();
    if (k < 0) return;
    if (it.id == UI_MENU_SETTINGS) ui_open_settings();
    else if (s_cb && s_cb->on_menu_pick) s_cb->on_menu_pick(it.id);
}

/* ------------------------------------------------------------ status line ----
 * Bottom centre, in the dial's open gap: Bluetooth and battery. A status text replaces it
 * for a few seconds. On the main screen above home and the dial; the menu covers it. */
#define STATUS_Y      140
#define STATUS_SHOW_MS 4000

static lv_obj_t *s_info, *s_link, *s_batt_icon, *s_batt, *s_status, *s_fps;
static lv_timer_t *s_status_timer;

/* The curtains' presets take the status line's place; a status text covers both. */
static void info_update(void)
{
    bool status = lv_label_get_text(s_status)[0] != 0;
    lv_obj_set_hidden(s_info, status || !lv_obj_is_hidden(s_covview));
    lv_obj_set_hidden(s_c_pills, status);
}

static void status_end_cb(lv_timer_t *t)
{
    s_status_timer = NULL;
    set_text(s_status, "");
    info_update();
}

void ui_set_status(const char *text)
{
    set_text(s_status, text);
    info_update();
    if (s_status_timer) { lv_timer_delete(s_status_timer); s_status_timer = NULL; }
    if (!text[0]) return;
    s_status_timer = lv_timer_create(status_end_cb, STATUS_SHOW_MS, NULL);
    lv_timer_set_repeat_count(s_status_timer, 1);
}

void ui_set_fps(const char *text) { set_text(s_fps, s_stress ? text : ""); }

void ui_set_link(ui_link_t state)
{
    lv_obj_set_hidden(s_link, state == UI_LINK_NONE);
    set_color(s_link, state == UI_LINK_UP ? COLOR_ACCENT : COLOR_FAINT);
    set_color(s_d_name, state == UI_LINK_DOWN ? COLOR_MUTED : COLOR_TEXT);
}

void ui_set_battery(int soc, bool usb, bool charging)
{
    if (soc < 0) {
        lv_obj_set_hidden(s_batt_icon, true);
        set_text(s_batt, "");
        return;
    }
    lv_obj_set_hidden(s_batt_icon, false);
    set_text(s_batt_icon, usb ? (charging ? ICON_CHARGING : ICON_BOLT) : ICON_BATTERY);
    set_color(s_batt_icon, !usb && soc <= 10 ? COLOR_LIMIT : COLOR_MUTED);
    char txt[8];
    lv_snprintf(txt, sizeof txt, "%d%%", soc > 100 ? 100 : soc);
    set_text(s_batt, txt);
}

static void status_create(lv_obj_t *top)
{
    s_info = container(top);
    lv_obj_set_size(s_info, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(s_info, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_info, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_info, 3, 0);
    lv_obj_align(s_info, LV_ALIGN_CENTER, 0, STATUS_Y);
    s_link = lv_label_create(s_info);
    lv_obj_set_style_text_font(s_link, &icons_16, 0);
    lv_obj_set_style_pad_right(s_link, 6, 0);
    lv_label_set_text(s_link, ICON_BT);
    lv_obj_set_hidden(s_link, true);
    s_batt_icon = lv_label_create(s_info);
    lv_obj_set_style_text_font(s_batt_icon, &icons_16, 0);
    lv_obj_set_style_text_color(s_batt_icon, COLOR_MUTED, 0);
    lv_label_set_text(s_batt_icon, ICON_BATTERY);
    lv_obj_set_hidden(s_batt_icon, true);
    s_batt = lv_label_create(s_info);
    lv_obj_set_style_text_font(s_batt, &jost_14, 0);
    lv_obj_set_style_text_color(s_batt, COLOR_MUTED, 0);
    lv_label_set_text(s_batt, "");

    s_status = dots_label(top, &jost_14, COLOR_MUTED, STATUS_Y, 190);
    s_fps = label(top, &jost_14, COLOR_MUTED, -150);
}

/* ------------------------------------------------------------ main screen ---- */
static void tap_cb(lv_event_t *e)
{
    if (s_menu || !s_cb) return;
    if (!lv_obj_is_hidden(s_covview) && s_cb->on_ring) {
        lv_point_t p;
        lv_indev_get_point(lv_indev_active(), &p);
        int k = ring_hit(&p);
        if (k >= 0) { s_cb->on_ring(k); return; }
    }
    if (s_cb->on_tap) s_cb->on_tap();
}

static void press_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_LONG_PRESSED) {
        if (!s_menu && s_cb && s_cb->on_menu) s_cb->on_menu();
        return;
    }
    if (!s_menu) return;
    if (code == LV_EVENT_PRESSING) {
        lv_point_t p;
        lv_indev_get_point(lv_indev_active(), &p);
        menu_hover(menu_hit(&p));
    } else if (code == LV_EVENT_RELEASED) {
        menu_release();
    } else if (code == LV_EVENT_PRESS_LOST) {
        menu_close();
    }
}

/* Stress test: repaint the whole screen every frame (worst case for the display path). */
static void stress_exec(void *obj, int32_t v)
{
    lv_obj_set_style_bg_color((lv_obj_t *)obj, lv_color_hsv_to_rgb((uint16_t)v, 70, 35), 0);
}

static void stress_toggle(void)
{
    s_stress = !s_stress;
    if (s_stress) {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_main_scr);
        lv_anim_set_exec_cb(&a, stress_exec);
        lv_anim_set_values(&a, 0, 359);
        lv_anim_set_duration(&a, 3000);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_start(&a);
        ui_set_status("stress test: full-screen redraw");
    } else {
        lv_anim_delete(s_main_scr, stress_exec);
        lv_obj_set_style_bg_color(s_main_scr, lv_color_black(), 0);
        set_text(s_fps, "");
        ui_set_status("stress test off");
    }
}

bool ui_stress_running(void) { return s_stress; }

ui_view_t ui_view(void)
{
    if (lv_screen_active() != s_main_scr) return UI_VIEW_OTHER;
    if (s_menu) return UI_VIEW_MENU;
    if (!lv_obj_is_hidden(s_dialview)) return UI_VIEW_DIAL;
    return lv_obj_is_hidden(s_covview) ? UI_VIEW_HOME : UI_VIEW_COVERS;
}

void ui_wake(void)
{
    menu_close();
    screen_close(&s_set_scr);
    ui_show_home();
}

void ui_create(const ui_cb_t *cb)
{
    s_cb = cb;
    s_main_scr = screen_style(lv_screen_active());
    lv_obj_t *scr = s_main_scr;

    /* everything but the menu, so the menu can hide it: LVGL draws what is under the top
     * layer even when an opaque object there covers it */
    s_body = container(scr);
    lv_obj_set_size(s_body, LV_PCT(100), LV_PCT(100));
    home_create(s_body);

    s_dialview = container(s_body);
    lv_obj_set_size(s_dialview, LV_PCT(100), LV_PCT(100));
    dial_create(s_dialview);
    s_d_room = caps_label(s_dialview, -92, 200);
    s_d_name = dots_label(s_dialview, &jost_20, COLOR_TEXT, -64, 230);
    number_row(s_dialview, -2, &s_d_value, &s_d_unit);
    s_d_state = dots_label(s_dialview, &jost_16, COLOR_ACCENT, 58, 220);
    lv_obj_set_hidden(s_dialview, true);
    covers_create(s_body);

    status_create(s_body);

    /* Tap: home <-> device; long press: the menu, which follows the same finger. */
    lv_obj_set_clickable(scr, true);
    lv_obj_add_event_cb(scr, tap_cb, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(scr, press_cb, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_add_event_cb(scr, press_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(scr, press_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(scr, press_cb, LV_EVENT_PRESS_LOST, NULL);
    dial_update();
}

/* --------------------------------------------------------------- settings ---- */
static lv_obj_t *s_set_haptics;

static void set_close(void) { screen_close(&s_set_scr); }
static void set_back_cb(lv_event_t *e) { set_close(); }
static void set_net_cb(lv_event_t *e) { set_close(); ui_open_network(false); }
static void set_usb_cb(lv_event_t *e) { set_close(); ui_open_usb_drive(); }
static void set_stress_cb(lv_event_t *e) { set_close(); stress_toggle(); }

static void set_haptics_cb(lv_event_t *e)
{
    bool on = s_cb && s_cb->toggle_haptics ? s_cb->toggle_haptics() : false;
    pill_set_text(s_set_haptics, on ? "Haptics on" : "Haptics off");
}

void ui_open_settings(void)
{
    if (s_set_scr) return;
    s_set_scr = screen_new();
    lv_obj_t *title = caps_label(s_set_scr, -128, 200);
    lv_label_set_text(title, "SETTINGS");
    static const struct { const char *text; lv_event_cb_t cb; bool outline; } items[] = {
        { "Wi-Fi & setup", set_net_cb,     false },
        { "USB drive",     set_usb_cb,     false },
        { "Haptics",       set_haptics_cb, false },
        { "Stress test",   set_stress_cb,  false },
        { "Back",          set_back_cb,    true },
    };
    for (size_t i = 0; i < sizeof items / sizeof items[0]; i++) {
        lv_obj_t *b = pill(s_set_scr, items[i].text, 200, items[i].outline ? lv_color_black() : COLOR_BUTTON, items[i].cb);
        if (items[i].outline) {
            lv_obj_set_style_border_color(b, COLOR_OFF, 0);
            lv_obj_set_style_border_width(b, 1, 0);
            lv_obj_set_style_text_color(lv_obj_get_child(b, 0), COLOR_MUTED, 0);
        }
        lv_obj_align(b, LV_ALIGN_CENTER, 0, -88 + (int)i * 48);
        if (items[i].cb == set_haptics_cb) s_set_haptics = b;
    }
    bool on = s_cb && s_cb->haptics_on ? s_cb->haptics_on() : false;
    pill_set_text(s_set_haptics, on ? "Haptics on" : "Haptics off");
    lv_screen_load(s_set_scr);
}

/* ---------------------------------------------------------- Wi-Fi & setup ----
 * Shows what netcfg is doing, with a QR code for the phone: first the knob's access point
 * (WIFI:...), then the page address. Polls netcfg_get() every 250 ms. */
static lv_obj_t *s_net_scr, *s_net_qr, *s_net_text, *s_net_done, *s_net_new;
static lv_timer_t *s_net_timer;
static uint32_t s_net_gen;
static bool s_net_welcome, s_net_seen_on;

static void net_close(void)
{
    if (s_net_timer) { lv_timer_delete(s_net_timer); s_net_timer = NULL; }
    screen_close(&s_net_scr);
    if (s_net_welcome && s_cb && s_cb->on_welcome_done) s_cb->on_welcome_done();
    s_net_welcome = false;
}

static void net_show_qr(const char *data, int y_text)
{
    if (data) {
        lv_qrcode_update(s_net_qr, data, (uint32_t)strlen(data));
        lv_obj_set_hidden(s_net_qr, false);
    } else {
        lv_obj_set_hidden(s_net_qr, true);
    }
    lv_obj_align(s_net_text, LV_ALIGN_CENTER, 0, data ? 64 : y_text);
}

/* escape ; , : \ " for the WIFI: QR format */
static void wifi_escape(char *out, size_t n, const char *in)
{
    size_t o = 0;
    for (; *in && o + 2 < n; in++) {
        if (strchr(";,:\\\"", *in)) out[o++] = '\\';
        out[o++] = *in;
    }
    out[o] = 0;
}

static void net_refresh(lv_timer_t *t)
{
    net_info_t ni;
    netcfg_get(&ni);
    if (ni.state != NET_OFF) s_net_seen_on = true;
    if (ni.state == NET_OFF && s_net_seen_on) { net_close(); return; }   /* timed out */
    if (ni.gen == s_net_gen && t) return;
    s_net_gen = ni.gen;

    char qr[128], a[72], b[40];
    bool can_new = ni.state == NET_READY || ni.state == NET_FAILED;
    lv_obj_set_hidden(s_net_new, !can_new);
    lv_obj_align(s_net_done, LV_ALIGN_CENTER, can_new ? -58 : 0, 112);
    switch (ni.state) {
    case NET_SETUP:
        wifi_escape(a, sizeof a, ni.ap_ssid);
        wifi_escape(b, sizeof b, ni.ap_pass);
        lv_snprintf(qr, sizeof qr, "WIFI:T:WPA;S:%s;P:%s;;", a, b);
        net_show_qr(qr, 0);
        lv_label_set_text_fmt(s_net_text, "Scan to join %s\npassword %s", ni.ap_ssid, ni.ap_pass);
        break;
    case NET_SETUP_JOINED:
        net_show_qr(ni.url, 0);
        lv_label_set_text(s_net_text, "Joined. Scan this, or open\nhttp://192.168.4.1");
        break;
    case NET_CONNECTING:
        net_show_qr(NULL, -10);
        lv_label_set_text_fmt(s_net_text, "Connecting to\n%s ...", ni.ssid);
        break;
    case NET_READY: {
        net_show_qr(ni.url, 0);
        const char *host = strstr(ni.url, "//");
        lv_snprintf(a, sizeof a, "%s", host ? host + 2 : ni.url);
        char *q = strchr(a, '/');
        if (q) *q = 0;
        lv_label_set_text_fmt(s_net_text, "Scan to configure\n%s", a);
        break;
    }
    case NET_FAILED:
        net_show_qr(NULL, -10);
        lv_label_set_text_fmt(s_net_text, "Could not join\n%s.", ni.ssid);
        break;
    default:
        net_show_qr(NULL, -10);
        lv_label_set_text(s_net_text, "Starting Wi-Fi ...");
        break;
    }
}

static void net_done_cb(lv_event_t *e) { netcfg_stop(); net_close(); }

static void net_new_cb(lv_event_t *e)
{
    netcfg_start(true);
    net_refresh(NULL);
}

void ui_open_network(bool welcome)
{
    if (s_net_scr) return;
    s_net_welcome = welcome;
    s_net_seen_on = false;
    s_net_scr = screen_new();
    lv_obj_t *title = caps_label(s_net_scr, -132, 200);
    lv_label_set_text(title, welcome ? "WELCOME" : "WI-FI & SETUP");

    s_net_qr = lv_qrcode_create(s_net_scr);
    lv_qrcode_set_size(s_net_qr, 136);
    lv_qrcode_set_dark_color(s_net_qr, lv_color_black());
    lv_qrcode_set_light_color(s_net_qr, lv_color_white());
    lv_qrcode_set_quiet_zone(s_net_qr, true);
    lv_obj_align(s_net_qr, LV_ALIGN_CENTER, 0, -36);

    s_net_text = label(s_net_scr, &jost_16, COLOR_TEXT, 64);
    s_net_done = pill(s_net_scr, welcome ? "Skip" : "Done", 104, COLOR_BUTTON, net_done_cb);
    s_net_new = pill(s_net_scr, "New Wi-Fi", 104, COLOR_BUTTON, net_new_cb);
    lv_obj_align(s_net_new, LV_ALIGN_CENTER, 58, 112);

    netcfg_start(welcome || !netcfg_has_wifi());
    s_net_gen = UINT32_MAX;
    net_refresh(NULL);
    s_net_timer = lv_timer_create(net_refresh, 250, NULL);
    lv_screen_load(s_net_scr);
}

/* ------------------------------------------------------- USB drive screen ---- */
static lv_obj_t *s_usb_scr, *s_usb_text;
static lv_timer_t *s_usb_timer;
static int s_usb_shown = -1;
static bool s_usb_confirm;

static const char *usb_text(usbdisk_state_t st)
{
    switch (st) {
    case USBDISK_STARTING:  return "Switching the SD card\nto USB...";
    case USBDISK_WAITING:   return "Connect the knob to a\ncomputer with USB-C.\n\nNo drive showing?\nFlip the plug.";
    case USBDISK_CONNECTED: return "The SD card is on\nyour computer.\n\nEject it there first.";
    case USBDISK_EJECTED:   return "Ejected.\n\nDone restarts the knob.";
    case USBDISK_FINISHING: return "Restarting...";
    case USBDISK_FAILED:    return "USB drive mode\ndid not start.";
    default:                return "";
    }
}

static void usb_refresh(lv_timer_t *t)
{
    usbdisk_state_t st = usbdisk_state();
    if (st == USBDISK_OFF) {              /* the device restarts instead; the web preview gets here */
        lv_timer_delete(s_usb_timer);
        s_usb_timer = NULL;
        screen_close(&s_usb_scr);
        return;
    }
    if ((int)st == s_usb_shown) return;
    s_usb_shown = (int)st;
    s_usb_confirm = false;
    lv_label_set_text(s_usb_text, usb_text(st));
}

static void usb_done_cb(lv_event_t *e)
{
    if (usbdisk_state() == USBDISK_CONNECTED && !s_usb_confirm) {
        s_usb_confirm = true;             /* the computer may still be writing */
        lv_label_set_text(s_usb_text, "Not ejected yet:\nfiles being copied\nmay be lost.");
        return;
    }
    usbdisk_finish();
    lv_label_set_text(s_usb_text, usb_text(USBDISK_FINISHING));
}

bool ui_open_usb_drive(void)
{
    if (s_usb_scr) return true;
    switch (usbdisk_start()) {
    case ESP_OK: break;
    case ESP_ERR_NOT_FOUND:     ui_set_status("USB drive: no SD card"); return false;
    case ESP_ERR_NOT_SUPPORTED: ui_set_status("USB drive is off (BOARD_USB_DISK)"); return false;
    default:                    ui_set_status("USB drive: busy"); return false;
    }
    s_usb_scr = screen_new();

    lv_obj_t *icon = label(s_usb_scr, &icons_56, COLOR_ACCENT, -112);
    lv_label_set_text(icon, ICON_USB);
    lv_obj_t *title = caps_label(s_usb_scr, -72, 200);
    lv_label_set_text(title, "USB DRIVE");
    s_usb_text = label(s_usb_scr, &jost_16, COLOR_TEXT, 8);

    lv_obj_t *btn = pill(s_usb_scr, "Done", 120, COLOR_ACCENT, usb_done_cb);
    lv_obj_set_style_text_color(lv_obj_get_child(btn, 0), COLOR_ON_ACC, 0);
    lv_obj_set_height(btn, 44);
    lv_obj_align(btn, LV_ALIGN_CENTER, 0, 112);

    s_usb_shown = -1;
    usb_refresh(NULL);
    s_usb_timer = lv_timer_create(usb_refresh, 200, NULL);
    lv_screen_load(s_usb_scr);
    return true;
}
