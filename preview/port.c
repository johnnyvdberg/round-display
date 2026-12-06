/*
 * port.c — runs knob_starter's real UI (knob_starter/main/ui.c) on LVGL 9.6 in the browser.
 *
 * The display driver is set up like display.c on the ESP32-S3, so LVGL makes the same
 * decisions it makes on the device:
 *   - 360x360 RGB565, two draw buffers of 1/10 screen (36 lines): same chunking of dirty areas
 *   - the even-coordinate rounder (BOARD_LCD_EVEN_ALIGN = 1)
 *   - 16 ms refresh period, touch read every 20 ms (lv_conf.h)
 * flush_cb copies each chunk into a full-screen framebuffer that JavaScript draws, and records
 * per refresh cycle what the device would send over QSPI (areas, pixels, flush calls). The
 * device timing model built on those numbers lives in web/index.html.
 *
 * The knob logic (acceleration, end stops, limit flash) and the tap handler are copied from
 * knob_starter/main/main.c, which cannot be compiled here because it is tied to ESP-IDF.
 * usbdisk.c is replaced by a simulation of its states (below), so the USB drive screen in
 * ui.c can be tried too.
 */
#include "lvgl.h"
#include "ui.h"
#include "usbdisk.h"

#define EXPORT(name) __attribute__((export_name(#name)))

#define H_RES       360
#define V_RES       360
#define BUF_LINES   (V_RES / 10)            /* display.c: LVGL_BUF_LINES */
#define MAX_AREAS   128                     /* areas kept per refresh cycle (for the overlay) */
#define MAX_CYCLES  16                      /* refresh cycles kept between two JS frames */

static uint16_t s_fb[H_RES * V_RES];
static uint16_t s_buf1[H_RES * BUF_LINES], s_buf2[H_RES * BUF_LINES];

/* ------------------------------------------------------------ cycle stats ---- */
typedef struct { int16_t x1, y1, x2, y2; } area16_t;

static uint32_t s_cur_px, s_cur_flushes, s_cur_areas;
static area16_t s_cur_area[MAX_AREAS];

/* completed cycles since the last take_cycles() */
static uint32_t s_cyc_n, s_cyc_px[MAX_CYCLES], s_cyc_flushes[MAX_CYCLES];
/* areas of the most recent completed cycle */
static area16_t s_last_area[MAX_AREAS];
static uint32_t s_last_areas;

static void flush_cb(lv_display_t *disp, const lv_area_t *a, uint8_t *px_map)
{
    const uint16_t *px = (const uint16_t *)px_map;
    int w = a->x2 - a->x1 + 1;
    for (int y = a->y1; y <= a->y2; y++) {
        lv_memcpy(&s_fb[y * H_RES + a->x1], px, (size_t)w * 2);
        px += w;
    }
    s_cur_px += (uint32_t)w * (uint32_t)(a->y2 - a->y1 + 1);
    s_cur_flushes++;
    if (s_cur_areas < MAX_AREAS) s_cur_area[s_cur_areas++] = (area16_t){ a->x1, a->y1, a->x2, a->y2 };

    if (lv_display_flush_is_last(disp)) {
        if (s_cyc_n < MAX_CYCLES) {
            s_cyc_px[s_cyc_n] = s_cur_px;
            s_cyc_flushes[s_cyc_n] = s_cur_flushes;
            s_cyc_n++;
        }
        lv_memcpy(s_last_area, s_cur_area, s_cur_areas * sizeof(area16_t));
        s_last_areas = s_cur_areas;
        s_cur_px = s_cur_flushes = s_cur_areas = 0;
    }
    lv_display_flush_ready(disp);          /* the copy is synchronous */
}

static void rounder_cb(lv_event_t *e)      /* display.c, BOARD_LCD_EVEN_ALIGN */
{
    lv_area_t *a = lv_event_get_invalidated_area(e);
    a->x1 = (a->x1 >> 1) << 1;
    a->y1 = (a->y1 >> 1) << 1;
    a->x2 = ((a->x2 >> 1) << 1) + 1;
    a->y2 = ((a->y2 >> 1) << 1) + 1;
}

