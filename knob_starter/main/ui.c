#include "ui.h"
#include <stddef.h>
#include <string.h>
#include <math.h>
#include "lvgl.h"
#include "palette.h"
#include "usbdisk.h"
#include "netcfg.h"
#include "settings.h"

/* fonts/: Jost (SIL Open Font License) and Material Symbols Rounded (Apache 2.0), converted
 * with lv_font_conv; see fonts/README.md */
LV_FONT_DECLARE(jost_14)
LV_FONT_DECLARE(jost_16)
LV_FONT_DECLARE(jost_20)
LV_FONT_DECLARE(jost_medium_14)
LV_FONT_DECLARE(jost_light_26)
LV_FONT_DECLARE(jost_light_44)
LV_FONT_DECLARE(jost_light_84)
LV_FONT_DECLARE(jost_light_64)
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
#define ICON_SOLAR      "\xEE\xB0\x8F"   /* U+EC0F solar_power */
#define ICON_METER      "\xEE\xB0\x9B"   /* U+EC1B electric_meter */
#define ICON_BATTERY_V  ICON_BATTERY      /* U+E1A4, also in icons_26 */
#define ICON_RADAR      "\xEF\x81\x8E"   /* U+F04E radar */
#define ICON_CAR        "\xEE\xAC\x9C"   /* U+EB1C electric_car */
#define ICON_LOCK       "\xEE\xA2\x97"   /* U+E897 lock (icons_56) */
#define ICON_LOCK_OPEN  "\xEE\xA2\x98"   /* U+E898 lock_open (icons_56) */
#define ICON_BELL_ON    "\xEE\x9F\xB7"   /* U+E7F7 notifications_active */
#define ICON_BELL_OFF   "\xEE\x9F\xB6"   /* U+E7F6 notifications_off */
#define ICON_THERMO_S   "\xEE\x87\xBF"   /* U+E1FF device_thermostat (icons_16) */
#define ICON_EYE        "\xEE\xA3\xB4"   /* U+E8F4 visibility (icons_16) */
#define ICON_WARNING    "\xEE\x80\x82"   /* U+E002 warning (icons_16) */
#define ICON_EV_STATION "\xEE\x95\xAD"   /* U+E56D ev_station (icons_16) */

/* Palette (palette.h): the housing is bright red, so the screen stays black with warm whites
 * and greys and a single accent, chosen in Settings > Display. Read when a screen is built. */
#define COLOR_ACCENT  lv_color_hex(pal()->accent)
#define COLOR_ON_ACC  lv_color_hex(pal()->on_acc)     /* text on the accent */
#define COLOR_TEXT    lv_color_hex(pal()->text)
#define COLOR_MUTED   lv_color_hex(pal()->muted)
#define COLOR_FAINT   lv_color_hex(pal()->faint)
#define COLOR_LINE    lv_color_hex(pal()->line)       /* dividers */
#define COLOR_OFF     lv_color_hex(pal()->off)        /* unlit stripes */
#define COLOR_SEG     lv_color_hex(pal()->seg)        /* menu segments, buttons */
#define COLOR_BUTTON  lv_color_hex(pal()->button)
#define COLOR_LIMIT   lv_color_hex(pal()->limit)
#define COLOR_INTENSE lv_color_hex(pal()->intense)    /* the accent at full saturation */
#define COLOR_DIM     lv_color_mix(COLOR_ACCENT, lv_color_black(), 90)   /* ~35 % intensity */

static const ui_cb_t *s_cb;
static lv_obj_t *s_main_scr, *s_body, *s_home, *s_dialview, *s_enview, *s_carview;
static bool s_stress;
static bool s_dbg_fps;                   /* Debug > FPS counter */
static lv_obj_t *s_set_scr;              /* settings screen, if open */
static lv_obj_t *s_disp_scr;             /* display screen, if open */
static lv_obj_t *s_feel_scr;             /* Knob feel: one value, if open */
static lv_obj_t *s_play_scr;             /* Knob feel > Try it, if open */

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

static lv_obj_t *s_dial, *s_d_name, *s_d_value, *s_d_unit, *s_d_state;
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

