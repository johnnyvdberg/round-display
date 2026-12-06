/* ui.h — round "value dial" screen plus the device picker, settings, Wi-Fi setup (QR code)
 * and USB drive screens. Call ui_* only while holding display_lock(). */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define UI_MIN 0
#define UI_MAX 100

typedef struct {
    void (*on_tap)(void);             /* tap on the dial: app_open_picker() */
    void (*on_select)(int slot);      /* picker choice: app_select() */
    bool (*toggle_haptics)(void);     /* settings button; returns the new state */
    bool (*haptics_on)(void);
    void (*on_welcome_done)(void);    /* the first-boot setup screen was closed */
} ui_cb_t;

void ui_create(const ui_cb_t *cb);

/* The dial shows the selected device (app.c). Values are step indexes 0..steps; the text is
 * what the big number shows ("21.5°C").
 *   ui_set_value:  commanded, what the knob asks for (big number, dim stripes)
 *   ui_set_actual: what the device reports (bright stripes, "now N" while it differs);
 *                  index -1 = unknown */
void ui_set_target(const char *name, int steps);
void ui_set_value(int index, const char *text);
void ui_set_actual(int index, const char *text);
typedef enum { UI_LINK_NONE, UI_LINK_DOWN, UI_LINK_UP } ui_link_t;
void ui_set_link(ui_link_t state);    /* Bluetooth icon: hidden, grey, accent */
void ui_flash_limit(void);
void ui_set_status(const char *text);
void ui_set_fps(const char *text);
void ui_set_battery(const char *text);
bool ui_stress_running(void);
bool ui_main_active(void);            /* the dial is on screen (no other screen open) */

/* Device picker: the knob moves the selection, a tap picks it (cb->on_select). hint, if not
 * NULL, is shown instead of the list being the full story (e.g. "not set up"). */
void ui_open_picker(const char *const *names, int count, int selected, const char *hint);
bool ui_picker_open(void);
void ui_picker_step(int delta);

/* Settings (also a long press on the dial): Wi-Fi & setup, USB drive, haptics, stress test. */
void ui_open_settings(void);

/* Wi-Fi setup / configuration with QR codes (netcfg.h). welcome = first-boot wording. */
void ui_open_network(bool welcome);

/* USB drive mode (usbdisk.h) for a settings button: starts it and shows a full screen with
 * the state and a Done button (Done restarts the knob). Call from an LVGL event callback.
 * Returns false, with the reason on the status line, if it cannot start (no SD card, or
 * BOARD_USB_DISK is 0). */
bool ui_open_usb_drive(void);