/* ------------------------------------------------------------------ touch ---- */
static int16_t s_tx, s_ty;
static bool s_pressed;

static void touch_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    data->point.x = s_tx;
    data->point.y = s_ty;
    data->state = s_pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

/* ------------------------------------------------------- app (main.c) ---- */
static bool s_haptics = true;
static int s_value = UI_MIN, s_actual = UI_MIN;
static bool s_at_limit;
static uint32_t s_haptic_events;           /* JS polls this to play a click */

static int accel(uint32_t dt_ms)
{
    if (dt_ms < 12) return 4;
    if (dt_ms < 30) return 2;
    return 1;
}

static void on_tap(void)
{
    s_haptics = !s_haptics;
    if (s_haptics) s_haptic_events++;
    ui_set_status(s_haptics ? "haptics on" : "haptics off");
}

/* ------------------------------------------- usbdisk.c, simulated ---- */
static usbdisk_state_t s_usb = USBDISK_OFF;
static uint32_t s_usb_since, s_now;
static bool s_sd_present = true;

esp_err_t usbdisk_start(void)
{
    if (s_usb != USBDISK_OFF) return ESP_ERR_INVALID_STATE;
    if (!s_sd_present) return ESP_ERR_NOT_FOUND;
    s_usb = USBDISK_STARTING;
    s_usb_since = s_now;
    return ESP_OK;
}
void usbdisk_finish(void) { if (s_usb != USBDISK_OFF) { s_usb = USBDISK_FINISHING; s_usb_since = s_now; } }
usbdisk_state_t usbdisk_state(void) { return s_usb; }
bool usbdisk_active(void) { return s_usb != USBDISK_OFF; }

/* starting -> waiting (0.4 s) -> connected (1.5 s); finishing -> off (1 s) stands in for the
 * restart and brings the dial back. */
static void usb_sim(void)
{
    uint32_t t = s_now - s_usb_since;
    if (s_usb == USBDISK_STARTING && t > 400)   { s_usb = USBDISK_WAITING;   s_usb_since = s_now; }
    if (s_usb == USBDISK_WAITING && t > 1500)   { s_usb = USBDISK_CONNECTED; s_usb_since = s_now; }
    if (s_usb == USBDISK_FINISHING && t > 1000) {
        s_usb = USBDISK_OFF;
        ui_set_status("tap: haptics  hold: stress test");
    }
}

/* main.c demo_follow(): the controlled thing reaches the commanded value at ~17 units/s. */
#define DEMO_FOLLOW_MS_PER_UNIT 60
static void demo_follow(void)
{
    static uint32_t last;
    if (s_actual == s_value) { last = s_now; return; }
    if (s_now - last < DEMO_FOLLOW_MS_PER_UNIT) return;
    last = s_now;
    s_actual += s_value > s_actual ? 1 : -1;
    ui_set_actual(s_actual);
}

/* ---------------------------------------------------------------- exports ---- */
static uint32_t s_last_ms;

static uint32_t s_tick_ms;
static uint32_t tick_cb(void) { return s_tick_ms; }

EXPORT(init) void init(uint32_t now_ms)
{
    lv_init();
    lv_tick_set_cb(tick_cb);
    s_tick_ms = now_ms;

    lv_display_t *disp = lv_display_create(H_RES, V_RES);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(disp, s_buf1, s_buf2, sizeof s_buf1, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, flush_cb);
    lv_display_add_event_cb(disp, rounder_cb, LV_EVENT_INVALIDATE_AREA, NULL);

    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, touch_cb);
    lv_indev_set_display(indev, disp);
    lv_timer_set_period(lv_indev_get_read_timer(indev), 20);   /* display.c: LVGL_TOUCH_READ_MS */

    ui_create(on_tap);
    ui_set_status("tap: haptics  hold: stress test");   /* main.c, haptic driver present */
    s_last_ms = now_ms;
}

