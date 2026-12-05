/* ui.h — round "value dial" screen. Call ui_* only while holding display_lock(). */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define UI_MIN 0
#define UI_MAX 100

void ui_create(void (*on_tap)(void));
/* The dial shows two values (see the dial notes in ui.c):
 *   ui_set_value:  commanded, what the knob asks for (big number, dim stripes)
 *   ui_set_actual: what the controlled thing has reached (bright stripes, "now N" while it differs) */
void ui_set_value(int v);
void ui_set_actual(int v);
void ui_flash_limit(void);
void ui_set_status(const char *text);
void ui_set_fps(const char *text);
bool ui_stress_running(void);
void ui_set_battery(const char *text);

/* USB drive mode (usbdisk.h) for a settings button: starts it and shows a full screen with
 * the state and a Done button (Done restarts the knob). Call from an LVGL event callback.
 * Returns false, with the reason on the status line, if it cannot start (no SD card, or
 * BOARD_USB_DISK is 0). Example:
 *     static void usb_btn_cb(lv_event_t *e) { ui_open_usb_drive(); }
 *     lv_obj_add_event_cb(btn, usb_btn_cb, LV_EVENT_CLICKED, NULL);                      */
bool ui_open_usb_drive(void);