void ui_set_target(const char *name, const char *unit, int steps)
{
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
/* the presets: a column of pills like Settings' inside the rings, the current one lit in the
 * middle and its neighbours peeking above and below */
#define PRESET_MAX    24
#define PRESET_W      176
#define PRESET_H      44
#define PRESET_GAP    10
#define PRESET_VIEW_H 156                 /* inside the innermost ring (radius 116) */

static lv_obj_t *s_covview, *s_rings, *s_c_name, *s_c_big, *s_c_numrow, *s_c_value,
                *s_c_unit, *s_c_state, *s_c_legend_row, *s_c_legend[UI_RINGS], *s_c_list,
                *s_c_pill[PRESET_MAX], *s_c_head, *s_c_foot;
static int s_c_pill_n, s_c_pill_cur = -1;
static bool s_c_big_on, s_c_legend_on[UI_RINGS];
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

static bool s_r_from_left;                   /* lights: lit from the left end, like the dial */

static void rings_update(void)
{
    for (int k = 0; k < s_r_count; k++) {
        int act = s_r_act[k] < 0 ? 0 : s_r_act[k];
        int goal = s_r_goal[k] < 0 ? act : s_r_goal[k];
        int lo = ring_ticks(LV_MIN(act, goal)), hi = ring_ticks(LV_MAX(act, goal));
        for (int i = 0; i < RING_TICKS; i++) {
            int from_end = s_r_from_left ? i : RING_TICKS - 1 - i;   /* covers: from the right end */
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

    s_c_name = dots_label(s_covview, &jost_20, COLOR_TEXT, -60, 180);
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

    s_c_list = container(s_covview);             /* scrolled by the knob alone: a tap goes through */
    lv_obj_set_size(s_c_list, PRESET_W + 8, PRESET_VIEW_H);
    lv_obj_center(s_c_list);
    lv_obj_set_flex_flow(s_c_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_c_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_c_list, PRESET_GAP, 0);
    lv_obj_set_style_pad_ver(s_c_list, (PRESET_VIEW_H - PRESET_H) / 2, 0);
    lv_obj_set_scrollbar_mode(s_c_list, LV_SCROLLBAR_MODE_OFF);
    for (int i = 0; i < PRESET_MAX; i++) {
        lv_obj_t *l = lv_label_create(s_c_list);
        lv_obj_set_size(l, PRESET_W, PRESET_H);
        lv_obj_set_style_text_font(l, &jost_20, 0);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_pad_top(l, (PRESET_H - lv_font_get_line_height(&jost_20)) / 2, 0);
        lv_obj_set_style_pad_hor(l, 14, 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_radius(l, LV_RADIUS_CIRCLE, 0);
        lv_label_set_text(l, "");
        lv_obj_set_hidden(l, true);
        s_c_pill[i] = l;
    }
    lv_obj_set_hidden(s_c_list, true);
    s_c_head = caps_label(s_covview, -(PRESET_VIEW_H / 2 + 16), 120);    /* with the list: the name */
    s_c_foot = dots_label(s_covview, &jost_14, COLOR_ACCENT, PRESET_VIEW_H / 2 + 16, 120);   /* the state */
    lv_obj_set_hidden(s_covview, true);
}

/* the list, or the name, the number or word, the state and the legend: never both */
static void covers_mid_update(void)
{
    bool list = s_c_pill_n > 0 && s_c_pill_cur >= 0;
    lv_obj_set_hidden(s_c_list, !list);
    lv_obj_set_hidden(s_c_head, !list);
    lv_obj_set_hidden(s_c_foot, !list);
    lv_obj_set_hidden(s_c_name, list);
    lv_obj_set_hidden(s_c_state, list);
    lv_obj_set_hidden(s_c_big, list || !s_c_big_on);
    lv_obj_set_hidden(s_c_numrow, list || s_c_big_on);
    for (int k = 0; k < UI_RINGS; k++) lv_obj_set_hidden(s_c_legend[k], list || !s_c_legend_on[k]);
}

static void preset_scroll_exec(void *obj, int32_t y) { lv_obj_scroll_to_y((lv_obj_t *)obj, y, LV_ANIM_OFF); }

void ui_covers_set(const char *const *names, int rings, int sel)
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
    int w = rings ? (162 - 6 * (rings - 1)) / rings : 0;
    for (int k = 0; k < UI_RINGS; k++) {
        bool shown = k < rings && rings > 1;
        s_c_legend_on[k] = shown;
        lv_obj_set_hidden(s_c_legend[k], !shown);
        if (!shown) continue;
        lv_obj_set_width(s_c_legend[k], w);
        lv_obj_set_style_text_align(s_c_legend[k], LV_TEXT_ALIGN_CENTER, 0);
        set_text(s_c_legend[k], names[k]);
        set_color(s_c_legend[k], sel == k ? COLOR_ACCENT : sel == RING_SEL_NONE ? COLOR_MUTED : COLOR_FAINT);
    }
    rings_update();
    covers_mid_update();
}

void ui_covers_fill(bool from_left)
{
    if (from_left == s_r_from_left) return;
    s_r_from_left = from_left;
    for (int k = 0; k < UI_RINGS; k++) memset(s_r_state[k], TICK_UNSET, sizeof s_r_state[k]);
    lv_obj_invalidate(s_rings);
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
    set_caps(s_c_head, name);
    set_text(s_c_foot, state);
    s_c_big_on = big[0] != 0;
    set_text(s_c_big, big);
    set_text(s_c_value, value);
    set_text(s_c_unit, value[0] ? "%" : "");
    set_text(s_c_state, state);
    lv_obj_align(s_c_state, LV_ALIGN_CENTER, 0, big[0] ? 32 : 44);
    covers_mid_update();
}

/* the pill list's scroll, once it is laid out (ui_covers_presets) */
static int32_t s_c_scroll_y;
static bool s_c_scroll_anim, s_c_scroll_due;

static void preset_scroll_cb(void *unused)
{
    (void)unused;
    s_c_scroll_due = false;
    lv_obj_update_layout(s_c_list);
    lv_anim_delete(s_c_list, preset_scroll_exec);
    if (!s_c_scroll_anim) {
        lv_obj_scroll_to_y(s_c_list, s_c_scroll_y, LV_ANIM_OFF);
        return;
    }
    lv_anim_t a;                             /* as the Settings list: quick enough for a knob */
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_c_list);
    lv_anim_set_exec_cb(&a, preset_scroll_exec);
    lv_anim_set_values(&a, lv_obj_get_scroll_y(s_c_list), s_c_scroll_y);
    lv_anim_set_duration(&a, 120);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

void ui_covers_presets(const char *const *names, int count, int current)
{
    count = LV_CLAMP(0, count, PRESET_MAX);
    if (current >= count) current = -1;
    bool was = s_c_pill_n > 0 && s_c_pill_cur >= 0, moved = current != s_c_pill_cur;
    for (int i = 0; i < PRESET_MAX; i++) {
        lv_obj_t *l = s_c_pill[i];
        lv_obj_set_hidden(l, i >= count);
        if (i >= count) continue;
        set_text(l, names[i]);
        bool on = i == current;
        set_color(l, on ? COLOR_ON_ACC : COLOR_TEXT);
        lv_obj_set_style_bg_color(l, COLOR_ACCENT, 0);
        lv_obj_set_style_bg_opa(l, on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);   /* the others: text alone */
    }
    s_c_pill_n = count;
    s_c_pill_cur = current;
    covers_mid_update();
    if (count == 0 || current < 0 || (!moved && was)) return;
    /* Scrolling needs the pills laid out. That happens in the LVGL task, not here (often the
     * app task, whose stack is small): the async call runs before the next frame is drawn. */
    s_c_scroll_y = current * (PRESET_H + PRESET_GAP);
    s_c_scroll_anim = was && !lv_obj_is_hidden(s_covview);   /* coming up: already there */
    if (!s_c_scroll_due) s_c_scroll_due = lv_async_call(preset_scroll_cb, NULL) == LV_RESULT_OK;
}

/* ----------------------------------------------------------------- pulse ----
 * The car charging: on its page's ring and on its cover, the stretch from the charge to the
 * limit is dim, and a bright head runs up it, fading behind. One timer for both; each step
 * redraws only the stripes that change. */
#define PULSE_MS   90
#define PULSE_TAIL 6
static lv_timer_t *s_pulse_timer;
static int s_pulse_pos;                   /* the head, stripes past the stretch's start */

static lv_color_t pulse_color(int i, int a)
{
    int d = a + s_pulse_pos - i;          /* stripes behind the head */
    if (d < 0 || d >= PULSE_TAIL) return COLOR_DIM;
    return lv_color_mix(COLOR_INTENSE, COLOR_DIM, (uint8_t)(255 * (PULSE_TAIL - d) / PULSE_TAIL));
}

/* stripe i of a ring object whose stripes run from in[] to out[] (relative to it) */
static void ring_tick_invalidate(lv_obj_t *obj, const lv_point_t *in, const lv_point_t *out, int i)
{
    lv_area_t c, a;
    lv_obj_get_coords(obj, &c);
    const int pad = DIAL_W / 2 + 2;
    a.x1 = c.x1 + LV_MIN(in[i].x, out[i].x) - pad;
    a.x2 = c.x1 + LV_MAX(in[i].x, out[i].x) + pad;
    a.y1 = c.y1 + LV_MIN(in[i].y, out[i].y) - pad;
    a.y2 = c.y1 + LV_MAX(in[i].y, out[i].y) + pad;
    lv_obj_invalidate_area(obj, &a);
}

static bool pulse_target(lv_obj_t **obj, const lv_point_t **in, const lv_point_t **out, int *a, int *b);

static void pulse_tick_cb(lv_timer_t *t)
{
    (void)t;
    lv_obj_t *obj;
    const lv_point_t *in, *out;
    int a, b;
    if (!pulse_target(&obj, &in, &out, &a, &b)) return;
    s_pulse_pos = (s_pulse_pos + 1) % (b - a + PULSE_TAIL);
    int head = a + s_pulse_pos;           /* what changed: the old tail's end to the new head */
    for (int i = LV_MAX(a, head - PULSE_TAIL); i <= head && i < b; i++) ring_tick_invalidate(obj, in, out, i);
}

static void pulse_update(void)
{
    lv_obj_t *obj;
    const lv_point_t *in, *out;
    int a, b;
    bool run = pulse_target(&obj, &in, &out, &a, &b);
    if (run && !s_pulse_timer) { s_pulse_pos = 0; s_pulse_timer = lv_timer_create(pulse_tick_cb, PULSE_MS, NULL); }
    else if (!run && s_pulse_timer) { lv_timer_delete(s_pulse_timer); s_pulse_timer = NULL; }
}

/* ------------------------------------------------------------- car row ----
 * The car's row of chips, on its page and on its home cover alike: what needs a look first
 * (coral), then the chargers' free spots, the lock, the inside, sentry. While charging the cover
 * leads with the power (the page shows it big instead of a row). And the charge line above it. */
#define CAR_CHIPS     3                   /* the row under the charge */
#define CHIPS_GAP    14                   /* between chips (the row's pad_column) */
#define CHIP_GAP     4                    /* icon to text (a chip's pad_column) */
#define CHIPS_MAX_W  260                  /* what fits across the screen at the row's height */

static ui_car_t s_car;                    /* the car as last set (ui_set_car) */

typedef struct { const char *icon; char text[20]; bool icon_acc, text_acc, coral; } car_chip_t;
typedef struct { lv_obj_t *row, *chip[CAR_CHIPS], *icon[CAR_CHIPS], *text[CAR_CHIPS]; } chip_row_t;
static chip_row_t s_car_chips, s_cv_chips;   /* the page's, the cover's */

static void chip_row_create(chip_row_t *r, lv_obj_t *parent, int y)
{
    r->row = container(parent);
    lv_obj_set_size(r->row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r->row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r->row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r->row, CHIPS_GAP, 0);
    lv_obj_align(r->row, LV_ALIGN_CENTER, 0, y);
    for (int i = 0; i < CAR_CHIPS; i++) {
        r->chip[i] = container(r->row);
        lv_obj_set_size(r->chip[i], LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(r->chip[i], LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(r->chip[i], LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(r->chip[i], CHIP_GAP, 0);
        r->icon[i] = label(r->chip[i], &icons_16, COLOR_MUTED, 0);
        r->text[i] = label(r->chip[i], &jost_14, COLOR_MUTED, 0);
    }
}

static int32_t text_width(const char *txt, const lv_font_t *font)
{
    lv_point_t p;
    lv_text_get_size(&p, txt, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return p.x;
}

/* how wide a chip's icon and word are on screen, as the flex row lays them out */
static int32_t chip_width(const car_chip_t *c)
{
    return text_width(c->icon, &icons_16) + CHIP_GAP + text_width(c->text, &jost_14);
}

/* the chips in order; while charging, the power first */
static int car_chip_list(const ui_car_t *k, car_chip_t c[8])
{
    int n = 0, doors = 0;
    if (k->charging && k->power[0]) {
        c[n] = (car_chip_t){ ICON_BOLT, "", true, true, false };
        lv_strlcpy(c[n].text, k->power, sizeof c[n].text);
        n++;
    }
    for (int d = 0; d < 4; d++) doors += k->door[d] > 0;
    if (k->has_locked && !k->locked) c[n++] = (car_chip_t){ ICON_LOCK_OPEN, "Unlocked", false, false, true };
    if (doors > 1) c[n++] = (car_chip_t){ ICON_WARNING, "Doors open", false, false, true };
    else if (doors || (k->open & UI_OPEN_DOORS)) c[n++] = (car_chip_t){ ICON_WARNING, "Door open", false, false, true };
    if (k->open & UI_OPEN_WINDOWS) c[n++] = (car_chip_t){ ICON_WARNING, "Windows open", false, false, true };
    if (k->open & UI_OPEN_TRUNK) c[n++] = (car_chip_t){ ICON_WARNING, "Trunk open", false, false, true };
    if (k->open & UI_OPEN_FRUNK) c[n++] = (car_chip_t){ ICON_WARNING, "Frunk open", false, false, true };
    if (k->tyre_low[0] || k->tyre_low[1] || k->tyre_low[2] || k->tyre_low[3])
        c[n++] = (car_chip_t){ ICON_WARNING, "Tyre low", false, false, true };
    /* the public chargers' free spots together, while the car isn't plugged in anywhere */
    int free = -1;
    for (int i = 0; i < k->chargers; i++)
        if (k->charger[i].free >= 0) free = LV_MAX(free, 0) + k->charger[i].free;
    if (n < CAR_CHIPS && !k->plugged && free >= 0) {
        c[n] = (car_chip_t){ ICON_EV_STATION, "", free > 0, false, false };
        lv_snprintf(c[n].text, sizeof c[n].text, "%d free", free);
        n++;
    }
    if (n < CAR_CHIPS && k->has_locked && k->locked) c[n++] = (car_chip_t){ ICON_LOCK, "Locked", true, false, false };
    if (n < CAR_CHIPS && k->has_inside) {
        c[n] = (car_chip_t){ ICON_THERMO_S, "", k->climate, false, false };
        lv_snprintf(c[n].text, sizeof c[n].text, "%d\xC2\xB0", (k->inside + (k->inside < 0 ? -5 : 5)) / 10);
        n++;
    }
    if (n < CAR_CHIPS && k->has_sentry && k->sentry) c[n++] = (car_chip_t){ ICON_EYE, "Sentry", true, false, false };
    return LV_MIN(n, CAR_CHIPS);
}

static void chip_row_show(chip_row_t *r, const ui_car_t *k)
{
    car_chip_t c[8];
    int n = car_chip_list(k, c);
    for (int i = 0; i < CAR_CHIPS; i++) {
        lv_obj_set_hidden(r->chip[i], i >= n);
        if (i >= n) continue;
        set_text(r->icon[i], c[i].icon);
        set_text(r->text[i], c[i].text);
        set_color(r->icon[i], c[i].coral ? COLOR_LIMIT : c[i].icon_acc ? COLOR_ACCENT : COLOR_MUTED);
        set_color(r->text[i], c[i].coral ? COLOR_LIMIT : c[i].text_acc ? COLOR_ACCENT : COLOR_MUTED);
    }
    /* three long words do not fit the round screen: drop from the end until they do. Measured
     * from the text, not by laying the screen out: this runs in the app task, whose stack is
     * small, and a layout pass walks the whole screen. */
    int w = 0;
    for (int i = 0; i < n; i++) w += (i ? CHIPS_GAP : 0) + chip_width(&c[i]);
    while (n > 1 && w > CHIPS_MAX_W) {
        n--;
        w -= CHIPS_GAP + chip_width(&c[n]);
        lv_obj_set_hidden(r->chip[n], true);
    }
}

/* under the range: "52 % · limit 80 %", or "52 % → 80 %" while charging */
static void car_charge_line(const ui_car_t *k, char *buf, size_t n)
{
    buf[0] = 0;
    if (k->charging && k->has_battery && k->has_limit)
        lv_snprintf(buf, n, "%d %% \xE2\x86\x92 %d %%", k->battery, k->limit);
    else if (k->has_range && k->has_battery && k->has_limit)
        lv_snprintf(buf, n, "%d %% \xC2\xB7 limit %d %%", k->battery, k->limit);
    else if (k->has_range && k->has_battery) lv_snprintf(buf, n, "%d %%", k->battery);
    else if (k->has_limit) lv_snprintf(buf, n, "limit %d %%", k->limit);
}

/* ------------------------------------------------------------------ home ----
 * The covers (ui.h). One view, filled again for each cover: the ring (the dial's stripes, drawn
 * by its own object), the title, the number, a line and a second one, a coral flag (debugging
 * on), and the dots in the ring's gap. The radar's cover puts its picture behind it all. */
#define COVER_TITLE_Y  (-72)
#define COVER_NUM_Y    (-14)
#define COVER_LINE_Y   44
#define COVER_SUB_Y    70
#define COVER_FLAG_Y   98
#define COVER_CHIPS_Y  76                 /* the car's row, instead of the sub line and the flag */
#define COVER_DOTS_Y   118

static lv_obj_t *s_cv_ring, *s_cv_map, *s_cv_title, *s_cv_numrow, *s_cv_value, *s_cv_unit;
static lv_obj_t *s_cv_line, *s_cv_sub, *s_cv_flag, *s_cv_dots, *s_cv_dot[UI_COVER_DOTS];
static ui_cover_t s_cv;
static int s_cv_soc = -1;                 /* the knob's battery, for its cover (ui_set_battery) */

static int cover_ticks(int permille)      /* how many stripes 0-1000 fills */
{
    if (permille <= 0) return 0;
    if (permille >= 1000) return DIAL_TICKS;
    return (permille * DIAL_TICKS + 500) / 1000;
}

static void cover_ring_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(s_cv_ring, &c);
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.width = DIAL_W;
    d.round_start = d.round_end = 1;
    int on = cover_ticks(s_cv.on), dim = cover_ticks(LV_MAX(s_cv.on, s_cv.dim));
    int mark = s_cv.mark < 0 ? -1 : LV_MIN(DIAL_TICKS - 1, (s_cv.mark * (DIAL_TICKS - 1) + 500) / 1000);
    for (int i = 0; i < DIAL_TICKS; i++) {           /* the same stripes as the dial (same size) */
        d.color = i == mark ? COLOR_TEXT : i < on ? (s_cv.limit ? COLOR_LIMIT : COLOR_ACCENT)
                : i < dim ? (s_cv.pulse ? pulse_color(i, on) : COLOR_DIM) : COLOR_OFF;
        d.p1.x = c.x1 + s_tick_in[i].x;  d.p1.y = c.y1 + s_tick_in[i].y;
        d.p2.x = c.x1 + s_tick_out[i].x; d.p2.y = c.y1 + s_tick_out[i].y;
        lv_draw_line(layer, &d);
    }
}

/* the knob's own cover: its battery, and what of Debug is on (nothing: no flag) */
static void cover_knob_update(void)
{
    if (s_cv.look != UI_COVER_KNOB) return;
    char buf[48] = "";
    if (s_cv_soc >= 0) lv_snprintf(buf, sizeof buf, "%d", s_cv_soc > 100 ? 100 : s_cv_soc);
    set_text(s_cv_value, s_cv_soc >= 0 ? buf : "-");
    set_text(s_cv_unit, s_cv_soc >= 0 ? "%" : "");
    const char *what[3];
    int n = 0;
    if (s_dbg_fps) what[n++] = "fps";
    if (s_stress) what[n++] = "stress test";
    if (s_cb && s_cb->touch_log && s_cb->touch_log(false)) what[n++] = "touch log";
    buf[0] = 0;
    if (n) {
        lv_snprintf(buf, sizeof buf, "Debug on \xC2\xB7 %s", what[0]);
        for (int i = 1; i < n; i++) {
            size_t l = strlen(buf);
            lv_snprintf(buf + l, sizeof buf - l, ", %s", what[i]);
        }
    }
    set_text(s_cv_flag, buf);
    lv_obj_set_hidden(s_cv_flag, n == 0);
}

static void home_create(lv_obj_t *parent)
{
    s_home = container(parent);
    lv_obj_set_size(s_home, LV_PCT(100), LV_PCT(100));
    s_cv_map = lv_image_create(s_home);
    const lv_image_dsc_t *pic = palette_radar_cover();
    if (pic) lv_image_set_src(s_cv_map, pic);
    lv_obj_center(s_cv_map);
    lv_obj_set_hidden(s_cv_map, true);
    s_cv_ring = lv_obj_create(s_home);
    lv_obj_remove_style_all(s_cv_ring);
    lv_obj_set_size(s_cv_ring, 2 * DIAL_R_OUT + DIAL_W + 4, 2 * DIAL_R_OUT + DIAL_W + 4);
    lv_obj_center(s_cv_ring);
    lv_obj_set_clickable(s_cv_ring, false);
    lv_obj_set_scrollable(s_cv_ring, false);
    lv_obj_add_event_cb(s_cv_ring, cover_ring_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    s_cv_title = caps_label(s_home, COVER_TITLE_Y, 230);
    s_cv_numrow = number_row(s_home, COVER_NUM_Y, &s_cv_value, &s_cv_unit);
    s_cv_line = dots_label(s_home, &jost_16, COLOR_MUTED, COVER_LINE_Y, 230);
    s_cv_sub = dots_label(s_home, &jost_14, COLOR_MUTED, COVER_SUB_Y, 200);
    s_cv_flag = dots_label(s_home, &jost_14, COLOR_LIMIT, COVER_FLAG_Y, 220);
    lv_obj_set_style_border_color(s_cv_flag, COLOR_LIMIT, 0);
    lv_obj_set_style_border_width(s_cv_flag, 1, 0);
    lv_obj_set_style_radius(s_cv_flag, 12, 0);
    lv_obj_set_style_pad_hor(s_cv_flag, 10, 0);
    lv_obj_set_style_pad_ver(s_cv_flag, 2, 0);
    lv_obj_set_width(s_cv_flag, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(s_cv_flag, 220, 0);
    lv_obj_set_hidden(s_cv_flag, true);
    chip_row_create(&s_cv_chips, s_home, COVER_CHIPS_Y);
    lv_obj_set_hidden(s_cv_chips.row, true);
    s_cv_dots = container(s_home);
    lv_obj_set_size(s_cv_dots, LV_SIZE_CONTENT, 6);
    lv_obj_set_flex_flow(s_cv_dots, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_cv_dots, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_cv_dots, 6, 0);
    lv_obj_align(s_cv_dots, LV_ALIGN_CENTER, 0, COVER_DOTS_Y);
    for (int i = 0; i < UI_COVER_DOTS; i++) {
        lv_obj_t *d = container(s_cv_dots);
        lv_obj_set_size(d, 5, 5);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(d, COLOR_FAINT, 0);
        lv_obj_set_hidden(d, true);
        s_cv_dot[i] = d;
    }
}

/* the big digits have no letters: a word ("Closed", "Off") in the word size, level with them */
static void cover_value(const char *v)
{
    bool word = false;
    for (const char *p = v; *p; p++)
        if (!strchr("0123456789.,-:+ ", *p)) word = true;
    lv_obj_set_style_text_font(s_cv_value, word ? &jost_light_44 : &jost_light_84, 0);
    lv_obj_set_style_text_letter_space(s_cv_value, word ? 0 : -2, 0);
    lv_obj_set_style_pad_top(s_cv_value, word ? 22 : 0, 0);
    set_text(s_cv_value, v);
}

/* the car's cover: the car page's charge line and row, from the car as last set */
static void cover_car_update(void)
{
    lv_obj_set_hidden(s_cv_chips.row, !s_cv.car);
    if (!s_cv.car) return;
    char buf[40];
    car_charge_line(&s_car, buf, sizeof buf);
    set_text(s_cv_line, buf);
    set_color(s_cv_line, s_car.charging ? COLOR_ACCENT : COLOR_MUTED);
    set_text(s_cv_sub, "");
    lv_obj_set_hidden(s_cv_flag, true);
    chip_row_show(&s_cv_chips, &s_car);
}

void ui_set_cover(const ui_cover_t *c)
{
    bool ring = c->look == UI_COVER_RING;
    if (ring != (s_cv.look == UI_COVER_RING) || c->on != s_cv.on || c->dim != s_cv.dim
        || c->mark != s_cv.mark || c->limit != s_cv.limit || c->pulse != s_cv.pulse)
        lv_obj_invalidate(s_cv_ring);
    s_cv = *c;
    lv_obj_set_hidden(s_cv_ring, !ring);
    lv_obj_set_hidden(s_cv_map, c->look != UI_COVER_RADAR);
    set_caps(s_cv_title, c->title);
    cover_value(c->value);
    set_text(s_cv_unit, c->unit);
    lv_obj_set_hidden(s_cv_numrow, c->look == UI_COVER_RADAR);
    set_text(s_cv_line, c->line);
    set_color(s_cv_line, c->line_color == UI_LINE_ACCENT ? COLOR_ACCENT
                         : c->line_color == UI_LINE_LIMIT ? COLOR_LIMIT : COLOR_MUTED);
    set_text(s_cv_sub, c->sub);
    set_text(s_cv_flag, c->flag);
    lv_obj_set_hidden(s_cv_flag, !c->flag[0]);
    cover_car_update();
    cover_knob_update();
    int n = LV_MIN(c->dots, UI_COVER_DOTS), at = LV_MIN(c->dot, UI_COVER_DOTS - 1);
    for (int i = 0; i < UI_COVER_DOTS; i++) {
        lv_obj_set_hidden(s_cv_dot[i], i >= n || n < 2);
        lv_obj_set_width(s_cv_dot[i], i == at ? 14 : 5);
        lv_obj_set_style_bg_color(s_cv_dot[i], i == at ? COLOR_ACCENT : COLOR_FAINT, 0);
    }
    pulse_update();
}

static void info_update(void);

static void en_timer_update(void);

static void show_view(lv_obj_t *v)
{
    lv_obj_set_hidden(s_home, v != s_home);
    lv_obj_set_hidden(s_dialview, v != s_dialview);
    lv_obj_set_hidden(s_covview, v != s_covview);
    lv_obj_set_hidden(s_enview, v != s_enview);
    lv_obj_set_hidden(s_carview, v != s_carview);
    en_timer_update();
    pulse_update();
    info_update();
}

void ui_show_home(void) { show_view(s_home); }
void ui_show_dial(void) { show_view(s_dialview); }
void ui_show_covers(void) { show_view(s_covview); }

/* ---------------------------------------------------------------- energy ----
 * The flow page: four nodes on a cross (solar top, grid left, house right, battery bottom) and
 * the six ways power can go between them, quarter circles round the edge and two straight
 * lines through the middle. While power goes along one, dots run on it; a timer moves them and
 * invalidates only the dots, so the page costs little to keep moving. */
#define EN_NODE      72
#define EN_ARC_R     108
#define EN_DOTS      3
#define EN_DOT_R     4
#define EN_MIN_W     10                   /* less than this: no dots */
#define EN_TICK_MS   33                   /* 30 fps: every other panel refresh */

enum { N_SOLAR, N_GRID, N_HOME, N_BATT, N_COUNT };
static const lv_point_t EN_NODE_AT[N_COUNT] = { { 180, 72 }, { 72, 180 }, { 288, 180 }, { 180, 288 } };

/* from, to; arcs: centre and start angle (LVGL degrees) and the 90 degrees it turns */
static const struct { uint8_t from, to; bool arc; int16_t cx, cy, a0, da; } EN_PATH[] = {
    { N_SOLAR, N_HOME, true,  288,  72, 180, -90 },
    { N_SOLAR, N_GRID, true,   72,  72,   0,  90 },
    { N_GRID,  N_HOME, false,   0,   0,   0,   0 },
    { N_SOLAR, N_BATT, false,   0,   0,   0,   0 },
    { N_BATT,  N_HOME, true,  288, 288, 180,  90 },
    { N_GRID,  N_BATT, true,   72, 288, 270,  90 },
};
#define EN_PATHS ((int)(sizeof EN_PATH / sizeof EN_PATH[0]))

static lv_obj_t *s_en_flow, *s_en_node[N_COUNT], *s_en_val[N_COUNT];
static lv_timer_t *s_en_timer;
static int s_en_page, s_en_w[EN_PATHS];
static float s_en_phase[EN_PATHS];
static ui_energy_t s_en;

static lv_color_t en_dot_color(int p)
{
    switch (EN_PATH[p].from) {
    case N_SOLAR: return COLOR_ACCENT;
    case N_BATT:  return COLOR_MUTED;
    default:      return COLOR_TEXT;           /* from the grid */
    }
}

static bool en_path_shown(int p)
{
    for (int end = 0; end < 2; end++) {
        uint8_t n = end ? EN_PATH[p].to : EN_PATH[p].from;
        if ((n == N_SOLAR && !s_en.has_solar) || (n == N_BATT && !s_en.has_battery)) return false;
    }
    return true;
}

static lv_point_t en_point(int p, float t)    /* relative to the flow object */
{
    if (EN_PATH[p].arc) {
        float a = (EN_PATH[p].a0 + EN_PATH[p].da * t) * (float)M_PI / 180.0f;
        return (lv_point_t){ (int32_t)lroundf(EN_PATH[p].cx + EN_ARC_R * cosf(a)),
                             (int32_t)lroundf(EN_PATH[p].cy + EN_ARC_R * sinf(a)) };
    }
    lv_point_t a = EN_NODE_AT[EN_PATH[p].from], b = EN_NODE_AT[EN_PATH[p].to];
    return (lv_point_t){ (int32_t)lroundf(a.x + (b.x - a.x) * t), (int32_t)lroundf(a.y + (b.y - a.y) * t) };
}

static float en_dot_t(int p, int k)
{
    float t = s_en_phase[p] + (float)k / EN_DOTS;
    return t >= 1.0f ? t - 1.0f : t;
}

static void en_invalidate_dots(int p)
{
    lv_area_t c;
    lv_obj_get_coords(s_en_flow, &c);
    for (int k = 0; k < EN_DOTS; k++) {
        lv_point_t q = en_point(p, en_dot_t(p, k));
        lv_area_t a = { c.x1 + q.x - EN_DOT_R - 1, c.y1 + q.y - EN_DOT_R - 1,
                        c.x1 + q.x + EN_DOT_R + 1, c.y1 + q.y + EN_DOT_R + 1 };
        lv_obj_invalidate_area(s_en_flow, &a);
    }
}

/* Each moving dot invalidates its own small area, and LVGL calls this once per area: draw only
 * the paths and dots that touch the area being drawn. A path is a quarter circle between two
 * axis-aligned points or a straight line, so its box is the box of its ends. */
static bool en_overlap(const lv_area_t *a, const lv_area_t *b)
{
    return a->x1 <= b->x2 && b->x1 <= a->x2 && a->y1 <= b->y2 && b->y1 <= a->y2;
}

static bool en_box_hits(const lv_area_t *clip, int x1, int y1, int x2, int y2, int pad)
{
    lv_area_t a = { LV_MIN(x1, x2) - pad, LV_MIN(y1, y2) - pad, LV_MAX(x1, x2) + pad, LV_MAX(y1, y2) + pad };
    return en_overlap(&a, clip);
}

static void en_flow_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    const lv_area_t *clip = &layer->_clip_area;
    lv_area_t c;
    lv_obj_get_coords(s_en_flow, &c);
    for (int p = 0; p < EN_PATHS; p++) {
        if (!en_path_shown(p)) continue;
        lv_point_t pa = en_point(p, 0), pb = en_point(p, 1);
        if (!en_box_hits(clip, c.x1 + pa.x, c.y1 + pa.y, c.x1 + pb.x, c.y1 + pb.y, EN_DOT_R + 3)) continue;
        bool on = s_en_w[p] >= EN_MIN_W;
        lv_color_t col = on ? lv_color_mix(en_dot_color(p), lv_color_black(), 90) : COLOR_OFF;
        if (EN_PATH[p].arc) {
            lv_draw_arc_dsc_t d;
            lv_draw_arc_dsc_init(&d);
            d.center.x = c.x1 + EN_PATH[p].cx;
            d.center.y = c.y1 + EN_PATH[p].cy;
            d.radius = EN_ARC_R + 1;
            d.width = 2;
            d.color = col;
            int a0 = EN_PATH[p].a0, a1 = a0 + EN_PATH[p].da;
            d.start_angle = LV_MIN(a0, a1) % 360;
            d.end_angle = LV_MAX(a0, a1) % 360;
            if (d.end_angle == 0) d.end_angle = 360;
            lv_draw_arc(layer, &d);
        } else {
            lv_draw_line_dsc_t d;
            lv_draw_line_dsc_init(&d);
            d.width = 2;
            d.color = col;
            lv_point_t a = en_point(p, 0), b = en_point(p, 1);
            d.p1.x = c.x1 + a.x; d.p1.y = c.y1 + a.y;
            d.p2.x = c.x1 + b.x; d.p2.y = c.y1 + b.y;
            lv_draw_line(layer, &d);
        }
        if (!on) continue;
        lv_draw_rect_dsc_t r;
        lv_draw_rect_dsc_init(&r);
        r.radius = LV_RADIUS_CIRCLE;
        r.bg_color = en_dot_color(p);
        for (int k = 0; k < EN_DOTS; k++) {
            lv_point_t q = en_point(p, en_dot_t(p, k));
            lv_area_t a = { c.x1 + q.x - EN_DOT_R, c.y1 + q.y - EN_DOT_R, c.x1 + q.x + EN_DOT_R, c.y1 + q.y + EN_DOT_R };
            if (!en_overlap(&a, clip)) continue;
            lv_draw_rect(layer, &r, &a);
        }
    }
}

static void en_tick_cb(lv_timer_t *t)
{
    for (int p = 0; p < EN_PATHS; p++) {
        if (s_en_w[p] < EN_MIN_W || !en_path_shown(p)) continue;
        /* one trip takes 4 s at a trickle and 1 s at 5 kW or more */
        float speed = 0.25f + 0.75f * (float)LV_MIN(s_en_w[p], 5000) / 5000.0f;
        en_invalidate_dots(p);
        s_en_phase[p] += speed * EN_TICK_MS / 1000.0f;
        if (s_en_phase[p] >= 1.0f) s_en_phase[p] -= 1.0f;
        en_invalidate_dots(p);
    }
}

/* the timer runs only while the flow page is on screen */
static void en_timer_update(void)
{
    bool run = !lv_obj_is_hidden(s_enview) && s_en_page == UI_EN_FLOW;
    if (run && !s_en_timer) s_en_timer = lv_timer_create(en_tick_cb, EN_TICK_MS, NULL);
    else if (!run && s_en_timer) { lv_timer_delete(s_en_timer); s_en_timer = NULL; }
}

/* Where the power goes, as Home Assistant's energy page works it out: solar feeds the house
 * first, then the battery, the rest goes to the grid; the battery feeds the house before the
 * grid does; what charges the battery beyond solar comes from the grid. */
static void en_split(const ui_energy_t *e, int w[EN_PATHS])
{
    int s = e->has_solar ? LV_MAX(e->solar, 0) : 0, b = e->has_battery ? e->battery : 0, h = LV_MAX(e->home, 0);
    int s2h = LV_MIN(s, h), rest = s - s2h;
    int s2b = b < 0 ? LV_MIN(rest, -b) : 0;
    int b2h = b > 0 ? LV_MIN(b, h - s2h) : 0;
    w[0] = s2h;
    w[1] = rest - s2b;
    w[2] = LV_MAX(0, h - s2h - b2h);
    w[3] = s2b;
    w[4] = b2h;
    w[5] = b < 0 ? -b - s2b : 0;
}

void ui_format_power(int w, char *num, size_t n, const char **unit)
{
    int a = LV_ABS(w);
    const char *sign = w < 0 ? "-" : "";
    if (a < 1000) { lv_snprintf(num, n, "%s%d", sign, a); *unit = "W"; return; }
    if (a < 10000) lv_snprintf(num, n, "%s%d.%02d", sign, a / 1000, (a % 1000 + 5) / 10 % 100);
    else lv_snprintf(num, n, "%s%d.%d", sign, a / 1000, (a % 1000 + 50) / 100 % 10);
    *unit = "kW";
}

static void power_text(int w, char *buf, size_t n)
{
    char num[16];
    const char *unit;
    ui_format_power(w, num, sizeof num, &unit);
    lv_snprintf(buf, n, "%s %s", num, unit);
}

static void gas_text(int litres, char *buf, size_t n)  /* "2.43 m³" */
{
    litres = LV_MAX(litres, 0);
    lv_snprintf(buf, n, "%d.%02d m\xC2\xB3", litres / 1000, (litres % 1000 + 5) / 10 % 100);
}

static void energy_text(int wh, char *buf, size_t n)   /* "6.0 kWh" */
{
    wh = LV_MAX(wh, 0);
    lv_snprintf(buf, n, "%d.%d kWh", wh / 1000, (wh % 1000 + 50) / 100 % 10);
}

/* ---- the Now and Today pages: a number, a line, three rows, and a ring of stripes coloured by
 * where the energy came from (solar, the battery, the grid) */
#define EN_ROWS 3
#define EN_ROW_W 184                          /* inside the ring */

typedef struct {
    lv_obj_t *box, *title, *value, *unit, *sub, *key[EN_ROWS], *val[EN_ROWS];
} en_page_t;

static en_page_t s_en_pg[3];                  /* UI_EN_NOW, UI_EN_TODAY, UI_EN_GAS */
static lv_obj_t *s_en_ring;
#define EN_RING_TICKS 68                      /* a full circle at the dial's spacing */
static lv_point_t s_er_in[EN_RING_TICKS], s_er_out[EN_RING_TICKS];
static int s_er_n;                            /* DIAL_TICKS (the dial's arc) or EN_RING_TICKS */
enum { EN_SRC_NONE, EN_SRC_SOLAR, EN_SRC_BATT, EN_SRC_GRID, EN_SRC_OVER };
static uint8_t s_er_src[EN_RING_TICKS];       /* EN_SRC_* */

static lv_color_t en_src_color(uint8_t src)
{
    switch (src) {
    case EN_SRC_SOLAR: return COLOR_ACCENT;
    case EN_SRC_BATT:  return COLOR_MUTED;
    case EN_SRC_GRID:  return COLOR_TEXT;
    case EN_SRC_OVER:  return COLOR_INTENSE;
    default:           return COLOR_OFF;
    }
}

static void en_ring_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(s_en_ring, &c);
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.width = DIAL_W;
    d.round_start = d.round_end = 1;
    for (int i = 0; i < s_er_n; i++) {
        d.color = en_src_color(s_er_src[i]);
        d.width = s_er_src[i] == EN_SRC_OVER ? 2 * DIAL_W : DIAL_W;   /* over the average: bolder */
        d.p1.x = c.x1 + s_er_in[i].x;  d.p1.y = c.y1 + s_er_in[i].y;
        d.p2.x = c.x1 + s_er_out[i].x; d.p2.y = c.y1 + s_er_out[i].y;
        lv_draw_line(layer, &d);
    }
}

/* the dial's arc, open at the bottom, or a full circle from the top, clockwise (gas) */
static void en_ring_layout(bool full)
{
    int n = full ? EN_RING_TICKS : DIAL_TICKS;
    if (n == s_er_n) return;
    s_er_n = n;
    const float cx = (2 * DIAL_R_OUT + DIAL_W + 4) / 2.0f;
    for (int i = 0; i < n; i++) {
        float deg = full ? 270.0f + 360.0f * i / n : DIAL_START + (float)DIAL_SPAN * i / (n - 1);
        float a = deg * (float)M_PI / 180.0f;
        s_er_in[i]  = (lv_point_t){ (int32_t)lroundf(cx + DIAL_R_IN * cosf(a)),  (int32_t)lroundf(cx + DIAL_R_IN * sinf(a)) };
        s_er_out[i] = (lv_point_t){ (int32_t)lroundf(cx + DIAL_R_OUT * cosf(a)), (int32_t)lroundf(cx + DIAL_R_OUT * sinf(a)) };
        s_er_src[i] = EN_SRC_NONE;
    }
    lv_obj_invalidate(s_en_ring);
}

static void en_ring_put(int i, uint8_t src)
{
    if (src == s_er_src[i]) return;
    s_er_src[i] = src;
    lv_area_t c;
    lv_obj_get_coords(s_en_ring, &c);
    const int pad = DIAL_W + 2;                 /* the bold stripes too */
    lv_area_t a = { c.x1 + LV_MIN(s_er_in[i].x, s_er_out[i].x) - pad, c.y1 + LV_MIN(s_er_in[i].y, s_er_out[i].y) - pad,
                    c.x1 + LV_MAX(s_er_in[i].x, s_er_out[i].x) + pad, c.y1 + LV_MAX(s_er_in[i].y, s_er_out[i].y) + pad };
    lv_obj_invalidate_area(s_en_ring, &a);
}

/* the whole ring in shares of the total: solar first, then the battery, then the grid */
static void en_ring_set(int solar, int batt, int grid)
{
    int total = solar + batt + grid, n[3] = { 0, 0, 0 };
    if (total > 0) {
        n[0] = (solar * s_er_n + total / 2) / total;
        n[1] = LV_MIN(s_er_n - n[0], (batt * s_er_n + total / 2) / total);
        n[2] = s_er_n - n[0] - n[1];
    }
    for (int i = 0; i < s_er_n; i++)
        en_ring_put(i, i < n[0] ? EN_SRC_SOLAR : i < n[0] + n[1] ? EN_SRC_BATT : i < n[0] + n[1] + n[2] ? EN_SRC_GRID : EN_SRC_NONE);
}

/* Gas, on the full circle: a full teal ring is an average day. Below it, the rest of the ring stays grey; above
 * it, what is over the average runs round again in a brighter teal (twice the average: all of
 * it). */
static void en_ring_gas(int today, int avg)
{
    int lit = 0, over = 0;
    if (avg > 0) {
        lit = LV_MIN((today * s_er_n + avg / 2) / avg, s_er_n);
        over = today > avg ? LV_MIN(((today - avg) * s_er_n + avg / 2) / avg, s_er_n) : 0;
    }
    for (int i = 0; i < s_er_n; i++)
        en_ring_put(i, i < over ? EN_SRC_OVER : i < lit ? EN_SRC_SOLAR : EN_SRC_NONE);
}

#define ROW_STEP  30                     /* the energy pages' rows */
static void en_page_create(en_page_t *pg, const char *title)
{
    pg->box = container(s_enview);
    lv_obj_set_size(pg->box, LV_PCT(100), LV_PCT(100));
    pg->title = caps_label(pg->box, -104, 140);
    set_caps(pg->title, title);
    number_row(pg->box, -54, &pg->value, &pg->unit);
    pg->sub = dots_label(pg->box, &jost_16, COLOR_ACCENT, -2, 220);
    for (int i = 0; i < EN_ROWS; i++) {
        lv_obj_t *row = container(pg->box);
        lv_obj_set_size(row, EN_ROW_W, 24);
        lv_obj_align(row, LV_ALIGN_CENTER, 0, 32 + i * ROW_STEP);
        pg->key[i] = dots_label(row, &jost_16, COLOR_MUTED, 0, EN_ROW_W / 2 - 4);
        lv_obj_set_style_text_align(pg->key[i], LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_align(pg->key[i], LV_ALIGN_LEFT_MID, 0, 0);
        pg->val[i] = dots_label(row, &jost_16, COLOR_TEXT, 0, EN_ROW_W / 2 + 20);
        lv_obj_set_style_text_align(pg->val[i], LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(pg->val[i], LV_ALIGN_RIGHT_MID, 0, 0);
    }
}

static void en_row(en_page_t *pg, int i, const char *key, const char *val)
{
    set_text(pg->key[i], key);
    set_text(pg->val[i], val);
}

static void energy_create(lv_obj_t *parent)
{
    s_enview = container(parent);
    lv_obj_set_size(s_enview, LV_PCT(100), LV_PCT(100));

    s_en_flow = container(s_enview);
    lv_obj_set_size(s_en_flow, 360, 360);
    lv_obj_center(s_en_flow);
    lv_obj_add_event_cb(s_en_flow, en_flow_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    static const char *const icon[N_COUNT] = { ICON_SOLAR, ICON_METER, ICON_HOME, ICON_BATTERY_V };
    static const uint32_t border[N_COUNT] = { 0x5FD4CC, 0xF5F1EC, 0xF5F1EC, 0x9C978F };
    for (int n = 0; n < N_COUNT; n++) {
        lv_obj_t *o = container(s_en_flow);
        lv_obj_set_size(o, EN_NODE, EN_NODE);
        lv_obj_set_pos(o, EN_NODE_AT[n].x - EN_NODE / 2, EN_NODE_AT[n].y - EN_NODE / 2);
        lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(o, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(o, 2, 0);
        lv_obj_set_style_border_color(o, lv_color_hex(border[n]), 0);
        lv_obj_t *ic = label(o, &icons_26, lv_color_hex(border[n]), -10);
        lv_label_set_text(ic, icon[n]);
        s_en_val[n] = label(o, &jost_14, COLOR_TEXT, 16);
        s_en_node[n] = o;
    }

    s_en_ring = container(s_enview);
    lv_obj_set_size(s_en_ring, 2 * DIAL_R_OUT + DIAL_W + 4, 2 * DIAL_R_OUT + DIAL_W + 4);
    lv_obj_center(s_en_ring);
    lv_obj_add_event_cb(s_en_ring, en_ring_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    en_ring_layout(false);
    en_page_create(&s_en_pg[0], "Now");
    en_page_create(&s_en_pg[1], "Today");
    en_page_create(&s_en_pg[2], "Gas");
    lv_obj_set_hidden(s_enview, true);
    lv_obj_set_hidden(s_en_ring, true);
    lv_obj_set_hidden(s_en_pg[0].box, true);
    lv_obj_set_hidden(s_en_pg[1].box, true);
    lv_obj_set_hidden(s_en_pg[2].box, true);
}

static void en_pages_update(void)
{
    const ui_energy_t *e = &s_en;
    char buf[40], num[16];
    const char *unit;
    int w[EN_PATHS];
    en_split(e, w);

    /* flow */
    for (int p = 0; p < EN_PATHS; p++) {
        bool was = s_en_w[p] >= EN_MIN_W, is = w[p] >= EN_MIN_W;
        s_en_w[p] = w[p];
        if (was != is) lv_obj_invalidate(s_en_flow);   /* a line changes colour */
    }
    lv_obj_set_hidden(s_en_node[N_SOLAR], !e->has_solar);
    lv_obj_set_hidden(s_en_node[N_BATT], !e->has_battery);
    power_text(e->solar, buf, sizeof buf);   set_text(s_en_val[N_SOLAR], buf);
    power_text(LV_ABS(e->grid), buf, sizeof buf); set_text(s_en_val[N_GRID], buf);
    set_color(s_en_val[N_GRID], e->grid < 0 ? COLOR_ACCENT : COLOR_TEXT);   /* going out */
    power_text(e->home, buf, sizeof buf);    set_text(s_en_val[N_HOME], buf);
    power_text(LV_ABS(e->battery), buf, sizeof buf); set_text(s_en_val[N_BATT], buf);

    /* now */
    en_page_t *pg = &s_en_pg[0];
    ui_format_power(e->home, num, sizeof num, &unit);
    set_text(pg->value, num);
    set_text(pg->unit, unit);
    int own = e->home > 0 ? (w[0] + w[4]) * 100 / e->home : 0;
    if (e->has_solar || e->has_battery) lv_snprintf(buf, sizeof buf, "%d%% own power", LV_MIN(own, 100));
    else buf[0] = 0;
    set_text(pg->sub, buf);
    int r = 0;
    if (e->has_solar) { power_text(e->solar, buf, sizeof buf); en_row(pg, r++, "Solar", buf); }
    power_text(LV_ABS(e->grid), buf, sizeof buf);
    strncat(buf, e->grid < 0 ? " out" : " in", sizeof buf - strlen(buf) - 1);
    en_row(pg, r++, "Grid", buf);
    if (e->has_battery) {
        power_text(LV_ABS(e->battery), buf, sizeof buf);
        strncat(buf, e->battery < 0 ? " in" : " out", sizeof buf - strlen(buf) - 1);
        en_row(pg, r++, "Battery", buf);
    }
    while (r < EN_ROWS) en_row(pg, r++, "", "");

    /* today */
    pg = &s_en_pg[1];
    int self = LV_MAX(0, e->day_solar - e->day_out);   /* solar the house used itself */
    int used = e->day_home > 0 ? e->day_home : self + e->day_in;
    energy_text(used, buf, sizeof buf);
    char *sp = strchr(buf, ' ');
    if (sp) *sp = 0;
    set_text(pg->value, e->has_day ? buf : "-");
    set_text(pg->unit, "kWh");
    if (e->has_day && used > 0 && e->has_solar) lv_snprintf(buf, sizeof buf, "%d%% own power", LV_MIN(self * 100 / used, 100));
    else buf[0] = 0;
    set_text(pg->sub, buf);
    r = 0;
    energy_text(e->day_in, buf, sizeof buf);  en_row(pg, r++, "From grid", buf);
    energy_text(e->day_out, buf, sizeof buf); en_row(pg, r++, "To grid", buf);
    if (e->has_solar) { energy_text(e->day_solar, buf, sizeof buf); en_row(pg, r++, "Solar", buf); }
    while (r < EN_ROWS) en_row(pg, r++, "", "");

    /* gas */
    pg = &s_en_pg[2];
    gas_text(e->gas_day, buf, sizeof buf);
    sp = strchr(buf, ' ');
    if (sp) *sp = 0;
    set_text(pg->value, e->has_gas ? buf : "-");
    set_text(pg->unit, "m\xC2\xB3");
    buf[0] = 0;
    if (e->has_gas && e->has_gas_avg && e->gas_avg > 0) {
        int d = (e->gas_day - e->gas_avg) * 100 / e->gas_avg;
        if (d <= -5) lv_snprintf(buf, sizeof buf, "%d%% below average", -d);
        else if (d >= 5) lv_snprintf(buf, sizeof buf, "%d%% above average", d);
        else lv_snprintf(buf, sizeof buf, "an average day");
    }
    set_text(pg->sub, buf);
    r = 0;
    if (e->has_gas_rate) {
        gas_text(e->gas_rate, buf, sizeof buf);
        strncat(buf, "/h", sizeof buf - strlen(buf) - 1);
        en_row(pg, r++, "Now", e->gas_rate > 0 ? buf : "off");
    }
    if (e->has_gas_avg) { gas_text(e->gas_avg, buf, sizeof buf); en_row(pg, r++, "Average day", buf); }
    while (r < EN_ROWS) en_row(pg, r++, "", "");

    if (s_en_page == UI_EN_NOW) en_ring_set(w[0], w[4], w[2]);
    else if (s_en_page == UI_EN_TODAY) en_ring_set(e->has_day ? self : 0, 0, e->has_day ? e->day_in : 0);
    else if (s_en_page == UI_EN_GAS)
        en_ring_gas(e->has_gas ? LV_MAX(e->gas_day, 0) : 0, e->has_gas_avg ? e->gas_avg : 0);
}

void ui_set_energy(const ui_energy_t *e)
{
    s_en = *e;
    en_pages_update();
}

void ui_show_energy(int page)
{
    s_en_page = LV_CLAMP(0, page, UI_EN_PAGES - 1);
    lv_obj_set_hidden(s_en_flow, s_en_page != UI_EN_FLOW);
    lv_obj_set_hidden(s_en_ring, s_en_page == UI_EN_FLOW);
    en_ring_layout(s_en_page == UI_EN_GAS);
    lv_obj_set_hidden(s_en_pg[0].box, s_en_page != UI_EN_NOW);
    lv_obj_set_hidden(s_en_pg[1].box, s_en_page != UI_EN_TODAY);
    lv_obj_set_hidden(s_en_pg[2].box, s_en_page != UI_EN_GAS);
    if (lv_obj_is_hidden(s_enview)) show_view(s_enview);
    en_pages_update();
    en_timer_update();
}

/* ------------------------------------------------------------------- car ----
 * Two pages on one ring object: the car (its picture, the battery as the dial's stripes: bright
 * to the charge, dim to the charge limit) and the public chargers (a ring each, a piece per
 * spot: thick and lit when free, thin and grey in use). The bell is drawn by objects, its tap
 * is found by tap_cb. */
LV_IMAGE_DECLARE(car);

#define CAR_RING_W    10                  /* a free spot */
#define CAR_RING_W_USED 4                 /* a spot in use */
#define CAR_RING_R0   162                 /* the first charger's ring, centre of the stroke */
#define CAR_RING_STEP 18
#define CAR_BELL      56
#define CAR_BELL_Y    84                  /* below the middle */


static lv_obj_t *s_car_ring, *s_car_box, *s_chg_box;
static lv_obj_t *s_car_bolt, *s_car_state, *s_car_num, *s_car_unit, *s_car_line, *s_car_power;
static lv_obj_t *s_chg_value, *s_chg_unit, *s_chg_name, *s_bell, *s_bell_icon;
static lv_obj_t *s_cl_box, *s_cl_value, *s_cl_unit, *s_cl_line, *s_cl_out;
static lv_obj_t *s_sec_box, *s_sec_car, *s_sec_icon, *s_sec_word[4], *s_sec_line;
static lv_obj_t *s_ty_box, *s_ty_val[4];
static int s_car_page;
static lv_point_t s_cr_in[DIAL_TICKS], s_cr_out[DIAL_TICKS];

/* the car page's stripes: lit to the charge, dim to the limit */
static bool car_tick_lit(int i)
{
    return s_car.has_battery && s_car.battery > 0 && i * 100 / (DIAL_TICKS - 1) <= s_car.battery;
}

static bool car_tick_dim(int i)
{
    return s_car.has_battery && s_car.has_limit && i * 100 / (DIAL_TICKS - 1) <= s_car.limit;
}

/* charging: the stripes that pulse, a to b - 1, and b the limit's; false if there are none */
static bool car_stretch(int *a, int *b)
{
    if (!s_car.charging || !s_car.has_battery || !s_car.has_limit) return false;
    *a = 0;
    while (*a < DIAL_TICKS && car_tick_lit(*a)) (*a)++;
    *b = *a;
    while (*b + 1 < DIAL_TICKS && car_tick_dim(*b + 1)) (*b)++;
    return *b > *a;
}

static void car_ring_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(s_car_ring, &c);
    const ui_car_t *k = &s_car;
    if (s_car_page == UI_CAR_CAR || s_car_page == UI_CAR_CLIMATE) {
        lv_draw_line_dsc_t d;
        lv_draw_line_dsc_init(&d);
        d.width = DIAL_W;
        d.round_start = d.round_end = 1;
        int a = -1, b = -1;
        bool pulse = s_car_page == UI_CAR_CAR && car_stretch(&a, &b);
        /* climate: the stripe nearest outside, on a -10..40 °C scale */
        int out_i = k->has_outside ? LV_CLAMP(0, ((k->outside + 100) * (DIAL_TICKS - 1) + 250) / 500, DIAL_TICKS - 1) : -1;
        for (int i = 0; i < DIAL_TICKS; i++) {
            if (pulse) {                  /* charging: lit, the stretch pulsing, the limit white */
                d.color = i < a ? COLOR_ACCENT : i < b ? pulse_color(i, a) : i == b ? COLOR_TEXT : COLOR_OFF;
            } else if (s_car_page == UI_CAR_CAR) {
                d.color = car_tick_lit(i) ? COLOR_ACCENT : car_tick_dim(i) ? COLOR_DIM : COLOR_OFF;
            } else {
                int t = -100 + 500 * i / (DIAL_TICKS - 1);
                d.color = i == out_i ? COLOR_TEXT
                        : k->has_inside && t <= k->inside ? (k->climate ? COLOR_ACCENT : COLOR_DIM) : COLOR_OFF;
            }
            d.p1.x = c.x1 + s_cr_in[i].x;  d.p1.y = c.y1 + s_cr_in[i].y;
            d.p2.x = c.x1 + s_cr_out[i].x; d.p2.y = c.y1 + s_cr_out[i].y;
            lv_draw_line(layer, &d);
        }
        return;
    }
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.center.x = (c.x1 + c.x2) / 2;
    d.center.y = (c.y1 + c.y2) / 2;
    d.rounded = 1;
    if (s_car_page == UI_CAR_SECURITY) {         /* a piece at each door, the frunk on top, the trunk below */
        static const int16_t mid[UI_DOORS] = { 225, 315, 135, 45, 270, 90 };
        d.width = 8;
        d.radius = (uint16_t)(CAR_RING_R0 + d.width / 2);
        for (int t = 0; t < UI_DOORS; t++) {
            int half = t < 4 ? 26 : 12;
            d.color = k->door[t] < 0 ? COLOR_OFF : k->door[t] ? COLOR_LIMIT : COLOR_ACCENT;
            d.start_angle = (mid[t] - half + 360) % 360;
            d.end_angle = (mid[t] + half) % 360;
            lv_draw_arc(layer, &d);
        }
        return;
    }
    if (s_car_page == UI_CAR_TYRES) {            /* a piece at each corner: FL, FR, RL, RR */
        static const int16_t mid[4] = { 225, 315, 135, 45 };
        d.width = 8;
        d.radius = (uint16_t)(CAR_RING_R0 + d.width / 2);
        for (int t = 0; t < 4; t++) {
            d.color = k->tyre[t] < 0 ? COLOR_OFF : k->tyre_low[t] ? COLOR_LIMIT : COLOR_ACCENT;
            d.start_angle = (mid[t] - 26 + 360) % 360;
            d.end_angle = (mid[t] + 26) % 360;
            lv_draw_arc(layer, &d);
        }
        return;
    }
    for (int ch = 0; ch < k->chargers; ch++) {
        int n = LV_CLAMP(1, k->charger[ch].total, UI_SPOTS), fr = k->charger[ch].free;
        int r = CAR_RING_R0 - ch * CAR_RING_STEP;
        for (int s = 0; s < n; s++) {
            int a0 = DIAL_START + DIAL_SPAN * s / n + (s ? 5 : 2);
            int a1 = DIAL_START + DIAL_SPAN * (s + 1) / n - (s < n - 1 ? 5 : 2);
            bool open = fr > s;
            d.width = open ? CAR_RING_W : CAR_RING_W_USED;
            d.radius = (uint16_t)(r + d.width / 2);
            d.color = open ? COLOR_ACCENT : fr < 0 ? COLOR_LINE : COLOR_OFF;
            d.start_angle = a0 % 360;
            d.end_angle = a1 % 360;
            lv_draw_arc(layer, &d);
        }
    }
}

/* the security page's car from above: the body is an object; the doors, frunk and trunk are
 * drawn here, relative to the body's middle. A door is hinged at its front: open, it swings out. */
#define SEC_DOOR_LEN  30
static void sec_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(s_sec_car, &c);
    int cx = (c.x1 + c.x2) / 2, cy = (c.y1 + c.y2) / 2;
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.width = 5;
    d.round_start = d.round_end = 1;
    static const int16_t hinge[4] = { -36, -36, 2, 2 };       /* FL, FR, RL, RR: y of the hinge */
    for (int t = 0; t < 4; t++) {
        int s = t % 2 ? 1 : -1, x = s * 33, open = s_car.door[t] > 0;
        d.color = s_car.door[t] < 0 ? COLOR_FAINT : open ? COLOR_LIMIT : COLOR_ACCENT;
        d.p1.x = cx + x;
        d.p1.y = cy + hinge[t];
        d.p2.x = cx + x + (open ? s * 19 : 0);               /* 40 degrees out */
        d.p2.y = cy + hinge[t] + (open ? 23 : SEC_DOOR_LEN);
        lv_draw_line(layer, &d);
    }
    for (int t = 4; t < UI_DOORS; t++) {                       /* frunk on top, trunk below */
        int s = t == 4 ? -1 : 1, open = s_car.door[t] > 0;
        d.color = s_car.door[t] < 0 ? COLOR_FAINT : open ? COLOR_LIMIT : COLOR_ACCENT;
        d.p1.x = cx - 16;
        d.p2.x = cx + 16;
        d.p1.y = d.p2.y = cy + s * (open ? 72 : 50);
        lv_draw_line(layer, &d);
    }
}

static void car_create(lv_obj_t *parent)
{
    s_carview = container(parent);
    lv_obj_set_size(s_carview, LV_PCT(100), LV_PCT(100));

    s_car_ring = container(s_carview);
    lv_obj_set_size(s_car_ring, 360, 360);
    lv_obj_center(s_car_ring);
    lv_obj_add_event_cb(s_car_ring, car_ring_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    for (int i = 0; i < DIAL_TICKS; i++) {
        float a = (DIAL_START + (float)DIAL_SPAN * i / (DIAL_TICKS - 1)) * (float)M_PI / 180.0f;
        s_cr_in[i]  = (lv_point_t){ (int32_t)lroundf(180 + DIAL_R_IN * cosf(a)),  (int32_t)lroundf(180 + DIAL_R_IN * sinf(a)) };
        s_cr_out[i] = (lv_point_t){ (int32_t)lroundf(180 + DIAL_R_OUT * cosf(a)), (int32_t)lroundf(180 + DIAL_R_OUT * sinf(a)) };
    }

    /* the car: what it does, the range, the charge, a row of what matters; its picture below */
    s_car_box = container(s_carview);
    lv_obj_set_size(s_car_box, LV_PCT(100), LV_PCT(100));
    lv_obj_t *top = container(s_car_box);
    lv_obj_set_size(top, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(top, 4, 0);
    lv_obj_align(top, LV_ALIGN_CENTER, 0, -108);
    s_car_bolt = label(top, &icons_16, COLOR_ACCENT, 0);
    lv_label_set_text(s_car_bolt, ICON_BOLT);
    s_car_state = caps_label(top, 0, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(s_car_state, 200, 0);
    lv_obj_set_style_text_color(s_car_state, COLOR_ACCENT, 0);
    lv_obj_t *row = container(s_car_box);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_column(row, 4, 0);
    lv_obj_align(row, LV_ALIGN_CENTER, 0, -56);
    s_car_num = lv_label_create(row);
    lv_obj_set_style_text_font(s_car_num, &jost_light_64, 0);
    lv_obj_set_style_text_color(s_car_num, COLOR_TEXT, 0);
    lv_obj_set_style_text_letter_space(s_car_num, -2, 0);
    lv_label_set_text(s_car_num, "");
    s_car_unit = lv_label_create(row);
    lv_obj_set_style_text_font(s_car_unit, &jost_light_26, 0);
    lv_obj_set_style_text_color(s_car_unit, COLOR_MUTED, 0);
    lv_obj_set_style_pad_top(s_car_unit, 12, 0);
    lv_label_set_text(s_car_unit, "");
    s_car_line = dots_label(s_car_box, &jost_16, COLOR_MUTED, -8, 230);
    s_car_power = dots_label(s_car_box, &jost_20, COLOR_ACCENT, 26, 200);
    chip_row_create(&s_car_chips, s_car_box, 26);
    lv_obj_t *img = lv_image_create(s_car_box);
    lv_image_set_src(img, &car);
    lv_obj_align(img, LV_ALIGN_CENTER, 0, 100);

    /* the chargers: the first one's free spots and name, the bell */
    s_chg_box = container(s_carview);
    lv_obj_set_size(s_chg_box, LV_PCT(100), LV_PCT(100));
    set_caps(caps_label(s_chg_box, -104, 140), "Chargers");
    number_row(s_chg_box, -54, &s_chg_value, &s_chg_unit);
    s_chg_name = dots_label(s_chg_box, &jost_16, COLOR_ACCENT, -2, 220);
    s_bell = container(s_chg_box);
    lv_obj_set_size(s_bell, CAR_BELL, CAR_BELL);
    lv_obj_align(s_bell, LV_ALIGN_CENTER, 0, CAR_BELL_Y);
    lv_obj_set_style_radius(s_bell, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_bell, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_bell, lv_color_black(), 0);
    lv_obj_set_style_border_width(s_bell, 2, 0);
    lv_obj_set_style_border_color(s_bell, COLOR_FAINT, 0);
    s_bell_icon = label(s_bell, &icons_26, COLOR_MUTED, 0);
    lv_label_set_text(s_bell_icon, ICON_BELL_OFF);

    /* climate: inside big, a line, outside */
    s_cl_box = container(s_carview);
    lv_obj_set_size(s_cl_box, LV_PCT(100), LV_PCT(100));
    set_caps(caps_label(s_cl_box, -104, 140), "Climate");
    number_row(s_cl_box, -20, &s_cl_value, &s_cl_unit);
    s_cl_line = dots_label(s_cl_box, &jost_16, COLOR_MUTED, 32, 220);
    s_cl_out = dots_label(s_cl_box, &jost_16, COLOR_MUTED, 58, 220);

    /* security: the car from above as on the tyres page, each door on it, a word at each
     * corner, the lock in the middle; the lock, windows and sentry below */
    s_sec_box = container(s_carview);
    lv_obj_set_size(s_sec_box, LV_PCT(100), LV_PCT(100));
    set_caps(caps_label(s_sec_box, -104, 140), "Security");
    lv_obj_t *sbody = container(s_sec_box);
    lv_obj_set_size(sbody, 64, 124);
    lv_obj_align(sbody, LV_ALIGN_CENTER, 0, 14);
    lv_obj_set_style_radius(sbody, 28, 0);
    lv_obj_set_style_border_width(sbody, 2, 0);
    lv_obj_set_style_border_color(sbody, COLOR_FAINT, 0);
    s_sec_car = container(s_sec_box);               /* the doors: wider than the body, they swing out */
    lv_obj_set_size(s_sec_car, 120, 160);
    lv_obj_align(s_sec_car, LV_ALIGN_CENTER, 0, 14);
    lv_obj_add_event_cb(s_sec_car, sec_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    s_sec_icon = label(s_sec_box, &icons_26, COLOR_FAINT, 14);
    lv_label_set_text(s_sec_icon, ICON_LOCK);
    for (int t = 0; t < 4; t++) {
        s_sec_word[t] = label(s_sec_box, &jost_16, COLOR_MUTED, 0);
        lv_obj_align(s_sec_word[t], LV_ALIGN_CENTER, t % 2 ? 84 : -84, t < 2 ? -8 : 31);
    }
    s_sec_line = dots_label(s_sec_box, &jost_14, COLOR_MUTED, 104, 200);

    /* tyres: the car from above, a pressure at each corner */
    s_ty_box = container(s_carview);
    lv_obj_set_size(s_ty_box, LV_PCT(100), LV_PCT(100));
    set_caps(caps_label(s_ty_box, -104, 140), "Tyres");
    lv_obj_t *body = container(s_ty_box);
    lv_obj_set_size(body, 64, 124);
    lv_obj_align(body, LV_ALIGN_CENTER, 0, 14);
    lv_obj_set_style_radius(body, 28, 0);
    lv_obj_set_style_border_width(body, 2, 0);
    lv_obj_set_style_border_color(body, COLOR_FAINT, 0);
    for (int t = 0; t < 4; t++) {
        s_ty_val[t] = label(s_ty_box, &jost_light_26, COLOR_TEXT, 0);
        lv_obj_align(s_ty_val[t], LV_ALIGN_CENTER, t % 2 ? 76 : -76, t < 2 ? -22 : 50);
    }
    lv_obj_t *bar = label(s_ty_box, &jost_14, COLOR_MUTED, 102);
    lv_label_set_text(bar, "bar");

    lv_obj_set_hidden(s_carview, true);
    lv_obj_set_hidden(s_chg_box, true);
    lv_obj_set_hidden(s_cl_box, true);
    lv_obj_set_hidden(s_sec_box, true);
    lv_obj_set_hidden(s_ty_box, true);
}

/* tenths as "21.5" or "-3.2" */
static void tenths_text(int v, char *buf, size_t n)
{
    lv_snprintf(buf, n, "%s%d.%d", v < 0 ? "-" : "", LV_ABS(v) / 10, LV_ABS(v) % 10);
}

static void car_update(void)
{
    const ui_car_t *k = &s_car;
    char buf[40];
    lv_obj_set_hidden(s_car_bolt, !k->charging);
    set_caps(s_car_state, k->state);
    if (k->has_range) lv_snprintf(buf, sizeof buf, "%d", k->range);     /* the range leads */
    else if (k->has_battery) lv_snprintf(buf, sizeof buf, "%d", k->battery);
    else lv_strlcpy(buf, "-", sizeof buf);
    set_text(s_car_num, buf);
    set_text(s_car_unit, k->has_range ? "km" : k->has_battery ? "%" : "");
    car_charge_line(k, buf, sizeof buf);
    set_text(s_car_line, buf);
    set_text(s_car_power, k->charging ? k->power : "");
    lv_obj_set_hidden(s_car_power, !k->charging);
    lv_obj_set_hidden(s_car_chips.row, k->charging);   /* the power big instead */
    if (!k->charging && !lv_obj_is_hidden(s_car_box)) chip_row_show(&s_car_chips, k);

    int fr = k->chargers ? k->charger[0].free : -1;
    if (fr >= 0) lv_snprintf(buf, sizeof buf, "%d", fr);
    else lv_strlcpy(buf, "-", sizeof buf);
    set_text(s_chg_value, buf);
    set_text(s_chg_name, k->name);
    lv_obj_set_hidden(s_bell, !k->has_wish);

    if (k->has_inside) tenths_text(k->inside, buf, sizeof buf);
    else lv_strlcpy(buf, "-", sizeof buf);
    set_text(s_cl_value, buf);
    set_text(s_cl_unit, "\xC2\xB0");
    set_text(s_cl_line, !k->has_climate ? "" : k->climate ? "Climate on" : "Climate off");
    set_color(s_cl_line, k->climate ? COLOR_ACCENT : COLOR_MUTED);
    if (k->has_outside) {
        char t[12];
        tenths_text(k->outside, t, sizeof t);
        lv_snprintf(buf, sizeof buf, "Outside %s\xC2\xB0", t);
    } else buf[0] = 0;
    set_text(s_cl_out, buf);

    bool secure = k->has_locked && k->locked && !k->open;
    set_text(s_sec_icon, k->has_locked && !k->locked ? ICON_LOCK_OPEN : ICON_LOCK);
    set_color(s_sec_icon, !k->has_locked ? COLOR_FAINT : secure ? COLOR_ACCENT : COLOR_LIMIT);
    for (int t = 0; t < 4; t++) {
        set_text(s_sec_word[t], k->door[t] < 0 ? "-" : k->door[t] ? "Open" : "Closed");
        set_color(s_sec_word[t], k->door[t] > 0 ? COLOR_LIMIT : COLOR_MUTED);
    }
    /* below: what is open that the picture does not show, else the lock and sentry */
    char line[48] = "";
    size_t len = 0;
    if (k->open & UI_OPEN_WINDOWS) len = lv_strlcpy(line, "Windows open", sizeof line);
    else {
        if (k->has_locked) len = lv_strlcpy(line, k->locked ? "Locked" : "Unlocked", sizeof line);
        if (k->has_sentry && k->sentry && len < sizeof line)
            lv_snprintf(line + len, sizeof line - len, "%sSentry on", len ? " \xC2\xB7 " : "");
    }
    set_text(s_sec_line, line);
    set_color(s_sec_line, (k->open & UI_OPEN_WINDOWS) || (k->has_locked && !k->locked) ? COLOR_LIMIT : COLOR_MUTED);

    for (int t = 0; t < 4; t++) {
        if (k->tyre[t] >= 0) tenths_text(k->tyre[t], buf, sizeof buf);
        else lv_strlcpy(buf, "-", sizeof buf);
        set_text(s_ty_val[t], buf);
        set_color(s_ty_val[t], k->tyre_low[t] ? COLOR_LIMIT : COLOR_TEXT);
    }
    bool on = k->has_wish && k->wish;
    lv_obj_set_style_bg_color(s_bell, on ? COLOR_ACCENT : lv_color_black(), 0);
    lv_obj_set_style_border_color(s_bell, on ? COLOR_ACCENT : COLOR_FAINT, 0);
    set_color(s_bell_icon, on ? COLOR_ON_ACC : COLOR_MUTED);
    set_text(s_bell_icon, on ? ICON_BELL_ON : ICON_BELL_OFF);
}

void ui_set_car(const ui_car_t *c)
{
    bool ring = s_car.battery != c->battery || s_car.limit != c->limit
             || s_car.has_battery != c->has_battery || s_car.has_limit != c->has_limit
             || s_car.chargers != c->chargers || memcmp(s_car.charger, c->charger, sizeof c->charger)
             || s_car.has_inside != c->has_inside || s_car.inside != c->inside
             || s_car.has_outside != c->has_outside || s_car.outside != c->outside || s_car.climate != c->climate
             || s_car.has_locked != c->has_locked || s_car.locked != c->locked || s_car.open != c->open
             || s_car.charging != c->charging || memcmp(s_car.door, c->door, sizeof c->door)
             || memcmp(s_car.tyre, c->tyre, sizeof c->tyre) || memcmp(s_car.tyre_low, c->tyre_low, sizeof c->tyre_low);
    bool doors = memcmp(s_car.door, c->door, sizeof c->door) != 0;
    s_car = *c;
    car_update();
    cover_car_update();
    if (ring) lv_obj_invalidate(s_car_ring);
    if (doors) lv_obj_invalidate(s_sec_car);
    pulse_update();
}

void ui_show_car(int page)
{
    page = LV_CLAMP(0, page, UI_CAR_PAGES - 1);
    if (page != s_car_page) lv_obj_invalidate(s_car_ring);
    s_car_page = page;
    lv_obj_set_hidden(s_car_box, page != UI_CAR_CAR);
    lv_obj_set_hidden(s_chg_box, page != UI_CAR_CHARGERS);
    lv_obj_set_hidden(s_cl_box, page != UI_CAR_CLIMATE);
    lv_obj_set_hidden(s_sec_box, page != UI_CAR_SECURITY);
    lv_obj_set_hidden(s_ty_box, page != UI_CAR_TYRES);
    if (lv_obj_is_hidden(s_carview)) show_view(s_carview);
    car_update();
    pulse_update();
}

/* what pulses now, if anything: the car page's ring, or the car's cover */
static bool pulse_target(lv_obj_t **obj, const lv_point_t **in, const lv_point_t **out, int *a, int *b)
{
    if (!lv_obj_is_hidden(s_carview) && s_car_page == UI_CAR_CAR) {
        *obj = s_car_ring; *in = s_cr_in; *out = s_cr_out;
        return car_stretch(a, b);
    }
    if (!lv_obj_is_hidden(s_home) && s_cv.look == UI_COVER_RING && s_cv.pulse) {
        *obj = s_cv_ring; *in = s_tick_in; *out = s_tick_out;
        *a = cover_ticks(s_cv.on);
        *b = cover_ticks(LV_MAX(s_cv.on, s_cv.dim));
        if (s_cv.mark >= 0) *b = LV_MIN(*b, (s_cv.mark * (DIAL_TICKS - 1) + 500) / 1000);   /* the white one stays */
        return *b > *a;
    }
    return false;
}

/* the bell, if it is on screen and p is on it */
static bool bell_hit(const lv_point_t *p)
{
    if (lv_obj_is_hidden(s_carview) || s_car_page != UI_CAR_CHARGERS || lv_obj_is_hidden(s_bell)) return false;
    lv_area_t a;
    lv_obj_get_coords(s_bell, &a);
    int dx = p->x - (a.x1 + a.x2) / 2, dy = p->y - (a.y1 + a.y2) / 2, r = CAR_BELL / 2 + 12;   /* a finger's slack */
    return dx * dx + dy * dy <= r * r;
}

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
#define MENU_LABELS  8                    /* more segments than this: icons only */

static lv_obj_t *s_m_icon[UI_MENU_LIMIT], *s_m_label[UI_MENU_LIMIT];
static ui_menu_item_t s_m_items[UI_MENU_LIMIT];  /* [0] = Settings, then the devices */
static int s_m_count, s_m_hover = -1;
static bool s_menu_wanted;               /* long press, the finger still down: on_menu waits */

static float deg360(float d) { return d >= 360.0f ? d - 360.0f : d < 0 ? d + 360.0f : d; }  /* |d| < 720 */
static float seg_center_deg(int k) { return 90.0f + 360.0f * (float)k / (float)s_m_count; }

/* The ring's centre, absolute. It is centred on the full-screen menu, so this is known without
 * a layout pass: the menu is built in the app task, whose stack is small, and the finger's next
 * PRESSING event hit-tests against it before LVGL has laid the menu out. (c.x1 + c.x2) / 2 of
 * the laid-out ring, for its even size. */
static void menu_center(int *cx, int *cy)
{
    lv_display_t *d = lv_obj_get_display(s_menu);
    *cx = (lv_display_get_horizontal_resolution(d) - 1) / 2;
    *cy = (lv_display_get_vertical_resolution(d) - 1) / 2;
}

static void seg_area(int k, lv_area_t *a)   /* bounding box of segment k, absolute */
{
    int cx, cy;
    menu_center(&cx, &cy);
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
        set_text(s_m_title, "");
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

void (*ui_hover_trace)(int k, const char *label);   /* the console's touchlog */

static void menu_hover(int k)
{
    if (k == s_m_hover) return;
    if (ui_hover_trace) ui_hover_trace(k, k >= 0 ? s_m_items[k].label : "-");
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
    int cx, cy;
    menu_center(&cx, &cy);
    int dx = p->x - cx, dy = p->y - cy;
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
    case UI_ICON_ENERGY:   return ICON_BOLT;
    case UI_ICON_RADAR:    return ICON_RADAR;
    case UI_ICON_CAR:      return ICON_CAR;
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

bool ui_menu_show(const ui_menu_item_t *items, int count)
{
    if (!s_menu_wanted) return false;
    menu_close();
    if (count > UI_MENU_LIMIT - 1) count = UI_MENU_LIMIT - 1;
    s_m_items[0] = (ui_menu_item_t){ .id = UI_MENU_SETTINGS, .icon = UI_ICON_SETTINGS, .label = "Settings" };
    for (int i = 0; i < count; i++) s_m_items[i + 1] = items[i];
    s_m_count = count + 1;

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
    bool labels = s_m_count <= MENU_LABELS;
    for (int k = 0; k < s_m_count; k++) {
        float rad = seg_center_deg(k) * (float)M_PI / 180.0f;
        int x = (int)lroundf(r_mid * cosf(rad)), y = (int)lroundf(r_mid * sinf(rad));
        s_m_icon[k] = label(s_menu, &icons_26, COLOR_TEXT, labels ? y - 10 : y);
        lv_obj_set_x(s_m_icon[k], x);
        lv_label_set_text(s_m_icon[k], icon_text(s_m_items[k].icon));
        s_m_label[k] = dots_label(s_menu, &jost_14, COLOR_TEXT, y + 16, 84);
        lv_obj_set_x(s_m_label[k], x);
        lv_label_set_text(s_m_label[k], s_m_items[k].label);
        lv_obj_set_hidden(s_m_label[k], !labels);
        menu_item_style(k, false);
    }
    s_m_title = caps_label(s_menu, 0, 140);
    s_m_value = label(s_menu, &jost_light_44, COLOR_ACCENT, 2);
    s_m_state = dots_label(s_menu, &jost_14, COLOR_MUTED, 38, 140);
    s_m_hover = -1;
    menu_center_update();
    return true;                         /* laid out by LVGL before it draws; menu_hit needs none */
}

void ui_menu_request(void) { s_menu_wanted = true; }

void ui_menu_cancel(void)
{
    s_menu_wanted = false;
    menu_close();
}

static void settings_open_now(void);
static void menu_release(void)
{
    int k = s_m_hover;
    ui_menu_item_t it = k >= 0 ? s_m_items[k] : (ui_menu_item_t){ .id = -1 };
    menu_close();
    if (k < 0) return;
    if (it.id == UI_MENU_SETTINGS) settings_open_now();   /* the LVGL task: at once */
    else if (s_cb && s_cb->on_menu_pick) s_cb->on_menu_pick(it.id);
}

/* ------------------------------------------------------------ status line ----
 * Bottom centre, in the dial's open gap: Bluetooth and battery. A status text replaces it
 * for a few seconds. On the main screen above home and the dial; the menu covers it. */
#define STATUS_Y      140
#define STATUS_SHOW_MS 4000

static lv_obj_t *s_info, *s_link, *s_batt_icon, *s_batt, *s_status, *s_fps;
static lv_timer_t *s_status_timer;

/* Off on the screens with a ring of their own; a status text shows instead. */
static void info_update(void)
{
    bool status = lv_label_get_text(s_status)[0] != 0;
    lv_obj_set_hidden(s_info, status || !lv_obj_is_hidden(s_covview) || !lv_obj_is_hidden(s_enview)
                             || !lv_obj_is_hidden(s_carview));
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

void ui_set_fps(const char *text)
{
    if (s_fps) set_text(s_fps, ui_fps_wanted() ? text : "");   /* not before ui_create(): radar, update mode */
}

void ui_set_link(ui_link_t state)
{
    lv_obj_set_hidden(s_link, state == UI_LINK_NONE);
    set_color(s_link, state == UI_LINK_UP ? COLOR_ACCENT : COLOR_FAINT);
    set_color(s_d_name, state == UI_LINK_DOWN ? COLOR_MUTED : COLOR_TEXT);
}

void ui_set_battery(int soc, bool usb, bool charging)
{
    if (soc != s_cv_soc) {
        s_cv_soc = soc;
        cover_knob_update();
    }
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
/* A swipe: the finger went sideways this far before the long press, and more sideways than up
 * or down. It is no tap and opens no menu; on home it changes the room (on_swipe). */
#define SWIPE_PX 48
static lv_point_t s_press_at;
static int s_swipe;                      /* this press: 0, or +1 (to the left) / -1 */

static void tap_cb(lv_event_t *e)
{
    if (s_menu || !s_cb || s_swipe) return;
    /* the whole screen is the button: on the curtains and lights a press does what a ring did */
    if (s_cb->on_wish) {
        lv_point_t p;
        lv_indev_get_point(lv_indev_active(), &p);
        if (bell_hit(&p)) { s_cb->on_wish(); return; }
    }
    if (s_cb->on_tap) s_cb->on_tap();
}

static void press_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        lv_indev_get_point(lv_indev_active(), &s_press_at);
        s_swipe = 0;
        return;
    }
    if (code == LV_EVENT_PRESSING && !s_menu && !s_menu_wanted && !s_swipe) {
        lv_point_t p;
        lv_indev_get_point(lv_indev_active(), &p);
        int dx = p.x - s_press_at.x, dy = p.y - s_press_at.y;
        if (LV_ABS(dx) >= SWIPE_PX && LV_ABS(dx) > 2 * LV_ABS(dy)) s_swipe = dx < 0 ? 1 : -1;
    }
    if (code == LV_EVENT_RELEASED && s_swipe && !s_menu) {
        if (s_cb && s_cb->on_swipe) s_cb->on_swipe(s_swipe);
        return;                              /* s_swipe stays set: the click after it is no tap */
    }
    if (code == LV_EVENT_LONG_PRESSED) {
        if (s_menu || !s_cb || s_swipe) return;
        if (ui_view() != UI_VIEW_HOME && s_cb->on_back) {   /* away from home: back home */
            s_cb->on_back();
            return;
        }
        if (!s_cb->on_menu) return;
        s_menu_wanted = true;                /* the app task answers with ui_menu_show() */
        s_cb->on_menu();
        return;
    }
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) s_menu_wanted = false;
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
        if (!s_dbg_fps) set_text(s_fps, "");
        ui_set_status("stress test off");
    }
}

bool ui_stress_running(void) { return s_stress; }

ui_view_t ui_view(void)
{
    if (lv_screen_active() != s_main_scr) return UI_VIEW_OTHER;
    if (s_menu) return UI_VIEW_MENU;
    if (!lv_obj_is_hidden(s_dialview)) return UI_VIEW_DIAL;
    if (!lv_obj_is_hidden(s_enview)) return UI_VIEW_ENERGY;
    if (!lv_obj_is_hidden(s_carview)) return UI_VIEW_CAR;
    return lv_obj_is_hidden(s_covview) ? UI_VIEW_HOME : UI_VIEW_COVERS;
}

void ui_wake(void)
{
    s_menu_wanted = false;
    menu_close();                            /* the screen behind it stays */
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
    s_d_name = dots_label(s_dialview, &jost_20, COLOR_TEXT, -70, 230);
    number_row(s_dialview, -2, &s_d_value, &s_d_unit);
    s_d_state = dots_label(s_dialview, &jost_16, COLOR_ACCENT, 58, 220);
    lv_obj_set_hidden(s_dialview, true);
    covers_create(s_body);
    energy_create(s_body);
    car_create(s_body);

    status_create(s_body);

    /* Tap: home <-> a category; a swipe: the next room; long press: the menu, which follows the
     * same finger. */
    lv_obj_set_clickable(scr, true);
    lv_obj_add_event_cb(scr, tap_cb, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(scr, press_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(scr, press_cb, LV_EVENT_LONG_PRESSED, NULL);
    lv_obj_add_event_cb(scr, press_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(scr, press_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(scr, press_cb, LV_EVENT_PRESS_LOST, NULL);
    dial_update();
}

/* ------------------------------------------------------------------ lists ----
 * Settings and its Debug page: a column of big pills, any number of them. The knob moves the
 * lit one, which scrolls to the middle of the round screen; a finger scrolls too (the pill
 * that stops in the middle is lit) and a tap picks one. One list screen is open at a time
 * (s_set_scr): Debug replaces Settings and its Back brings Settings back. */
#define LIST_ITEM_W   228
#define LIST_ITEM_H   56
#define LIST_GAP      10
#define LIST_SCROLL_MS 120

typedef struct {
    const char *text;                     /* fixed text, or ... */
    const char *(*label)(void);           /* ... the current one ("Haptics on") */
    void (*pick)(void);
    bool back;                            /* outlined, muted: leaves the list */
} list_item_t;

static const char *s_list_name;           /* ui_screen_name(): "settings", "debug" */
static lv_obj_t *s_list;                  /* the scrolling column; child 0 is the title */
static const list_item_t *s_list_items;
static int s_list_n, s_list_sel = -1;

static lv_obj_t *list_button(int i) { return lv_obj_get_child(s_list, i + 1); }

static void list_style(int i, bool lit)
{
    lv_obj_t *b = list_button(i);
    bool back = s_list_items[i].back;
    lv_obj_set_style_bg_color(b, lit ? COLOR_ACCENT : back ? lv_color_black() : COLOR_BUTTON, 0);
    lv_obj_set_style_border_width(b, back && !lit ? 1 : 0, 0);
    lv_obj_set_style_text_color(lv_obj_get_child(b, 0),
                                lit ? COLOR_ON_ACC : back ? COLOR_MUTED : COLOR_TEXT, 0);
}

static void list_refresh(void)            /* the toggles' texts */
{
    for (int i = 0; i < s_list_n; i++)
        if (s_list_items[i].label) set_text(lv_obj_get_child(list_button(i), 0), s_list_items[i].label());
}

static void list_scroll_exec(void *obj, int32_t y) { lv_obj_scroll_to_y((lv_obj_t *)obj, y, LV_ANIM_OFF); }

/* light pill i; scroll: bring it to the middle (the knob), or leave the scroll alone (a finger) */
static void list_select(int i, bool scroll, lv_anim_enable_t anim)
{
    if (i == s_list_sel && !scroll) return;
    if (s_list_sel >= 0 && s_list_sel != i) list_style(s_list_sel, false);
    s_list_sel = i;
    list_style(i, true);
    if (!scroll) return;
    lv_obj_t *b = list_button(i);
    int32_t y = lv_obj_get_style_pad_top(s_list, 0) + lv_obj_get_y(b) + LIST_ITEM_H / 2 - lv_obj_get_height(s_list) / 2;
    int32_t max = lv_obj_get_scroll_y(s_list) + lv_obj_get_scroll_bottom(s_list);
    y = y < 0 ? 0 : y > max ? max : y;
    lv_anim_delete(s_list, list_scroll_exec);
    if (!anim) { lv_obj_scroll_to_y(s_list, y, LV_ANIM_OFF); return; }
    /* LVGL's own scroll animation takes 200-400 ms: too slow to follow a knob */
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_list);
    lv_anim_set_exec_cb(&a, list_scroll_exec);
    lv_anim_set_values(&a, lv_obj_get_scroll_y(s_list), y);
    lv_anim_set_duration(&a, LIST_SCROLL_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

/* a finger scrolled the list: light the pill nearest the middle */
static void list_scrolled_cb(lv_event_t *e)
{
    if (lv_anim_get(s_list, list_scroll_exec)) return;   /* the knob's own scroll */
    lv_area_t c;
    lv_obj_get_coords(s_list, &c);
    int32_t mid = (c.y1 + c.y2) / 2, best = INT32_MAX;
    int k = s_list_sel;
    for (int i = 0; i < s_list_n; i++) {
        lv_area_t a;
        lv_obj_get_coords(list_button(i), &a);
        int32_t d = LV_ABS((a.y1 + a.y2) / 2 - mid);
        if (d < best) { best = d; k = i; }
    }
    if (k >= 0) list_select(k, false, LV_ANIM_OFF);
}

static void list_click_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    const list_item_t *items = s_list_items;
    list_select(i, false, LV_ANIM_OFF);
    items[i].pick();                      /* may close the list or open another */
    if (s_list && s_list_items == items) list_refresh();
}

static void list_close(void)
{
    cover_knob_update();                  /* Debug may have changed */
    s_list = NULL;
    s_list_items = NULL;
    s_list_n = 0;
    s_list_sel = -1;
    screen_close(&s_set_scr);
}

/* Builds the list screen and shows it, in place of the open one (deleted once its event is over). */
static void list_open(const char *name, const char *title, const list_item_t *items, int n, int sel)
{
    lv_obj_t *old = s_set_scr;
    s_set_scr = screen_new();
    s_list_name = name;
    s_list_items = items;
    s_list_n = n;
    s_list_sel = -1;

    s_list = lv_obj_create(s_set_scr);
    lv_obj_remove_style_all(s_list);
    lv_obj_set_size(s_list, LV_PCT(100), LV_PCT(100));
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_list, LIST_GAP, 0);
    int32_t half = lv_display_get_vertical_resolution(NULL) / 2 - LIST_ITEM_H / 2;
    lv_obj_set_style_pad_bottom(s_list, half, 0);   /* the first and last pills reach the middle too */
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scroll_snap_y(s_list, LV_SCROLL_SNAP_CENTER);
    lv_obj_set_scroll_elastic(s_list, false);
    lv_obj_add_event_cb(s_list, list_scrolled_cb, LV_EVENT_SCROLL_END, NULL);

    lv_obj_t *t = lv_label_create(s_list);
    lv_obj_set_style_text_font(t, &jost_medium_14, 0);
    lv_obj_set_style_text_color(t, COLOR_MUTED, 0);
    lv_obj_set_style_text_letter_space(t, 3, 0);
    lv_obj_set_snappable(t, false);
    lv_label_set_text(t, title);

    for (int i = 0; i < n; i++) {
        lv_obj_t *b = lv_button_create(s_list);
        lv_obj_set_size(b, LIST_ITEM_W, LIST_ITEM_H);
        lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);  /* a shadow costs CPU on every redraw */
        lv_obj_set_style_border_color(b, COLOR_OFF, 0);
        lv_obj_set_style_bg_color(b, COLOR_OFF, LV_STATE_PRESSED);
        lv_obj_add_event_cb(b, list_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *l = lv_label_create(b);
        lv_obj_set_style_text_font(l, &jost_20, 0);
        lv_label_set_text(l, items[i].label ? items[i].label() : items[i].text);
        lv_obj_center(l);
        list_style(i, false);
    }
    lv_obj_update_layout(s_list);
    lv_obj_set_style_pad_top(s_list, half - LIST_GAP - lv_obj_get_height(t), 0);   /* the title just above the first */
    lv_obj_update_layout(s_list);
    list_select(sel < 0 ? 0 : sel >= n ? n - 1 : sel, true, LV_ANIM_OFF);
    lv_screen_load(s_set_scr);
    if (old) lv_obj_delete_async(old);
}

/* the knob on a list: the next or previous pill */
static ui_knob_t list_knob(int delta)
{
    int i = s_list_sel + (delta > 0 ? 1 : -1);
    if (i < 0 || i >= s_list_n) return UI_KNOB_LIMIT;
    list_select(i, true, LV_ANIM_ON);
    return UI_KNOB_MOVED;
}

/* --------------------------------------------------------------- settings ---- */
static void set_close(void) { list_close(); }
static void set_back(void) { set_close(); }
static void set_net(void) { set_close(); ui_open_network(false); }
static void set_usb(void) { set_close(); ui_open_usb_drive(); }
static void set_disp(void) { set_close(); ui_open_display(); }
static void feel_list_open(int sel);
static void set_feel(void) { feel_list_open(0); }
static void set_update(void)
{
    if (s_cb && s_cb->on_update) s_cb->on_update();     /* restarts: the screen stays till then */
    else ui_set_status("no updates in this build");
}
static void set_haptics(void) { if (s_cb && s_cb->toggle_haptics) s_cb->toggle_haptics(); }
static const char *set_haptics_text(void)
{
    return s_cb && s_cb->haptics_on && s_cb->haptics_on() ? "Haptics on" : "Haptics off";
}
static void set_rooms(void) { if (s_cb && s_cb->toggle_rooms) s_cb->toggle_rooms(); }
static const char *set_rooms_text(void)
{
    return !s_cb || !s_cb->rooms_on || s_cb->rooms_on() ? "Room names on" : "Room names off";
}
static void set_wake(void) { if (s_cb && s_cb->toggle_wake_home) s_cb->toggle_wake_home(); }
static const char *set_wake_text(void)
{
    return s_cb && s_cb->wake_home_on && s_cb->wake_home_on() ? "After sleep: home" : "After sleep: last screen";
}
static void debug_open_now(void);
static void set_debug(void) { debug_open_now(); }   /* the LVGL task: at once */

#define SET_FEEL_ROW  2
#define SET_DEBUG_ROW 8
static const list_item_t SET_ITEMS[] = {
    { "Wi-Fi & setup", NULL, set_net, false },
    { "Display",       NULL, set_disp, false },
    { "Knob feel",     NULL, set_feel, false },      /* SET_FEEL_ROW */
    { "USB drive",     NULL, set_usb, false },
    { NULL, set_haptics_text, set_haptics, false },
    { NULL, set_rooms_text, set_rooms, false },
    { NULL, set_wake_text, set_wake, false },
    { "Update",        NULL, set_update, false },
    { "Debug",         NULL, set_debug, false },     /* SET_DEBUG_ROW */
    { "Back",          NULL, set_back, true },
};

static void settings_open_now(void)
{
    if (s_set_scr) return;
    list_open("settings", "SETTINGS", SET_ITEMS, sizeof SET_ITEMS / sizeof SET_ITEMS[0], 0);
}

/* list_open lays the list out (lv_obj_update_layout) to scroll to its pill: that needs the
 * LVGL task's stack, not the app task's or the console's, so other tasks hand it over. The
 * async call runs before the next frame is drawn. */
static void settings_open_cb(void *unused) { (void)unused; settings_open_now(); }
void ui_open_settings(void)
{
    if (lv_async_call(settings_open_cb, NULL) != LV_RESULT_OK) settings_open_now();
}

/* ------------------------------------------------------------------ debug ----
 * What is not for everyday use: the fps counter (on screen and once a second in the log), the
 * full-screen stress test, and the console's touch log. All off at every start. */
static void dbg_back(void)
{
    list_open("settings", "SETTINGS", SET_ITEMS, sizeof SET_ITEMS / sizeof SET_ITEMS[0], SET_DEBUG_ROW);
}
static void dbg_fps(void)
{
    s_dbg_fps = !s_dbg_fps;
    if (!s_dbg_fps && !s_stress) set_text(s_fps, "");
}
static const char *dbg_fps_text(void) { return s_dbg_fps ? "FPS counter on" : "FPS counter off"; }
static void dbg_stress(void) { set_close(); stress_toggle(); }   /* it runs on the main screen */
static const char *dbg_stress_text(void) { return s_stress ? "Stress test on" : "Stress test off"; }
static void dbg_touch(void) { if (s_cb && s_cb->touch_log) s_cb->touch_log(true); }
static const char *dbg_touch_text(void)
{
    return s_cb && s_cb->touch_log && s_cb->touch_log(false) ? "Touch log on" : "Touch log off";
}

static void dbg_demo(void)
{
    if (!s_cb || !s_cb->toggle_demo) return;
    ui_set_status(s_cb->toggle_demo() ? "demo: nothing goes to Home Assistant" : "back to Home Assistant");
}
static const char *dbg_demo_text(void)
{
    return s_cb && s_cb->demo_on && s_cb->demo_on() ? "Demo mode on" : "Demo mode off";
}

static const list_item_t DBG_ITEMS[] = {
    { NULL, dbg_demo_text,   dbg_demo, false },
    { NULL, dbg_fps_text,    dbg_fps, false },
    { NULL, dbg_stress_text, dbg_stress, false },
    { NULL, dbg_touch_text,  dbg_touch, false },     /* last but Back: left out without a console */
    { "Back",  NULL,         dbg_back, true },
};

static void debug_open_now(void)
{
    static list_item_t items[sizeof DBG_ITEMS / sizeof DBG_ITEMS[0]];
    int n = 0;
    for (size_t i = 0; i < sizeof DBG_ITEMS / sizeof DBG_ITEMS[0]; i++)
        if (DBG_ITEMS[i].pick != dbg_touch || (s_cb && s_cb->touch_log)) items[n++] = DBG_ITEMS[i];
    list_open("debug", "DEBUG", items, n, 0);
}

static void debug_open_cb(void *unused) { (void)unused; debug_open_now(); }
void ui_open_debug(void)                     /* from another task: as ui_open_settings */
{
    if (lv_async_call(debug_open_cb, NULL) != LV_RESULT_OK) debug_open_now();
}

bool ui_fps_wanted(void) { return s_dbg_fps || s_stress; }

const char *ui_list_lit(void)
{
    if (!s_list || s_list_sel < 0) return NULL;
    return lv_label_get_text(lv_obj_get_child(list_button(s_list_sel), 0));
}

/* -------------------------------------------------------------- knob feel ----
 * feel.h's tunables, a pill each ("Send after 300 ms"); a tap opens it to turn. Values are in
 * use as they change; leaving saves them (feel_save). Try it: the playground, a dial that
 * sends nothing, to feel them. */
#define FEEL_TRY_ROW FEEL_N

static int s_feel_id;                       /* the value on the Knob feel screen */
static int s_play_back = -1;                /* where Try it returns: the value's screen, or -1 the list */

static void feel_text(char *buf, size_t n, int id, int v, bool name)
{
    const feel_param_t *p = &feel_params[id];
    if (p->can_off && !v) lv_snprintf(buf, n, "%s%soff", name ? p->name : "", name ? " " : "");
    else lv_snprintf(buf, n, "%s%s%d%s%s", name ? p->name : "", name ? " " : "", v,
                     strcmp(p->unit, "/s") ? " " : "", p->unit);
}

static void feel_save(void) { if (s_cb && s_cb->feel_save) s_cb->feel_save(); }

/* the list's screen, once a screen opened from it is loaded: gone after this event */
static void list_drop(lv_obj_t *old)
{
    if (!old) return;
    s_list = NULL;
    s_list_items = NULL;
    s_list_n = 0;
    s_list_sel = -1;
    s_set_scr = NULL;
    lv_obj_delete_async(old);
}
static void feel_open(int id);
static void play_open(int back);

#define FEEL_ROW(i)                                                                     \
    static const char *feel_label_##i(void)                                             \
    {                                                                                   \
        static char b[40];                                                              \
        feel_text(b, sizeof b, i, feel_get(i), true);                                   \
        return b;                                                                       \
    }                                                                                   \
    static void feel_pick_##i(void) { feel_open(i); }
FEEL_ROW(0) FEEL_ROW(1) FEEL_ROW(2) FEEL_ROW(3) FEEL_ROW(4) FEEL_ROW(5)
_Static_assert(FEEL_N == 6, "a FEEL_ROW per value");

static void feel_try(void) { play_open(-1); }
static void feel_reset(void)
{
    uint16_t d[FEEL_N];
    feel_defaults(d);
    feel_set_all(d);
    ui_set_status("knob feel: the defaults");
}
static void feel_back(void)
{
    feel_save();
    list_open("settings", "SETTINGS", SET_ITEMS, sizeof SET_ITEMS / sizeof SET_ITEMS[0], SET_FEEL_ROW);
}

static const list_item_t FEEL_ITEMS[] = {
    { NULL, feel_label_0, feel_pick_0, false },
    { NULL, feel_label_1, feel_pick_1, false },
    { NULL, feel_label_2, feel_pick_2, false },
    { NULL, feel_label_3, feel_pick_3, false },
    { NULL, feel_label_4, feel_pick_4, false },
    { NULL, feel_label_5, feel_pick_5, false },
    { "Try it",   NULL, feel_try, false },        /* FEEL_TRY_ROW */
    { "Defaults", NULL, feel_reset, false },
    { "Back",     NULL, feel_back, true },
};

static void feel_list_open(int sel)
{
    list_open("feel", "KNOB FEEL", FEEL_ITEMS, sizeof FEEL_ITEMS / sizeof FEEL_ITEMS[0], sel);
}

/* the knob, the Knob feel list, a mode: open that, closing what is open (deleted after the event) */
static void feel_leave(lv_obj_t **scr, int sel)
{
    lv_obj_t *old = *scr;
    *scr = NULL;
    feel_list_open(sel);                     /* loads its screen */
    if (old) lv_obj_delete_async(old);
}

/* one value: big, with what it does and its default; the knob changes it, in use at once */
static lv_obj_t *s_feel_num, *s_feel_unit, *s_feel_title, *s_feel_help, *s_feel_def;

static void feel_update(void)
{
    const feel_param_t *p = &feel_params[s_feel_id];
    int v = feel_get(s_feel_id);
    char b[40];
    set_caps(s_feel_title, p->name);
    if (p->can_off && !v) { set_text(s_feel_num, "Off"); set_text(s_feel_unit, ""); }
    else {
        lv_snprintf(b, sizeof b, "%d", v);
        set_text(s_feel_num, b);
        set_text(s_feel_unit, p->unit);
    }
    set_text(s_feel_help, p->help);
    if (v == p->def) set_text(s_feel_def, "the default");
    else {
        feel_text(b, sizeof b, s_feel_id, p->def, false);
        char d[48];
        lv_snprintf(d, sizeof d, "default %s", b);
        set_text(s_feel_def, d);
    }
}

static void feel_done_cb(lv_event_t *e) { feel_save(); feel_leave(&s_feel_scr, s_feel_id); }
static void feel_try_cb(lv_event_t *e)
{
    int id = s_feel_id;
    lv_obj_t *old = s_feel_scr;
    s_feel_scr = NULL;
    play_open(id);
    if (old) lv_obj_delete_async(old);
}

static void feel_open(int id)
{
    lv_obj_t *old = s_set_scr;               /* the list, if it came from there */
    s_feel_id = id;
    s_feel_scr = screen_new();
    s_feel_title = caps_label(s_feel_scr, -116, 220);
    number_row(s_feel_scr, -44, &s_feel_num, &s_feel_unit);
    s_feel_help = label(s_feel_scr, &jost_14, COLOR_MUTED, 18);
    lv_obj_set_width(s_feel_help, 250);
    lv_label_set_long_mode(s_feel_help, LV_LABEL_LONG_MODE_DOTS);
    s_feel_def = label(s_feel_scr, &jost_14, COLOR_FAINT, 38);
    lv_obj_t *t = pill(s_feel_scr, "Try it", 104, COLOR_BUTTON, feel_try_cb);
    lv_obj_align(t, LV_ALIGN_CENTER, -56, 84);
    lv_obj_t *done = pill(s_feel_scr, "Done", 104, COLOR_BUTTON, feel_done_cb);
    lv_obj_set_style_border_color(done, COLOR_OFF, 0);
    lv_obj_set_style_border_width(done, 1, 0);
    lv_obj_align(done, LV_ALIGN_CENTER, 56, 84);
    feel_update();
    lv_screen_load(s_feel_scr);
    list_drop(old);
}

static ui_knob_t feel_knob(int delta)
{
    int v = feel_get(s_feel_id), next = feel_step(s_feel_id, v, delta);
    if (next == v) return UI_KNOB_LIMIT;
    feel_set(s_feel_id, next);
    feel_update();
    return UI_KNOB_MOVED;
}

/* ---------------------------------------------------------------- try it ----
 * The app turns it (app.c, play_turn): a value like a real dial's, its step and speed while
 * turning, and what would go out once the knob rests, after how many detents. A tick under
 * the bar marks the value that went out. The pill changes what it imitates. */
static const struct { const char *name, *unit; int steps; bool cover; } PLAY_KINDS[] = {
    { "Light", "%", 100, false }, { "Curtain", "%", 100, true }, { "Fine", "", 1000, false },
};
#define PLAY_KINDS_N ((int)(sizeof PLAY_KINDS / sizeof PLAY_KINDS[0]))
#define PLAY_BAR_W 220
static lv_obj_t *s_play_num, *s_play_unit, *s_play_bar, *s_play_mark, *s_play_speed, *s_play_sent,
                *s_play_how, *s_play_kind;
static int s_play_kind_i, s_play_gen_ui;

bool ui_play_active(ui_play_mode_t *m)
{
    if (!s_play_scr || lv_screen_active() != s_play_scr) return false;
    m->gen = s_play_gen_ui;
    m->steps = PLAY_KINDS[s_play_kind_i].steps;
    m->cover = PLAY_KINDS[s_play_kind_i].cover;
    return true;
}

void ui_play_show(const ui_play_t *p)
{
    if (!s_play_scr) return;
    int steps = PLAY_KINDS[s_play_kind_i].steps;
    char b[64];
    lv_snprintf(b, sizeof b, "%d", p->value);
    set_text(s_play_num, b);
    lv_bar_set_range(s_play_bar, 0, steps);
    lv_bar_set_value(s_play_bar, p->value, LV_ANIM_OFF);
    lv_obj_set_hidden(s_play_mark, p->sent < 0);
    if (p->sent >= 0)
        lv_obj_align(s_play_mark, LV_ALIGN_CENTER, (p->sent * PLAY_BAR_W) / steps - PLAY_BAR_W / 2, -6);
    if (p->waiting) {
        if (p->step > 1 || p->rate) lv_snprintf(b, sizeof b, "\xC3\x97%d  \xC2\xB7  %d clicks/s", p->step, p->rate);
        else lv_snprintf(b, sizeof b, "\xC3\x97%d  \xC2\xB7  slow", p->step);
        set_text(s_play_speed, b);
        set_text(s_play_sent, "waiting for the knob to rest");
        set_color(s_play_sent, COLOR_MUTED);
        lv_snprintf(b, sizeof b, "%d click%s so far", p->clicks, p->clicks == 1 ? "" : "s");
        set_text(s_play_how, b);
    } else if (p->sent >= 0) {
        set_text(s_play_speed, "");
        lv_snprintf(b, sizeof b, "sent %d%s", p->sent, PLAY_KINDS[s_play_kind_i].unit);
        set_text(s_play_sent, b);
        set_color(s_play_sent, COLOR_ACCENT);
        lv_snprintf(b, sizeof b, "%d click%s in %d.%d s, sent %d ms later", p->clicks, p->clicks == 1 ? "" : "s",
                     p->turn_ms / 1000, p->turn_ms % 1000 / 100, p->wait_ms);
        set_text(s_play_how, b);
    }
}

static void play_reset(void)                 /* a new kind, or just opened: the middle, nothing sent */
{
    s_play_gen_ui++;
    set_text(lv_obj_get_child(s_play_kind, 0), PLAY_KINDS[s_play_kind_i].name);
    set_text(s_play_unit, PLAY_KINDS[s_play_kind_i].unit);
    ui_play_t p = { .value = PLAY_KINDS[s_play_kind_i].steps / 2, .sent = -1 };
    ui_play_show(&p);
    set_text(s_play_speed, "");
    set_text(s_play_sent, "turn the knob");
    set_color(s_play_sent, COLOR_MUTED);
    set_text(s_play_how, PLAY_KINDS[s_play_kind_i].cover ? "like a curtain: it waits longer" : "");
}

static void play_kind_cb(lv_event_t *e)
{
    s_play_kind_i = (s_play_kind_i + 1) % PLAY_KINDS_N;
    play_reset();
}

static void play_done_cb(lv_event_t *e)
{
    if (s_play_back < 0) { feel_leave(&s_play_scr, FEEL_TRY_ROW); return; }
    lv_obj_t *old = s_play_scr;
    s_play_scr = NULL;
    feel_open(s_play_back);
    if (old) lv_obj_delete_async(old);
}

static void play_open(int back)
{
    lv_obj_t *old = s_set_scr;               /* the list, if Try it came from there */
    s_play_back = back;
    s_play_scr = screen_new();
    lv_obj_t *title = caps_label(s_play_scr, -128, 200);
    lv_label_set_text(title, "TRY IT");
    number_row(s_play_scr, -62, &s_play_num, &s_play_unit);
    s_play_bar = lv_bar_create(s_play_scr);
    lv_obj_set_size(s_play_bar, PLAY_BAR_W, 6);
    lv_obj_set_style_bg_color(s_play_bar, COLOR_OFF, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_play_bar, COLOR_ACCENT, LV_PART_INDICATOR);
    lv_obj_align(s_play_bar, LV_ALIGN_CENTER, 0, -6);
    s_play_mark = container(s_play_scr);     /* the value that went out */
    lv_obj_set_size(s_play_mark, 3, 16);
    lv_obj_set_style_bg_opa(s_play_mark, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s_play_mark, COLOR_TEXT, 0);
    s_play_speed = label(s_play_scr, &jost_14, COLOR_MUTED, 24);
    s_play_sent = label(s_play_scr, &jost_16, COLOR_MUTED, 44);
    s_play_how = label(s_play_scr, &jost_14, COLOR_FAINT, 64);
    s_play_kind = pill(s_play_scr, "", 104, COLOR_BUTTON, play_kind_cb);
    lv_obj_align(s_play_kind, LV_ALIGN_CENTER, -56, 104);
    lv_obj_t *done = pill(s_play_scr, "Done", 104, COLOR_BUTTON, play_done_cb);
    lv_obj_set_style_border_color(done, COLOR_OFF, 0);
    lv_obj_set_style_border_width(done, 1, 0);
    lv_obj_align(done, LV_ALIGN_CENTER, 56, 104);
    play_reset();
    lv_screen_load(s_play_scr);
    list_drop(old);
}

/* ---------------------------------------------------------------- display ----
 * One big value and three choices under it: the knob changes the lit one. Rotation takes
 * effect at once (the whole screen turns), so the screen shows where "up" now is. Colours
 * shows the palette on this screen as the knob turns (its name in its accent, a dot per
 * palette); Done keeps it, and the knob restarts to build every screen in it. */
#define DISP_PICKS 3
static lv_obj_t *s_disp_num, *s_disp_unit, *s_disp_numrow, *s_disp_name, *s_disp_what,
                *s_disp_pick[DISP_PICKS], *s_disp_dots, *s_disp_dot[PALETTES];
static int s_disp_sel;                       /* 0 = brightness, 1 = rotation, 2 = colours */
static int s_disp_pal;                       /* the palette shown; the saved one until turned */

static void disp_update(void)
{
    int v = 0;
    if (s_cb && s_cb->brightness && s_disp_sel == 0) v = s_cb->brightness(0);
    if (s_cb && s_cb->rotation && s_disp_sel == 1) v = s_cb->rotation(0) * 90;
    char num[8];
    lv_snprintf(num, sizeof num, "%d", v);
    set_text(s_disp_num, num);
    set_text(s_disp_unit, s_disp_sel ? "\xC2\xB0" : "%");
    bool col = s_disp_sel == 2;
    lv_obj_set_hidden(s_disp_numrow, col);
    lv_obj_set_hidden(s_disp_name, !col);
    lv_obj_set_hidden(s_disp_dots, !col);
    set_text(s_disp_name, palette_all[s_disp_pal].name);
    set_color(s_disp_name, COLOR_ACCENT);
    bool changed = s_cb && s_cb->palette && s_disp_pal != s_cb->palette(-1);
    set_text(s_disp_what, s_disp_sel == 1 ? "turn to rotate" : !col ? "turn to change"
                          : changed ? "Done restarts to apply it" : "turn to choose");
    for (int i = 0; i < PALETTES; i++) {
        lv_obj_t *d = s_disp_dot[i];
        int sz = i == s_disp_pal ? 14 : 8;
        lv_obj_set_size(d, sz, sz);
        lv_obj_set_style_bg_color(d, lv_color_hex(palette_all[i].accent), 0);
        lv_obj_set_style_bg_opa(d, i == s_disp_pal ? LV_OPA_COVER : LV_OPA_60, 0);
    }
    for (int i = 0; i < DISP_PICKS; i++) {
        bool on = i == s_disp_sel;
        lv_obj_set_style_bg_color(s_disp_pick[i], on ? COLOR_ACCENT : COLOR_BUTTON, 0);
        lv_obj_set_style_text_color(lv_obj_get_child(s_disp_pick[i], 0), on ? COLOR_ON_ACC : COLOR_TEXT, 0);
    }
}

/* apply: Done with a new palette (the knob restarts); else the saved palette comes back */
static void disp_close_how(bool apply)
{
    int saved = s_cb && s_cb->palette ? s_cb->palette(-1) : palette_index();
    int chosen = s_disp_pal;
    screen_close(&s_disp_scr);
    if (chosen == saved) return;
    if (apply && s_cb && s_cb->palette) s_cb->palette(chosen);
    else palette_set(saved);
}
static void disp_close(void) { disp_close_how(false); }
static void disp_done_cb(lv_event_t *e) { disp_close_how(true); }
static void disp_pick_cb(lv_event_t *e)
{
    lv_obj_t *t = lv_event_get_target_obj(e);
    for (int i = 0; i < DISP_PICKS; i++)
        if (t == s_disp_pick[i]) s_disp_sel = i;
    disp_update();
}

void ui_open_display(void)
{
    if (s_disp_scr) return;
    s_disp_scr = screen_new();
    lv_obj_t *title = caps_label(s_disp_scr, -124, 200);
    lv_label_set_text(title, "DISPLAY");
    s_disp_numrow = number_row(s_disp_scr, -40, &s_disp_num, &s_disp_unit);
    s_disp_name = label(s_disp_scr, &jost_light_44, COLOR_ACCENT, -22);
    s_disp_dots = container(s_disp_scr);
    lv_obj_set_size(s_disp_dots, LV_SIZE_CONTENT, 14);
    lv_obj_set_flex_flow(s_disp_dots, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_disp_dots, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_disp_dots, 10, 0);
    lv_obj_align(s_disp_dots, LV_ALIGN_CENTER, 0, -82);
    for (int i = 0; i < PALETTES; i++) {
        s_disp_dot[i] = container(s_disp_dots);
        lv_obj_set_style_radius(s_disp_dot[i], LV_RADIUS_CIRCLE, 0);
    }
    s_disp_what = label(s_disp_scr, &jost_14, COLOR_MUTED, 18);
    static const char *const PICK[DISP_PICKS] = { "Brightness", "Rotation", "Colours" };
    for (int i = 0; i < DISP_PICKS; i++) {
        s_disp_pick[i] = pill(s_disp_scr, PICK[i], 98, COLOR_BUTTON, disp_pick_cb);
        lv_obj_align(s_disp_pick[i], LV_ALIGN_CENTER, (i - 1) * 102, 66);
    }
    lv_obj_t *done = pill(s_disp_scr, "Done", 104, COLOR_BUTTON, disp_done_cb);
    lv_obj_set_style_border_color(done, COLOR_OFF, 0);
    lv_obj_set_style_border_width(done, 1, 0);
    lv_obj_align(done, LV_ALIGN_CENTER, 0, 118);
    s_disp_sel = 0;
    s_disp_pal = palette_index();
    disp_update();
    lv_screen_load(s_disp_scr);
}

ui_knob_t ui_knob(int delta)
{
    if (s_set_scr && lv_screen_active() == s_set_scr) return list_knob(delta);
    if (s_feel_scr && lv_screen_active() == s_feel_scr) return feel_knob(delta);
    if (!s_disp_scr || lv_screen_active() != s_disp_scr || !s_cb) return UI_KNOB_NONE;
    int step = delta > 0 ? 1 : -1;
    if (s_disp_sel == 2) {
        if (!s_cb->palette) return UI_KNOB_NONE;
        s_disp_pal = (s_disp_pal + step + PALETTES) % PALETTES;   /* round and round */
        palette_set(s_disp_pal);             /* this screen shows it at once */
    } else if (s_disp_sel == 1) {
        if (!s_cb->rotation) return UI_KNOB_NONE;
        s_cb->rotation(step);                    /* round and round */
    } else {
        if (!s_cb->brightness) return UI_KNOB_NONE;
        int before = s_cb->brightness(0);
        if (s_cb->brightness(step) == before) return UI_KNOB_LIMIT;
    }
    disp_update();
    return UI_KNOB_MOVED;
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

/* Done/Skip restarts the knob: lwIP's task (tiT) can't be stopped once Wi-Fi has run, and a
 * restart is the only way to give its RAM back. Settings are already in flash. Leaving the
 * screen from the console (ui_close_screens) doesn't restart, so tests can cycle Wi-Fi. */
static void net_done_cb(lv_event_t *e)
{
    netcfg_stop();
    if (s_net_welcome && s_cb && s_cb->on_welcome_done) s_cb->on_welcome_done();
    s_net_welcome = false;
    if (s_net_timer) { lv_timer_delete(s_net_timer); s_net_timer = NULL; }
    lv_obj_set_hidden(s_net_qr, true);
    lv_obj_set_hidden(s_net_done, true);
    lv_obj_set_hidden(s_net_new, true);
    lv_obj_align(s_net_text, LV_ALIGN_CENTER, 0, 0);
    lv_label_set_text(s_net_text, "Restarting...");
    settings_request(SET_REQ_REBOOT);            /* the app task restarts in ~0.3 s */
}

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

/* ----------------------------------------------------------- update ----
 * The update mode's screen (ota.c): what it is doing, its progress round the whole screen (the
 * dial's stripes, a full circle from the top, clockwise), Install and Exit. The ring shows only
 * while it installs, when there are no buttons under it. */
static lv_obj_t *s_upd_scr, *s_upd_text, *s_upd_ring, *s_upd_install, *s_upd_exit;
static void (*s_upd_cb)(ui_update_button_t);
static lv_point_t s_upd_in[EN_RING_TICKS], s_upd_out[EN_RING_TICKS];   /* relative to the ring */
static int s_upd_on = -1;                       /* stripes lit, -1: none drawn yet */

static void upd_ring_draw_cb(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t c;
    lv_obj_get_coords(s_upd_ring, &c);
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.width = DIAL_W;
    d.round_start = d.round_end = 1;
    for (int i = 0; i < EN_RING_TICKS; i++) {
        d.color = i < s_upd_on ? COLOR_ACCENT : COLOR_OFF;
        d.p1.x = c.x1 + s_upd_in[i].x;  d.p1.y = c.y1 + s_upd_in[i].y;
        d.p2.x = c.x1 + s_upd_out[i].x; d.p2.y = c.y1 + s_upd_out[i].y;
        lv_draw_line(layer, &d);
    }
}

static void upd_ring_create(lv_obj_t *parent)
{
    const int size = 2 * DIAL_R_OUT + DIAL_W + 4;
    s_upd_ring = lv_obj_create(parent);
    lv_obj_remove_style_all(s_upd_ring);
    lv_obj_set_size(s_upd_ring, size, size);
    lv_obj_center(s_upd_ring);
    lv_obj_set_clickable(s_upd_ring, false);
    lv_obj_set_scrollable(s_upd_ring, false);
    const float cx = size / 2.0f;
    for (int i = 0; i < EN_RING_TICKS; i++) {
        float a = (270.0f + 360.0f * i / EN_RING_TICKS) * (float)M_PI / 180.0f;
        s_upd_in[i]  = (lv_point_t){ (int32_t)lroundf(cx + DIAL_R_IN * cosf(a)),  (int32_t)lroundf(cx + DIAL_R_IN * sinf(a)) };
        s_upd_out[i] = (lv_point_t){ (int32_t)lroundf(cx + DIAL_R_OUT * cosf(a)), (int32_t)lroundf(cx + DIAL_R_OUT * sinf(a)) };
    }
    lv_obj_add_event_cb(s_upd_ring, upd_ring_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
}

/* percent of the circle lit: only the stripes that change are sent */
static void upd_ring_set(int percent)
{
    int on = (LV_CLAMP(0, percent, 100) * EN_RING_TICKS + 50) / 100;
    if (on == s_upd_on) return;
    if (s_upd_on < 0) {
        lv_obj_invalidate(s_upd_ring);
    } else {
        lv_area_t c;
        lv_obj_get_coords(s_upd_ring, &c);
        const int pad = DIAL_W / 2 + 2;
        for (int i = LV_MIN(on, s_upd_on); i < LV_MAX(on, s_upd_on); i++) {
            lv_area_t a = { c.x1 + LV_MIN(s_upd_in[i].x, s_upd_out[i].x) - pad, c.y1 + LV_MIN(s_upd_in[i].y, s_upd_out[i].y) - pad,
                            c.x1 + LV_MAX(s_upd_in[i].x, s_upd_out[i].x) + pad, c.y1 + LV_MAX(s_upd_in[i].y, s_upd_out[i].y) + pad };
            lv_obj_invalidate_area(s_upd_ring, &a);
        }
    }
    s_upd_on = on;
}

static void upd_install_cb(lv_event_t *e) { if (s_upd_cb) s_upd_cb(UI_UPDATE_INSTALL); }
static void upd_exit_cb(lv_event_t *e) { if (s_upd_cb) s_upd_cb(UI_UPDATE_EXIT); }

void ui_update_open(void (*on_button)(ui_update_button_t b))
{
    if (s_upd_scr) return;
    s_upd_cb = on_button;
    s_upd_scr = screen_new();
    lv_obj_t *title = caps_label(s_upd_scr, -112, 200);
    lv_label_set_text(title, "UPDATE");
    s_upd_text = label(s_upd_scr, &jost_16, COLOR_TEXT, -24);
    lv_obj_set_width(s_upd_text, 260);
    lv_label_set_long_mode(s_upd_text, LV_LABEL_LONG_MODE_WRAP);
    upd_ring_create(s_upd_scr);
    s_upd_install = pill(s_upd_scr, "Install", 104, COLOR_ACCENT, upd_install_cb);
    lv_obj_set_style_text_color(lv_obj_get_child(s_upd_install, 0), COLOR_ON_ACC, 0);
    s_upd_exit = pill(s_upd_scr, "Exit", 104, COLOR_BUTTON, upd_exit_cb);
    ui_update_show("", -1, false, false);
    lv_screen_load(s_upd_scr);
}

void ui_update_show(const char *text, int percent, bool install, bool exit)
{
    if (!s_upd_scr) return;
    set_text(s_upd_text, text);
    if (lv_obj_is_hidden(s_upd_ring) != (percent < 0)) lv_obj_set_hidden(s_upd_ring, percent < 0);
    if (percent >= 0) upd_ring_set(percent);
    lv_obj_set_hidden(s_upd_install, !install);
    lv_obj_set_hidden(s_upd_exit, !exit);
    lv_obj_align(s_upd_install, LV_ALIGN_CENTER, exit ? -58 : 0, 112);
    lv_obj_align(s_upd_exit, LV_ALIGN_CENTER, install ? 58 : 0, 112);
}

/* --------------------------------------------------------- console hooks ----
 * For the serial console (console.c): what is on screen, closing the full screens, the
 * stress test. Display lock held. */
const char *ui_screen_name(void)
{
    if (s_upd_scr) return "update";
    if (s_usb_scr) return "usb";
    if (s_net_scr) return "wifi";
    if (s_disp_scr) return "display";
    if (s_feel_scr) return "feel value";
    if (s_play_scr) return "try it";
    if (s_set_scr) return s_list_name;
    static const char *const names[] = { "home", "dial", "covers", "energy", "car", "menu", "other" };
    return names[ui_view()];
}

void ui_close_screens(void)
{
    if (s_set_scr) { if (s_list_items == FEEL_ITEMS) feel_save(); set_close(); }
    if (s_feel_scr) { feel_save(); screen_close(&s_feel_scr); }
    if (s_play_scr) { feel_save(); screen_close(&s_play_scr); }
    if (s_disp_scr) disp_close();
    if (s_net_scr) { netcfg_stop(); net_close(); }
}

void ui_stress_set(bool on)
{
    if (on != s_stress) stress_toggle();
}