/* Advance LVGL to now_ms and run its timers. Returns the number of refresh cycles that
 * completed (0 = the screen did not change). */
EXPORT(frame) uint32_t frame(uint32_t now_ms)
{
    uint32_t dt = now_ms - s_last_ms;
    if (dt > 1000) dt = 1000;               /* tab was in the background */
    s_last_ms = now_ms;
    s_now = now_ms;
    usb_sim();
    demo_follow();
    s_tick_ms += dt;
    s_cyc_n = 0;
    lv_timer_handler();
    return s_cyc_n;
}

EXPORT(fb)            uint16_t *fb(void)             { return s_fb; }
EXPORT(cycle_px)      uint32_t *cycle_px(void)       { return s_cyc_px; }
EXPORT(cycle_flushes) uint32_t *cycle_flushes(void)  { return s_cyc_flushes; }
EXPORT(areas)         area16_t *areas(void)          { return s_last_area; }
EXPORT(area_count)    uint32_t area_count(void)      { return s_last_areas; }
EXPORT(haptic_events) uint32_t haptic_events(void)   { return s_haptic_events; }
EXPORT(value)         int value(void)                { return s_value; }

EXPORT(touch) void touch(int x, int y, int pressed)
{
    s_tx = (int16_t)x;
    s_ty = (int16_t)y;
    s_pressed = pressed != 0;
}

/* main.c apply_step(): one detent, dt_ms since the previous one. */
EXPORT(knob) void knob(int delta, uint32_t dt_ms)
{
    int next = s_value + delta * accel(dt_ms);
    if (next < UI_MIN) next = UI_MIN;
    if (next > UI_MAX) next = UI_MAX;
    if (next == s_value) {
        if (!s_at_limit) {
            if (s_haptics) s_haptic_events++;
            s_at_limit = true;
            ui_flash_limit();
        }
        return;
    }
    s_at_limit = false;
    s_value = next;
    if (s_haptics) s_haptic_events++;
    ui_set_value(s_value);
}

/* main.c update_fps(): the device prints its own measured numbers; the preview shows the
 * model's estimate in the same format. */
EXPORT(set_fps) void set_fps(uint32_t fps, uint32_t screens_pct, int te)
{
    char txt[48];
    lv_snprintf(txt, sizeof txt, "%u fps  %u%% scr/s%s", (unsigned)fps, (unsigned)screens_pct, te ? "  TE" : "");
    ui_set_fps(txt);
}

/* main.c update_battery(), without the ADC. soc < 0 hides the label. */
EXPORT(set_battery) void set_battery(int soc, int usb, int charging)
{
    char txt[32];
    if (soc < 0) {
        txt[0] = 0;
    } else if (usb) {
        lv_snprintf(txt, sizeof txt, LV_SYMBOL_CHARGE " %s", charging ? "charging" : (soc >= 100 ? "full" : "USB"));
    } else {
        const char *sym = soc > 80 ? LV_SYMBOL_BATTERY_FULL : soc > 55 ? LV_SYMBOL_BATTERY_3 :
                          soc > 30 ? LV_SYMBOL_BATTERY_2 : soc > 10 ? LV_SYMBOL_BATTERY_1 : LV_SYMBOL_BATTERY_EMPTY;
        lv_snprintf(txt, sizeof txt, "%s %d%%", sym, soc);
    }
    ui_set_battery(txt);
}

/* USB drive: what a settings button would call, and the computer's side. */
EXPORT(usb_open)  int  usb_open(void)          { return ui_open_usb_drive(); }
EXPORT(usb_state) int  usb_state(void)         { return s_usb; }
EXPORT(usb_eject) void usb_eject(void)         { if (s_usb == USBDISK_CONNECTED) s_usb = USBDISK_EJECTED; }
EXPORT(set_sd)    void set_sd(int present)     { s_sd_present = present != 0; }
