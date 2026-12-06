#include "ui.h"
#include <stddef.h>
#include <string.h>
#include <math.h>
#include "lvgl.h"
#include "usbdisk.h"
#include "netcfg.h"

static const ui_cb_t *s_cb;
static lv_obj_t *s_main_scr;
static lv_obj_t *s_dial, *s_value, *s_actual, *s_status, *s_fps, *s_batt, *s_name, *s_link;
static bool s_stress;
static lv_timer_t *s_flash_timer;
static char s_actual_text[24];

#define COLOR_ACCENT lv_color_hex(0x3DA5FF)
#define COLOR_LIMIT  lv_color_hex(0xFF5A4F)
#define COLOR_OFF    lv_color_hex(0x2A2A2A)
#define COLOR_DIM    lv_color_mix(COLOR_ACCENT, lv_color_black(), 90)   /* ~35 % intensity */
#define COLOR_MUTED  lv_color_hex(0x9A9A9A)
#define COLOR_FAINT  lv_color_hex(0x5A5A5A)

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
#define DIAL_W        4                   /* stripe width, round caps                */
#define DIAL_START    135                 /* degrees, LVGL convention: 0 = 3 o'clock, clockwise */
#define DIAL_SPAN     270

enum { TICK_OFF, TICK_DIM, TICK_ON, TICK_FLASH, TICK_UNSET = 0xFF };

static lv_point_t s_tick_in[DIAL_TICKS], s_tick_out[DIAL_TICKS];  /* relative to the dial */
static uint8_t s_tick_state[DIAL_TICKS];
static int s_steps = UI_MAX - UI_MIN;     /* range of the selected device: 0..s_steps */
static int s_cmd, s_act = -1;             /* step indexes; s_act -1 = unknown */
static bool s_flash;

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

static lv_obj_t *pill(lv_obj_t *parent, const char *text, int w, lv_color_t bg, lv_event_cb_t cb)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, w, 38);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, bg, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);      /* a shadow costs CPU on every redraw */
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    return b;
}

static void pill_set_text(lv_obj_t *b, const char *text) { lv_label_set_text(lv_obj_get_child(b, 0), text); }

static lv_obj_t *screen_new(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_scrollable(scr, false);
    return scr;
}

/* back to the dial; the screen we leave is deleted once its event handling is over */
static void screen_close(lv_obj_t **scr)
{
    if (!*scr) return;
    if (lv_screen_active() == *scr) lv_screen_load(s_main_scr);
    lv_obj_delete_async(*scr);
    *scr = NULL;
}

/* ------------------------------------------------------------ main screen ---- */
static void tap_cb(lv_event_t *e)
{
    if (s_cb && s_cb->on_tap) s_cb->on_tap();
}

static void long_press_cb(lv_event_t *e)
{
    ui_open_settings();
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
        ui_set_status("stress test off");
    }
}

bool ui_stress_running(void) { return s_stress; }
bool ui_main_active(void) { return lv_screen_active() == s_main_scr; }

static void flash_end_cb(lv_timer_t *t)
{
    s_flash = false;
    dial_update();
    s_flash_timer = NULL;               /* one-shot timer deletes itself (repeat count 1) */
}

