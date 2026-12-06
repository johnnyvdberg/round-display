#include "ui.h"
#include <stddef.h>
#include <math.h>
#include "lvgl.h"
#include "usbdisk.h"

static lv_obj_t *s_dial, *s_value, *s_actual, *s_status, *s_fps, *s_batt;
static bool s_stress;
static lv_timer_t *s_flash_timer;
static void (*s_on_tap)(void);

#define COLOR_ACCENT lv_color_hex(0x3DA5FF)
#define COLOR_LIMIT  lv_color_hex(0xFF5A4F)
#define COLOR_OFF    lv_color_hex(0x2A2A2A)
#define COLOR_DIM    lv_color_mix(COLOR_ACCENT, lv_color_black(), 90)   /* ~35 % intensity */

/* ------------------------------------------------------------------ dial ----
 * Radial stripes on a 270-degree arc, open at the bottom. Two values, told apart by intensity:
 *   full accent  0 .. the actual value (what the controlled thing has reached: ui_set_actual)
 *   dim accent   between the actual and the commanded value (the knob: ui_set_value)
 *   grey         the rest
 * One object draws all stripes. A change invalidates only the stripes whose colour changes, so
 * a knob step sends a few hundred pixels, not the whole ring (see preview/ for the budget). */
#define DIAL_TICKS    51                  /* one stripe per 2 % of 0..100            */
#define DIAL_R_OUT    168                 /* stripe ends, px from the centre (screen r = 180) */
#define DIAL_R_IN     146
#define DIAL_W        4                   /* stripe width, round caps                */
#define DIAL_START    135                 /* degrees, LVGL convention: 0 = 3 o'clock, clockwise */
#define DIAL_SPAN     270

enum { TICK_OFF, TICK_DIM, TICK_ON, TICK_FLASH };

static lv_point_t s_tick_in[DIAL_TICKS], s_tick_out[DIAL_TICKS];  /* relative to the dial */
static uint8_t s_tick_state[DIAL_TICKS];
static int s_cmd = UI_MIN, s_act = UI_MIN;
static bool s_flash;

static int ticks_for(int v)               /* how many stripes a value fills */
{
    if (v <= UI_MIN) return 0;
    if (v >= UI_MAX) return DIAL_TICKS;
    return ((v - UI_MIN) * DIAL_TICKS + (UI_MAX - UI_MIN) / 2) / (UI_MAX - UI_MIN);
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
    int lo = ticks_for(LV_MIN(s_cmd, s_act)), hi = ticks_for(LV_MAX(s_cmd, s_act));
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

static void tap_cb(lv_event_t *e)
{
    if (s_on_tap) s_on_tap();
}

/* Stress test: repaint the whole screen every frame (worst case for the display path). */
static void stress_exec(void *obj, int32_t v)
{
    lv_obj_set_style_bg_color((lv_obj_t *)obj, lv_color_hsv_to_rgb((uint16_t)v, 70, 35), 0);
}

static void long_press_cb(lv_event_t *e)
{
    lv_obj_t *scr = lv_screen_active();
    s_stress = !s_stress;
    if (s_stress) {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, scr);
        lv_anim_set_exec_cb(&a, stress_exec);
        lv_anim_set_values(&a, 0, 359);
        lv_anim_set_duration(&a, 3000);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_start(&a);
        ui_set_status("stress test: full-screen redraw");
    } else {
        lv_anim_delete(scr, stress_exec);
        lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
        ui_set_status("stress test off");
    }
}

bool ui_stress_running(void) { return s_stress; }

static void flash_end_cb(lv_timer_t *t)
{
    s_flash = false;
    dial_update();
    s_flash_timer = NULL;               /* one-shot timer deletes itself (repeat count 1) */
}

