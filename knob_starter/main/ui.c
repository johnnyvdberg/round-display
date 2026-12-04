#include "ui.h"
#include <stddef.h>
#include "lvgl.h"

static lv_obj_t *s_arc, *s_value, *s_status;
static lv_timer_t *s_flash_timer;
static void (*s_on_tap)(void);

#define COLOR_ACCENT lv_color_hex(0x3DA5FF)
#define COLOR_LIMIT  lv_color_hex(0xFF5A4F)

static void tap_cb(lv_event_t *e)
{
    if (s_on_tap) s_on_tap();
}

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

    /* Tap anywhere toggles haptics. */
    lv_obj_add_flag(scr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr, tap_cb, LV_EVENT_CLICKED, NULL);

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