void ui_create(const ui_cb_t *cb)
{
    s_cb = cb;
    s_main_scr = lv_screen_active();
    lv_obj_t *scr = s_main_scr;
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_scrollable(scr, false);

    dial_create(scr);
    s_link   = label(scr, &lv_font_montserrat_16, COLOR_FAINT, -128);   /* Bluetooth icon */
    s_batt   = label(scr, &lv_font_montserrat_16, COLOR_MUTED, -100);
    s_name   = label(scr, &lv_font_montserrat_16, lv_color_white(), -64);
    s_value  = label(scr, &lv_font_montserrat_48, lv_color_white(), 0);
    s_actual = label(scr, &lv_font_montserrat_16, COLOR_ACCENT, 40);     /* "now 42%" */
    s_status = label(scr, &lv_font_montserrat_16, COLOR_MUTED, 72);
    s_fps    = label(scr, &lv_font_montserrat_16, COLOR_FAINT, 100);
    lv_obj_set_width(s_name, 220);
    lv_label_set_long_mode(s_name, LV_LABEL_LONG_MODE_DOTS);

    /* Tap: pick a device; long press: settings. */
    lv_obj_set_clickable(scr, true);
    lv_obj_add_event_cb(scr, tap_cb, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(scr, long_press_cb, LV_EVENT_LONG_PRESSED, NULL);
    dial_update();
}

void ui_set_target(const char *name, int steps)
{
    lv_label_set_text(s_name, name);
    s_steps = steps > 0 ? steps : 1;
    s_flash = false;
    dial_update();
}

static void actual_label_update(void)
{
    if (s_act < 0 || s_act == s_cmd) lv_label_set_text(s_actual, "");
    else lv_label_set_text_fmt(s_actual, "now %s", s_actual_text);
}

void ui_set_value(int index, const char *text)
{
    s_cmd = index;
    lv_label_set_text(s_value, text);
    actual_label_update();
    dial_update();
}

void ui_set_actual(int index, const char *text)
{
    s_act = index;
    strncpy(s_actual_text, text, sizeof s_actual_text - 1);
    actual_label_update();
    dial_update();
}

void ui_set_link(ui_link_t state)
{
    lv_label_set_text(s_link, state == UI_LINK_NONE ? "" : LV_SYMBOL_BLUETOOTH);
    lv_obj_set_style_text_color(s_link, state == UI_LINK_UP ? COLOR_ACCENT : COLOR_FAINT, 0);
    lv_obj_set_style_text_color(s_name, state == UI_LINK_DOWN ? COLOR_MUTED : lv_color_white(), 0);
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

/* lv_label_set_text() invalidates even when nothing changes; these are called periodically,
 * so an unchanged text must not cost a redraw (and the CPU wake-up that comes with it). */
static void set_text(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text) != 0) lv_label_set_text(label, text);
}

void ui_set_status(const char *text) { set_text(s_status, text); }
void ui_set_fps(const char *text)    { set_text(s_fps, text); }
void ui_set_battery(const char *text) { set_text(s_batt, text); }

/* ----------------------------------------------------------------- picker ----
 * Five rows, the selection in the middle. The knob moves it, a tap picks it, and it picks
 * itself after a few idle seconds. */
#define PICK_ROWS     5
#define PICK_IDLE_MS  6000

static lv_obj_t *s_pick_scr, *s_pick_row[PICK_ROWS], *s_pick_hint;
static lv_timer_t *s_pick_timer;
static char s_pick_names[16][25];          /* copies: the list can change while open */
static int s_pick_count, s_pick_sel;

static void pick_refresh(void)
{
    for (int r = 0; r < PICK_ROWS; r++) {
        int i = s_pick_sel + r - PICK_ROWS / 2;
        lv_label_set_text(s_pick_row[r], i >= 0 && i < s_pick_count ? s_pick_names[i] : "");
    }
}

static void pick_done(int slot)
{
    if (s_pick_timer) { lv_timer_delete(s_pick_timer); s_pick_timer = NULL; }
    screen_close(&s_pick_scr);
    if (slot >= 0 && s_cb && s_cb->on_select) s_cb->on_select(slot);
}

static void pick_timeout_cb(lv_timer_t *t) { pick_done(s_pick_sel); }
static void pick_tap_cb(lv_event_t *e) { pick_done(s_pick_sel); }

static void pick_row_cb(lv_event_t *e)
{
    int i = s_pick_sel + (int)(intptr_t)lv_event_get_user_data(e) - PICK_ROWS / 2;
    if (i >= 0 && i < s_pick_count) pick_done(i);
}

