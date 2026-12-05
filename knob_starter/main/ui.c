#include "ui.h"
#include <stddef.h>
#include "lvgl.h"
#include "usbdisk.h"

static lv_obj_t *s_arc, *s_value, *s_status, *s_fps, *s_batt;
static bool s_stress;
static lv_timer_t *s_flash_timer;
static void (*s_on_tap)(void);

#define COLOR_ACCENT lv_color_hex(0x3DA5FF)
#define COLOR_LIMIT  lv_color_hex(0xFF5A4F)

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
    lv_obj_t *scr = lv_scr_act();
    s_stress = !s_stress;
    if (s_stress) {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, scr);
        lv_anim_set_exec_cb(&a, stress_exec);
        lv_anim_set_values(&a, 0, 359);
        lv_anim_set_time(&a, 3000);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_start(&a);
        ui_set_status("stress test: full-screen redraw");
    } else {
        lv_anim_del(scr, stress_exec);
        lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
        ui_set_status("stress test off");
    }
}

bool ui_stress_running(void) { return s_stress; }

static void flash_end_cb(lv_timer_t *t)
{
    lv_obj_set_style_arc_color(s_arc, COLOR_ACCENT, LV_PART_INDICATOR);
    s_flash_timer = NULL;               /* one-shot timer deletes itself (repeat count 1) */
}

void ui_create(void (*on_tap)(void))
{
    s_on_tap = on_tap;
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);

    s_arc = lv_arc_create(scr);
    lv_obj_set_size(s_arc, 340, 340);
    lv_obj_center(s_arc);
    lv_arc_set_rotation(s_arc, 135);
    lv_arc_set_bg_angles(s_arc, 0, 270);
    lv_arc_set_range(s_arc, UI_MIN, UI_MAX);
    lv_obj_remove_style(s_arc, NULL, LV_PART_KNOB);       /* the physical knob is the knob */
    lv_obj_clear_flag(s_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(s_arc, 18, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_arc, 18, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_arc, lv_color_hex(0x262626), LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_arc, COLOR_ACCENT, LV_PART_INDICATOR);

    s_value = lv_label_create(scr);
    lv_obj_set_style_text_font(s_value, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_value, lv_color_white(), 0);
    lv_obj_center(s_value);

    s_status = lv_label_create(scr);
    lv_obj_set_style_text_font(s_status, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_status, lv_color_hex(0x9A9A9A), 0);
    lv_obj_align(s_status, LV_ALIGN_CENTER, 0, 60);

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
    lv_obj_add_flag(scr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr, tap_cb, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(scr, long_press_cb, LV_EVENT_LONG_PRESSED, NULL);

    ui_set_value(UI_MIN);
}

void ui_set_value(int v)
{
    lv_arc_set_value(s_arc, (int16_t)v);
    lv_label_set_text_fmt(s_value, "%d", v);
}

void ui_flash_limit(void)
{
    lv_obj_set_style_arc_color(s_arc, COLOR_LIMIT, LV_PART_INDICATOR);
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
        lv_timer_del(s_usb_timer);
        s_usb_timer = NULL;
        lv_scr_load(s_main_scr);
        lv_obj_del_async(s_usb_scr);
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
    s_main_scr = lv_scr_act();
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

    lv_obj_t *btn = lv_btn_create(s_usb_scr);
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
    lv_scr_load(s_usb_scr);
    return true;
}