void ui_create(void (*on_tap)(void))
{
    s_on_tap = on_tap;
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);

    dial_create(scr);

    s_value = lv_label_create(scr);
    lv_obj_set_style_text_font(s_value, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_value, lv_color_white(), 0);
    lv_obj_center(s_value);

    s_status = lv_label_create(scr);
    lv_obj_set_style_text_font(s_status, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_status, lv_color_hex(0x9A9A9A), 0);
    lv_obj_align(s_status, LV_ALIGN_CENTER, 0, 72);

    s_actual = lv_label_create(scr);              /* "now 42" while actual != commanded */
    lv_obj_set_style_text_font(s_actual, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_actual, COLOR_ACCENT, 0);
    lv_obj_align(s_actual, LV_ALIGN_CENTER, 0, 40);
    lv_label_set_text(s_actual, "");

    s_batt = lv_label_create(scr);
    lv_obj_set_style_text_font(s_batt, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_batt, lv_color_hex(0x9A9A9A), 0);
    lv_obj_align(s_batt, LV_ALIGN_CENTER, 0, -100);
    lv_label_set_text(s_batt, "");

    s_fps = lv_label_create(scr);
    lv_obj_set_style_text_font(s_fps, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_fps, lv_color_hex(0x5A5A5A), 0);
    lv_obj_align(s_fps, LV_ALIGN_CENTER, 0, -70);
    lv_label_set_text(s_fps, "");

    /* Tap toggles haptics; long press toggles the full-screen stress test. */
    lv_obj_set_clickable(scr, true);
    lv_obj_add_event_cb(scr, tap_cb, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(scr, long_press_cb, LV_EVENT_LONG_PRESSED, NULL);

    lv_label_set_text_fmt(s_value, "%d", s_cmd);
    dial_update();
}

static void actual_label_update(void)
{
    if (s_act == s_cmd) lv_label_set_text(s_actual, "");
    else lv_label_set_text_fmt(s_actual, "now %d", s_act);
}

void ui_set_value(int v)
{
    if (v == s_cmd) return;
    s_cmd = v;
    lv_label_set_text_fmt(s_value, "%d", v);
    actual_label_update();
    dial_update();
}

void ui_set_actual(int v)
{
    if (v == s_act) return;
    s_act = v;
    actual_label_update();
    dial_update();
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

void ui_set_status(const char *text)
{
    lv_label_set_text(s_status, text);
}

void ui_set_fps(const char *text)
{
    lv_label_set_text(s_fps, text);
}

void ui_set_battery(const char *text)
{
    lv_label_set_text(s_batt, text);
}

/* ------------------------------------------------------- USB drive screen ---- */
static lv_obj_t *s_main_scr, *s_usb_scr, *s_usb_text;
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
        lv_screen_load(s_main_scr);
        lv_obj_delete_async(s_usb_scr);
        s_usb_scr = NULL;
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
    s_main_scr = lv_screen_active();
    s_usb_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_usb_scr, lv_color_black(), 0);

    lv_obj_t *icon = lv_label_create(s_usb_scr);
    lv_obj_set_style_text_font(icon, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(icon, COLOR_ACCENT, 0);
    lv_label_set_text(icon, LV_SYMBOL_USB);
    lv_obj_align(icon, LV_ALIGN_CENTER, 0, -112);

    lv_obj_t *title = lv_label_create(s_usb_scr);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0x9A9A9A), 0);
    lv_label_set_text(title, "USB drive");
    lv_obj_align(title, LV_ALIGN_CENTER, 0, -72);

    s_usb_text = lv_label_create(s_usb_scr);
    lv_obj_set_style_text_font(s_usb_text, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_usb_text, lv_color_white(), 0);
    lv_obj_set_style_text_align(s_usb_text, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_usb_text, LV_ALIGN_CENTER, 0, 8);

    lv_obj_t *btn = lv_button_create(s_usb_scr);
    lv_obj_set_size(btn, 120, 44);
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(btn, COLOR_ACCENT, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);      /* a shadow costs CPU on every redraw */
    lv_obj_align(btn, LV_ALIGN_CENTER, 0, 112);
    lv_obj_add_event_cb(btn, usb_done_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *bl = lv_label_create(btn);
    lv_obj_set_style_text_font(bl, &lv_font_montserrat_16, 0);
    lv_label_set_text(bl, "Done");
    lv_obj_center(bl);

    s_usb_shown = -1;
    usb_refresh(NULL);
    s_usb_timer = lv_timer_create(usb_refresh, 200, NULL);
    lv_screen_load(s_usb_scr);
    return true;
}