void ui_open_picker(const char *const *names, int count, int selected, const char *hint)
{
    if (s_pick_scr) return;
    if (count > 16) count = 16;
    for (int i = 0; i < count; i++) lv_strlcpy(s_pick_names[i], names[i], sizeof s_pick_names[i]);
    s_pick_count = count;
    s_pick_sel = selected < count ? selected : 0;
    s_pick_scr = screen_new();
    lv_obj_t *title = label(s_pick_scr, &lv_font_montserrat_16, COLOR_MUTED, -130);
    lv_label_set_text(title, "Devices");

    lv_obj_t *band = lv_obj_create(s_pick_scr);      /* the selection */
    lv_obj_remove_style_all(band);
    lv_obj_set_size(band, 250, 40);
    lv_obj_set_style_radius(band, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(band, lv_color_hex(0x10324D), 0);
    lv_obj_set_style_bg_opa(band, LV_OPA_COVER, 0);
    lv_obj_center(band);
    lv_obj_set_clickable(band, false);

    for (int r = 0; r < PICK_ROWS; r++) {
        int d = r - PICK_ROWS / 2;
        lv_obj_t *l = label(s_pick_scr, &lv_font_montserrat_16,
                            d == 0 ? lv_color_white() : (d == -1 || d == 1) ? COLOR_MUTED : COLOR_FAINT, d * 44);
        lv_obj_set_width(l, 230 - (d < 0 ? -d : d) * 30);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_clickable(l, true);
        lv_obj_set_ext_click_area(l, 10);
        lv_obj_add_event_cb(l, pick_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)r);
        s_pick_row[r] = l;
    }
    s_pick_hint = label(s_pick_scr, &lv_font_montserrat_16, COLOR_FAINT, 128);
    if (hint) lv_label_set_text(s_pick_hint, hint);
    lv_obj_align(s_pick_hint, LV_ALIGN_CENTER, 0, hint ? 120 : 128);

    lv_obj_set_clickable(s_pick_scr, true);
    lv_obj_add_event_cb(s_pick_scr, pick_tap_cb, LV_EVENT_SHORT_CLICKED, NULL);
    pick_refresh();
    s_pick_timer = lv_timer_create(pick_timeout_cb, PICK_IDLE_MS, NULL);
    lv_screen_load(s_pick_scr);
}

bool ui_picker_open(void) { return s_pick_scr != NULL; }

void ui_picker_step(int delta)
{
    if (!s_pick_scr) return;
    int next = s_pick_sel + (delta > 0 ? 1 : -1);
    if (next >= 0 && next < s_pick_count) { s_pick_sel = next; pick_refresh(); }
    if (s_pick_timer) lv_timer_reset(s_pick_timer);
}

/* --------------------------------------------------------------- settings ---- */
static lv_obj_t *s_set_scr, *s_set_haptics;

static void set_close(void) { screen_close(&s_set_scr); }
static void set_back_cb(lv_event_t *e) { set_close(); }
static void set_net_cb(lv_event_t *e) { set_close(); ui_open_network(false); }
static void set_usb_cb(lv_event_t *e) { set_close(); ui_open_usb_drive(); }
static void set_stress_cb(lv_event_t *e) { set_close(); stress_toggle(); }

static void set_haptics_cb(lv_event_t *e)
{
    bool on = s_cb && s_cb->toggle_haptics ? s_cb->toggle_haptics() : false;
    pill_set_text(s_set_haptics, on ? "Haptics: on" : "Haptics: off");
}

void ui_open_settings(void)
{
    if (s_set_scr) return;
    s_set_scr = screen_new();
    lv_obj_t *title = label(s_set_scr, &lv_font_montserrat_16, COLOR_MUTED, -134);
    lv_label_set_text(title, "Settings");
    static const struct { const char *text; lv_event_cb_t cb; } items[] = {
        { "Wi-Fi & setup", set_net_cb },
        { "USB drive",     set_usb_cb },
        { "Haptics",       set_haptics_cb },
        { "Stress test",   set_stress_cb },
        { "Back",          set_back_cb },
    };
    for (int i = 0; i < 5; i++) {
        lv_obj_t *b = pill(s_set_scr, items[i].text, 210, i == 4 ? lv_color_hex(0x2A2A2A) : lv_color_hex(0x1C3B57), items[i].cb);
        lv_obj_align(b, LV_ALIGN_CENTER, 0, -92 + i * 48);
        if (items[i].cb == set_haptics_cb) s_set_haptics = b;
    }
    bool on = s_cb && s_cb->haptics_on ? s_cb->haptics_on() : false;
    pill_set_text(s_set_haptics, on ? "Haptics: on" : "Haptics: off");
    lv_screen_load(s_set_scr);
}

/* ---------------------------------------------------------- Wi-Fi & setup ----
 * Shows what netcfg is doing, with a QR code for the phone: first the knob's access point
 * (WIFI:...), then the page address. Polls netcfg_get() every 250 ms. */
static lv_obj_t *s_net_scr, *s_net_title, *s_net_qr, *s_net_text, *s_net_done, *s_net_new;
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
        lv_label_set_text_fmt(s_net_text, "Could not join\n%s.\n\nTap New Wi-Fi to set it\nup again.", ni.ssid);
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
    s_net_title = label(s_net_scr, &lv_font_montserrat_16, COLOR_MUTED, -136);
    lv_label_set_text(s_net_title, welcome ? "Welcome! Set up with your phone" : "Wi-Fi & setup");

    s_net_qr = lv_qrcode_create(s_net_scr);
    lv_qrcode_set_size(s_net_qr, 136);
    lv_qrcode_set_dark_color(s_net_qr, lv_color_black());
    lv_qrcode_set_light_color(s_net_qr, lv_color_white());
    lv_qrcode_set_quiet_zone(s_net_qr, true);
    lv_obj_align(s_net_qr, LV_ALIGN_CENTER, 0, -36);

    s_net_text = label(s_net_scr, &lv_font_montserrat_16, lv_color_white(), 64);
    s_net_done = pill(s_net_scr, welcome ? "Skip" : "Done", 104, lv_color_hex(0x2A2A2A), net_done_cb);
    s_net_new = pill(s_net_scr, "New Wi-Fi", 104, lv_color_hex(0x1C3B57), net_new_cb);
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
    case USBDISK_CONNECTED: return "The SD card is on\nyour computer.\n\nEject it there,\nthen tap Done.";
    case USBDISK_EJECTED:   return "Ejected.\n\nTap Done to restart\nthe knob.";
    case USBDISK_FINISHING: return "Restarting...";
    case USBDISK_FAILED:    return "USB drive mode\ndid not start.\n\nTap Done to restart.";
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
        lv_label_set_text(s_usb_text, "Not ejected yet:\nfiles being copied\nmay be lost.\n\nTap Done again\nto restart anyway.");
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

    lv_obj_t *icon = label(s_usb_scr, &lv_font_montserrat_48, COLOR_ACCENT, -112);
    lv_label_set_text(icon, LV_SYMBOL_USB);
    lv_obj_t *title = label(s_usb_scr, &lv_font_montserrat_16, COLOR_MUTED, -72);
    lv_label_set_text(title, "USB drive");
    s_usb_text = label(s_usb_scr, &lv_font_montserrat_16, lv_color_white(), 8);

    lv_obj_t *btn = pill(s_usb_scr, "Done", 120, COLOR_ACCENT, usb_done_cb);
    lv_obj_set_height(btn, 44);
    lv_obj_align(btn, LV_ALIGN_CENTER, 0, 112);

    s_usb_shown = -1;
    usb_refresh(NULL);
    s_usb_timer = lv_timer_create(usb_refresh, 200, NULL);
    lv_screen_load(s_usb_scr);
    return true;
}
