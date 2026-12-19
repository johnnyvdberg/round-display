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
 * The knob logic is the firmware's own app.c and targets.c. What is tied to ESP-IDF is
 * simulated below: the Bluetooth link to Home Assistant (link.h) with a fake Home Assistant
 * that has a few devices, Wi-Fi setup (netcfg.h) and USB drive mode (usbdisk.h), so every
 * screen in ui.c can be tried.
 *
 * The radar (Radar in the hold menu) runs the firmware's radar code on real ADS-B traffic that
 * the page fetches, or on made-up traffic (radar_web.c, radar_sim.c). On the knob it is a mode booted into and left by restarting;
 * here the page starts a new instance both ways: restart_wanted() says when, init_radar() starts
 * one in the radar, with radar_map.bin copied into map_buffer() first. Then feed_area() says what
 * to ask for, and each answer goes into feed_buffer() and feed_body(), or feed_failed().
 */
#include "lvgl.h"
#include "ui.h"
#include "palette.h"
#include "usbdisk.h"
#include "app.h"
#include "link.h"
#include "netcfg.h"
#include "targets.h"
#include "lines.h"
#include "settings.h"
#include "radar_web.h"
#include <stdlib.h>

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

/* ------------------------------------------------- app.c platform hooks ---- */
static uint32_t s_now;
static bool s_haptics = true;
static uint32_t s_haptic_events;           /* JS polls this to play a click */

uint32_t plat_ms(void) { return s_now; }
bool plat_lock(void) { return true; }
void plat_unlock(void) {}
void plat_haptic(plat_haptic_t h) { if (s_haptics) s_haptic_events++; }
void plat_poke(void) {}                    /* app_tick() runs every frame */
void plat_home(double lat, double lon) { (void)lat; (void)lon; }
static int s_restart;                      /* 1: into the radar, 2: back out, 3: a new palette (restart_wanted) */
static bool s_radar;                       /* this instance is the radar: no ui.c, no app.c */
void plat_radar(void) { if (!s_radar) s_restart = 1; }
void plat_wake_screen(void) {}
void plat_update(void) {}
int plat_battery(bool *ext, bool *charging) { *ext = *charging = false; return 72; }
const char *plat_version(void) { return "preview"; }
const char *plat_boot(void) { return "00000000 power"; }
static char s_list_kept[PLAT_LIST_MAX];          /* until the page reloads */
static size_t s_list_kept_n;
bool plat_list_save(const char *buf, size_t n) { lv_memcpy(s_list_kept, buf, n); s_list_kept_n = n; return true; }
size_t plat_list_load(char *buf, size_t cap)
{
    if (s_list_kept_n > cap) return 0;
    lv_memcpy(buf, s_list_kept, s_list_kept_n);
    return s_list_kept_n;
}

static bool toggle_haptics(void) { s_haptics = !s_haptics; if (s_haptics) s_haptic_events++; return s_haptics; }
static bool haptics_on(void) { return s_haptics; }
static bool toggle_rooms(void) { targets_show_rooms(!targets_rooms_shown()); return targets_rooms_shown(); }
static bool rooms_on(void) { return targets_rooms_shown(); }
static bool s_wake_home;
static bool toggle_wake_home(void) { s_wake_home = !s_wake_home; app_set_wake_home(s_wake_home); return s_wake_home; }
static bool wake_home_on(void) { return s_wake_home; }
/* Display screen: values only; the browser's screen does not dim or turn */
static int s_bright = 80, s_rot;
static bool toggle_demo(void) { bool on = !app_demo(); app_set_demo(on); return on; }
static int brightness(int d) { s_bright += d * 5; s_bright = s_bright < 5 ? 5 : s_bright > 100 ? 100 : s_bright; return s_bright; }
static int rotation(int d) { s_rot = (s_rot + d) & 3; return s_rot; }
/* Display > Colours: kept by the page (localStorage), which starts a new instance with it */
static int s_pal_saved;
static int palette(int set)
{
    if (set < 0) return s_pal_saved;
    s_pal_saved = set;
    s_restart = 3;
    return set;
}
EXPORT(set_palette) void set_palette(int i) { s_pal_saved = i; palette_set(i); }
EXPORT(palette_saved) int palette_saved(void) { return s_pal_saved; }
static void welcome_done(void) {}

static const ui_cb_t s_ui_cb = {
    .on_tap = app_on_tap,
    .on_back = app_on_back,
    .on_ring = app_on_ring,
    .on_wish = app_on_wish,
    .on_swipe = app_on_swipe,
    .on_menu = app_on_menu,
    .on_menu_hover = app_on_menu_hover,
    .on_menu_pick = app_on_menu_pick,
    .toggle_haptics = toggle_haptics,
    .haptics_on = haptics_on,
    .toggle_rooms = toggle_rooms,
    .rooms_on = rooms_on,
    .toggle_wake_home = toggle_wake_home,
    .wake_home_on = wake_home_on,
    .toggle_demo = toggle_demo,
    .demo_on = app_demo,
    .brightness = brightness,
    .rotation = rotation,
    .palette = palette,
    .on_welcome_done = welcome_done,
};

/* ------------------------------------------- usbdisk.c, simulated ---- */
static usbdisk_state_t s_usb = USBDISK_OFF;
static uint32_t s_usb_since;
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
    if (s_usb == USBDISK_FINISHING && t > 1000) s_usb = USBDISK_OFF;
}

/* ------------------------------------------- netcfg.c, simulated ---- */
static net_info_t s_net = { .ap_ssid = "Knob-1A2B", .ap_pass = "k7m2qp9x" };
static uint32_t s_net_since;
static bool s_net_saved;

static void net_set(net_state_t st, const char *url)
{
    s_net.state = st;
    if (url) lv_strlcpy(s_net.url, url, sizeof s_net.url);
    s_net.gen++;
    s_net_since = s_now;
}

esp_err_t netcfg_start(bool setup)
{
    net_set(!setup && s_net_saved ? NET_CONNECTING : NET_STARTING, "");
    return ESP_OK;
}
void netcfg_stop(void) { net_set(NET_OFF, ""); }
void netcfg_get(net_info_t *out) { *out = s_net; }
bool netcfg_has_wifi(void) { return s_net_saved; }
void settings_request(uint32_t req) { (void)req; }   /* reboot or forget: nothing to do here */

/* starting -> setup (0.3 s) -> a phone joins (3 s); the page's Connect is the JS "phone saves
 * Wi-Fi" button; connecting -> ready (1.5 s) */
static void net_sim(void)
{
    uint32_t t = s_now - s_net_since;
    if (s_net.state == NET_STARTING && t > 300) net_set(NET_SETUP, "http://192.168.4.1/");
    else if (s_net.state == NET_SETUP && t > 3000) net_set(NET_SETUP_JOINED, NULL);
    else if (s_net.state == NET_CONNECTING && t > 1500) {
        s_net_saved = true;
        net_set(NET_READY, "http://192.168.1.57/?t=k7m2qp9x");
    }
}

/* ------------------------------------------ link.c + Home Assistant, simulated ----
 * A fake Home Assistant behind the proxy: answers "sync" with its devices, and "set" by moving
 * the device there at its own pace, reporting states like the blueprint does. Messages take
 * ~40 ms each way, as over a BLE connection. */
typedef struct {
    const char *name, *unit, *kind, *area;
    int min, max, step;       /* tenths */
    int value, target;        /* tenths */
    int rate;                 /* tenths per 100 ms */
    int current;              /* climate: room temperature, tenths */
    const char *presets;      /* cover: its "P" positions, one per preset below;
                                 scene: the brightness it gives each light of its area, in order */
} ha_dev_t;

/* What the blueprint sends: friendly names usually start with the area's name. */
static ha_dev_t s_ha[] = {
    /* a Hue room: three lights and the scenes the Hue app made for it */
    { "Living Room Ceiling",    "%", "light",        "Living Room", 0, 1000, 10, 700, 700, 120 },
    { "Living Room Floor lamp", "%", "light",        "Living Room", 0, 1000, 10, 700, 700, 120 },
    { "Living Room Reading",    "%", "light",        "Living Room", 0, 1000, 10,   0,   0, 120 },
    { "Living Room Relax",      "-", "scene",        "Living Room", 0, 10, 10, 0, 0, 0, 0, "40 50 0" },
    { "Living Room Read",       "-", "scene",        "Living Room", 0, 10, 10, 0, 0, 0, 0, "60 30 100" },
    { "Living Room Concentrate","-", "scene",        "Living Room", 0, 10, 10, 0, 0, 0, 0, "100 100 80" },
    { "Living Room Nightlight", "-", "scene",        "Living Room", 0, 10, 10, 0, 0, 0, 0, "0 5 0" },
    { "Living Room Window left",  "%", "cover",      "Living Room", 0, 1000, 10, 0, 0, 30, 0, "100 60 0" },
    { "Living Room Window right", "%", "cover",      "Living Room", 0, 1000, 10, 0, 0, 30, 0, "100 60 0" },
    { "Living Room Far side",     "%", "cover",      "Living Room", 0, 1000, 10, 0, 0, 30, 0, "100 30 0" },
    { "Thermostat",  "\xC2\xB0", "climate",          "Living Room", 70, 300, 5, 220, 220, 1000, 208 },
    { "Living Room Speaker",    "%", "media_player", "Living Room", 0, 1000, 10, 250, 250, 1000 },
    { "Kitchen Lights",         "%", "light",        "Kitchen",     0, 1000, 10, 1000, 1000, 120 },
    { "Bedroom Blind",          "%", "cover",        "Bedroom",     0, 1000, 10, 0, 0, 30, 0, "100 50 0" },
    { "Bedroom Fan",            "%", "fan",          "Bedroom",     0, 1000, 10, 0, 0, 120 },
};
#define HA_N ((int)(sizeof s_ha / sizeof s_ha[0]))

/* the blueprint's cover presets, most open first */
static const char *const s_ha_presets[] = { "Open", "Default", "Closed" };
#define HA_PRESETS ((int)(sizeof s_ha_presets / sizeof s_ha_presets[0]))

/* The house's energy: solar drifts, the house's use steps now and then, the battery soaks up
 * part of what is left and the grid takes the rest. Sent every 5 s, like the blueprint. */
static int s_en_solar = 2100, s_en_home = 1300, s_en_drift = 37;
static int s_en_day_in = 3200, s_en_day_out = 2100, s_en_day_solar = 6000;   /* Wh */
static int s_gas_day = 2430, s_gas_rate = 420;     /* litres, litres per hour (the heating) */
#define GAS_AVG 3100                               /* litres, an average day this month */
static uint32_t s_en_ms;

static bool s_ha_up, s_ha_paired;
static uint32_t s_ha_tick, s_ha_warm;

/* HA -> knob: writes of up to 240 bytes, lines packed with '\n' like the blueprint does; each
 * write takes ~40 ms. knob -> HA: one line per notification. */
typedef struct { char text[LINK_WRITE_MAX + 1]; uint32_t due; } msg_t;
static msg_t s_rx[48], s_out[8];
static int s_rx_n, s_out_n;
static char s_pack[LINK_WRITE_MAX + 1];    /* the write being filled */
static char s_line[96][LINK_LINE_MAX];     /* lines of the writes that arrived, as link.c queues them */
static int s_line_in, s_line_out;
static bool s_lost;

static void tenths(char *buf, size_t n, int v) { target_format_tenths(v, "", buf, n); }

static void ha_flush(void)
{
    if (!s_pack[0]) return;
    if (s_rx_n < (int)(sizeof s_rx / sizeof s_rx[0])) {
        uint32_t after = s_rx_n ? s_rx[s_rx_n - 1].due : s_now;
        lv_strlcpy(s_rx[s_rx_n].text, s_pack, sizeof s_rx[0].text);
        s_rx[s_rx_n++].due = (after > s_now ? after : s_now) + 40;   /* one after another */
    }
    s_pack[0] = 0;
}

static void ha_send(const char *text)
{
    size_t have = lv_strlen(s_pack), n = lv_strlen(text);
    if (have && have + 1 + n > LINK_WRITE_MAX) { ha_flush(); have = 0; }
    if (have) s_pack[have++] = '\n';
    lv_strlcpy(s_pack + have, text, sizeof s_pack - have);
}

/* what the knob last got from each device: a state change sends only the lines that differ */
static int s_sent_val[HA_N], s_sent_cur[HA_N];
static const char *s_sent_word[HA_N];

static void ha_state(int i)
{
    const ha_dev_t *d = &s_ha[i];
    char v[16], m[32];
    if (s_sent_val[i] != d->value) {
        tenths(v, sizeof v, d->value);
        lv_snprintf(m, sizeof m, "S %d %s", i, v);
        ha_send(m);
        s_sent_val[i] = d->value;
    }
    const char *word = d->value > 0 ? "on" : "off";
    if (!lv_strcmp(d->kind, "cover")) word = d->value != d->target ? (d->target > d->value ? "opening" : "closing")
                                         : d->value > 0 ? "open" : "closed";
    else if (!lv_strcmp(d->kind, "media_player")) word = "paused";
    else if (!lv_strcmp(d->kind, "scene")) word = "scene";
    else if (!lv_strcmp(d->kind, "climate")) word = d->value > d->current ? "heating" : "idle";
    if (!s_sent_word[i] || lv_strcmp(s_sent_word[i], word)) {
        lv_snprintf(m, sizeof m, "X %d %s", i, word);
        ha_send(m);
        s_sent_word[i] = word;
    }
    if (d->current && s_sent_cur[i] != d->current) {
        tenths(v, sizeof v, d->current);
        lv_snprintf(m, sizeof m, "C %d %s", i, v);
        ha_send(m);
        s_sent_cur[i] = d->current;
    }
}

static void ha_energy(void)
{
    char m[40];
    int batt = s_en_solar > s_en_home ? -LV_MIN((s_en_solar - s_en_home) * 2 / 3, 1500) : LV_MIN(s_en_home - s_en_solar, 800);
    int grid = s_en_home - s_en_solar - batt;
    lv_snprintf(m, sizeof m, "E grid %d", grid);          ha_send(m);
    lv_snprintf(m, sizeof m, "E solar %d", s_en_solar);   ha_send(m);
    lv_snprintf(m, sizeof m, "E battery %d", batt);       ha_send(m);
    lv_snprintf(m, sizeof m, "E home %d", s_en_home);     ha_send(m);
    char v[16];
    tenths(v, sizeof v, s_en_day_in / 100);  lv_snprintf(m, sizeof m, "E day_in %s", v);    ha_send(m);
    tenths(v, sizeof v, s_en_day_out / 100); lv_snprintf(m, sizeof m, "E day_out %s", v);   ha_send(m);
    tenths(v, sizeof v, s_en_day_solar / 100); lv_snprintf(m, sizeof m, "E day_solar %s", v); ha_send(m);
    lv_snprintf(m, sizeof m, "E gas_day %d", s_gas_day);   ha_send(m);
    lv_snprintf(m, sizeof m, "E gas_rate %d", s_gas_rate); ha_send(m);
    lv_snprintf(m, sizeof m, "E gas_avg %d", GAS_AVG);     ha_send(m);
}

/* The car charges slowly at home; the chargers' spots come and go; the bell is the charge wish. */
static int s_car_batt = 520, s_car_wish, s_chg_free[2] = { 1, 0 };
static uint32_t s_car_sim_ms;

static void ha_car(void)
{
    char m[48];
    lv_snprintf(m, sizeof m, "K battery %d", s_car_batt / 10); ha_send(m);
    ha_send("K limit 80");
    lv_snprintf(m, sizeof m, "K range %d", s_car_batt * 49 / 100); ha_send(m);
    ha_send(s_car_batt < 800 ? "K power 11" : "K power 0");
    ha_send(s_car_batt < 800 ? "K charging 1" : "K charging 0");
    ha_send("K plugged 1");
    lv_snprintf(m, sizeof m, "K wish %d", s_car_wish); ha_send(m);
    ha_send(s_car_batt < 800 ? "T charging" : "T online");
    ha_send("K inside 19.5");
    ha_send("K outside 7.8");
    ha_send(s_car_wish ? "K climate 1" : "K climate 0");
    ha_send("K locked 1");
    ha_send("K doors 0");
    ha_send("K door_fl 0");
    ha_send("K door_fr 0");
    ha_send("K door_rl 0");
    ha_send(s_chg_free[0] ? "K door_rr 0" : "K door_rr 1");
    ha_send("K windows 0");
    ha_send(s_chg_free[0] ? "K trunk 0" : "K trunk 1");
    ha_send("K frunk 0");
    ha_send("K sentry 1");
    ha_send("K tyre_fl 2.9");
    ha_send("K tyre_fr 2.9");
    ha_send("K tyre_rl 2.5");
    ha_send("K tyre_rr 2.9");
    lv_snprintf(m, sizeof m, "J 0 %d 2 Abtstraat", s_chg_free[0]); ha_send(m);
    lv_snprintf(m, sizeof m, "J 1 %d 2 Jan v. Abbenbroek", s_chg_free[1]); ha_send(m);
}

static void car_sim(void)
{
    if (s_now - s_car_sim_ms < 7000) return;
    s_car_sim_ms = s_now;
    if (s_car_batt < 800) s_car_batt += 3;
    s_chg_free[(s_now / 7000) % 2] = (int)((s_now / 3000) % 3);
}

static void energy_sim(void)
{
    if (s_now - s_en_ms < 5000) return;
    s_en_ms = s_now;
    s_en_solar += s_en_drift * 5;
    if (s_en_solar > 3600 || s_en_solar < 300) s_en_drift = -s_en_drift;
    s_en_home = s_en_home > 2000 ? 900 : s_en_home + 230;     /* a kettle, now and then */
    s_en_day_solar += s_en_solar * 5 / 3600;
    int net = s_en_home - s_en_solar;
    if (net > 0) s_en_day_in += net * 5 / 3600 + 1; else s_en_day_out += -net * 5 / 3600 / 3;
    s_gas_rate = s_gas_rate ? 0 : 420;                       /* the boiler cycles */
    s_gas_day += s_gas_rate * 5 * 20 / 3600;                 /* a fast day, so it shows */
}

/* digits at *p as a number, -1 if none; *p moves past them */
static int parse_uint(const char **p)
{
    int v = -1;
    while (**p >= '0' && **p <= '9') v = (v < 0 ? 0 : v * 10) + (*(*p)++ - '0');
    return v;
}

static void ha_handle(const char *cmd)
{
    if (lv_strcmp(cmd, "energy") == 0) {           /* the knob asks; nothing is pushed */
        ha_energy();
    } else if (lv_strcmp(cmd, "car") == 0) {
        ha_car();
    } else if (lv_strncmp(cmd, "wish ", 5) == 0) {
        s_car_wish = cmd[5] == '1';
        ha_car();
    } else if (lv_strncmp(cmd, "sync", 4) == 0) {
        char m[LINK_LINE_MAX], a[16], b[16], c[16];
        for (int i = 0; i < HA_N; i++) { s_sent_val[i] = s_sent_cur[i] = -99999; s_sent_word[i] = NULL; }
        ha_send("V 2");                            /* TARGETS_PROTOCOL */
        lv_snprintf(m, sizeof m, "L %d", HA_N);
        ha_send(m);
        for (int k = 0; k < HA_PRESETS; k++) {
            lv_snprintf(m, sizeof m, "N %d %s", k, s_ha_presets[k]);
            ha_send(m);
        }
        for (int i = 0; i < HA_N; i++) {
            tenths(a, sizeof a, s_ha[i].min); tenths(b, sizeof b, s_ha[i].max); tenths(c, sizeof c, s_ha[i].step);
            lv_snprintf(m, sizeof m, "D %d %s %s %s %s %s", i, a, b, c, s_ha[i].unit, s_ha[i].name);
            ha_send(m);
            lv_snprintf(m, sizeof m, "R %d %s %s", i, s_ha[i].kind, s_ha[i].area);
            ha_send(m);
            if (s_ha[i].presets && !lv_strcmp(s_ha[i].kind, "cover")) {
                lv_snprintf(m, sizeof m, "P %d %s", i, s_ha[i].presets);
                ha_send(m);
            }
            ha_state(i);
        }
        ha_energy();
        ha_car();
        ha_send("Z");                              /* the sync is complete */
    } else if (lv_strncmp(cmd, "set ", 4) == 0) {
        /* "set <slot> <value>" or "set <slot>,<slot>,... <value>" */
        int slots[HA_N], n = 0;
        const char *p = cmd + 4;
        for (;;) {
            int slot = parse_uint(&p);
            if (slot >= 0 && slot < HA_N && n < HA_N) slots[n++] = slot;
            if (*p != ',') break;
            p++;
        }
        if (n == 0 || *p != ' ') return;
        p++;
        int frac = 0, neg = *p == '-';
        if (neg) p++;
        int v = parse_uint(&p);
        if (v < 0) v = 0;
        if (*p == '.' && p[1] >= '0' && p[1] <= '9') frac = p[1] - '0';
        v = v * 10 + frac;
        for (int k = 0; k < n; k++) {
            ha_dev_t *d = &s_ha[slots[k]];
            if (!lv_strcmp(d->kind, "scene")) {    /* scene.turn_on: its lights, in order */
                const char *q = d->presets;
                for (int i = 0; i < HA_N && *q; i++) {
                    if (lv_strcmp(s_ha[i].kind, "light") || lv_strcmp(s_ha[i].area, d->area)) continue;
                    while (*q == ' ') q++;
                    int pct = parse_uint(&q);
                    s_ha[i].target = (pct < 0 ? 0 : pct) * 10;
                }
                continue;
            }
            d->target = neg ? -v : v;
        }
    }
    ha_flush();
}

static void ha_sim(void)
{
    /* knob -> HA */
    for (int i = 0; i < s_out_n;) {
        if (s_out[i].due > s_now) { i++; continue; }
        if (s_ha_up) ha_handle(s_out[i].text);
        s_out[i] = s_out[--s_out_n];
    }
    /* devices move towards their targets; HA reports each change */
    if (s_now - s_ha_tick < 100) return;
    s_ha_tick = s_now;
    for (int i = 0; i < HA_N; i++) {
        ha_dev_t *d = &s_ha[i];
        if (d->value == d->target) continue;
        int diff = d->target - d->value;
        d->value += diff > d->rate ? d->rate : diff < -d->rate ? -d->rate : diff;
        if (s_ha_up) ha_state(i);
    }
    ha_flush();                                 /* one write per tick for all that changed */
    /* the room warms up towards the thermostat, slowly */
    if (s_now - s_ha_warm < 3000) return;
    s_ha_warm = s_now;
    for (int i = 0; i < HA_N; i++) {
        ha_dev_t *d = &s_ha[i];
        if (!d->current || d->current == d->value) continue;
        d->current += d->value > d->current ? 1 : -1;
        if (s_ha_up) ha_state(i);
    }
    ha_flush();
}

bool link_connected(void) { return s_ha_up; }
bool link_paired(void) { return s_ha_paired; }
bool link_send(const char *text)
{
    if (!s_ha_up || s_out_n >= (int)(sizeof s_out / sizeof s_out[0])) return false;
    lv_strlcpy(s_out[s_out_n].text, text, LINK_LINE_MAX);
    s_out[s_out_n++].due = s_now + 40;
    return true;
}
static bool queue_line(const char *line, void *ctx)
{
    (void)ctx;
    if (s_line_in - s_line_out >= (int)(sizeof s_line / sizeof s_line[0])) return false;
    lv_strlcpy(s_line[s_line_in++ % (int)(sizeof s_line / sizeof s_line[0])], line, LINK_LINE_MAX);
    return true;
}

bool link_recv(char *line, size_t n)
{
    /* the writes that have arrived, split like link.c does */
    while (s_rx_n && s_rx[0].due <= s_now) {
        if (lines_split(s_rx[0].text, LINK_LINE_MAX, queue_line, NULL) < 0) s_lost = true;
        for (int k = 1; k < s_rx_n; k++) s_rx[k - 1] = s_rx[k];
        s_rx_n--;
    }
    if (s_line_out == s_line_in) return false;
    lv_strlcpy(line, s_line[s_line_out++ % (int)(sizeof s_line / sizeof s_line[0])], n);
    return true;
}

bool link_lost(void)
{
    bool lost = s_lost;
    s_lost = false;
    return lost;
}
void link_hurry(bool on) { (void)on; }      /* no radio here */

/* ---------------------------------------------------------------- exports ---- */
static uint32_t s_last_ms;

static uint32_t s_tick_ms;
static uint32_t tick_cb(void) { return s_tick_ms; }
int64_t esp_timer_get_time(void) { return (int64_t)s_tick_ms * 1000; }   /* the radar's clock */

static void display_setup(uint32_t now_ms)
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
    s_last_ms = s_now = now_ms;
}

EXPORT(init) void init(uint32_t now_ms)
{
    display_setup(now_ms);
    ui_create(&s_ui_cb);
    app_init();
}

/* ------------------------------------------------------------- the radar ---- */
static uint8_t *s_map;

EXPORT(restart_wanted) int restart_wanted(void) { return s_restart; }
EXPORT(radar_back) void radar_back(void) { app_home_radar(); }   /* after the radar's Exit */
EXPORT(map_buffer) uint8_t *map_buffer(uint32_t size) { return s_map = malloc(size); }
EXPORT(init_radar) int init_radar(uint32_t now_ms, uint32_t map_size, int simulated)
{
    display_setup(now_ms);
    s_radar = true;
    return radar_web_start(s_map, map_size, simulated != 0, s_tick_ms);
}

/* the feed, fetched by the page: where to ask (lat, lon, radius NM), the answer, or why not */
static double s_area[3];
static char *s_body;
static uint32_t s_body_max;
static char s_why[96];
EXPORT(feed_area) double *feed_area(void)
{
    int r;
    radar_web_area(&s_area[0], &s_area[1], &r);
    s_area[2] = r;
    return s_area;
}
EXPORT(feed_buffer) char *feed_buffer(uint32_t size)      /* kept for the next answers if big enough */
{
    if (size > s_body_max) { s_body = malloc(size + 1); s_body_max = s_body ? size : 0; }
    return s_body;
}
EXPORT(feed_text) char *feed_text(void) { return s_why; }     /* the source's name, or why it failed */
EXPORT(feed_body) int feed_body(uint32_t len)
{
    if (!s_radar || !s_body || len > s_body_max) return 0;
    s_body[len] = 0;
    return radar_web_body(s_body, len, s_tick_ms, s_why);
}
EXPORT(feed_failed) void feed_failed(void) { if (s_radar) radar_web_failed(s_why); }

/* the rain radar, fetched by the page (radar_web.h) */
static int32_t s_wx_need[5];
static char s_wx_why[48];
EXPORT(wx_need) int32_t *web_wx_need(uint32_t time) { return s_radar && radar_web_wx_need(time, s_wx_need) ? s_wx_need : 0; }
EXPORT(wx_on) int web_wx_on(void) { return s_radar && radar_web_wx_need(0, s_wx_need); }
EXPORT(wx_begin) uint8_t *web_wx_begin(uint32_t time, int z, int tx0, int ty0, int nx, int ny)
{
    return s_radar ? radar_web_wx_begin(time, z, tx0, ty0, nx, ny) : 0;
}
EXPORT(wx_copy) int web_wx_copy(int tx, int ty) { return s_radar && radar_web_wx_copy(tx, ty); }
EXPORT(wx_put) int web_wx_put(int tx, int ty) { return s_radar && radar_web_wx_put(tx, ty); }
EXPORT(wx_text) char *web_wx_text(void) { return s_wx_why; }
EXPORT(wx_done) void web_wx_done(int failed) { if (s_radar) radar_web_wx_done(failed ? s_wx_why : 0); }

/* the console's "radar [ac|apt]" (0 state, 1 aircraft, 2 airports), for the page and its tests */
static char s_describe[16384];
EXPORT(radar_describe) char *radar_describe(int what)
{
    s_describe[0] = 0;
    if (s_radar) radar_web_describe(s_describe, sizeof s_describe, what);
    return s_describe;
}

/* Advance LVGL to now_ms and run its timers. Returns the number of refresh cycles that
 * completed (0 = the screen did not change). */
EXPORT(frame) uint32_t frame(uint32_t now_ms)
{
    uint32_t dt = now_ms - s_last_ms;
    if (dt > 1000) dt = 1000;               /* tab was in the background */
    s_last_ms = now_ms;
    s_now = now_ms;
    s_cyc_n = 0;
    if (s_radar) {
        s_tick_ms += dt;
        radar_web_frame(s_tick_ms);
        if (radar_web_exit()) s_restart = 2;
        lv_timer_handler();
        return s_cyc_n;
    }
    usb_sim();
    net_sim();
    ha_sim();
    energy_sim();
    car_sim();
    s_tick_ms += dt;
    app_tick();
    lv_timer_handler();
    return s_cyc_n;
}

EXPORT(fb)            uint16_t *fb(void)             { return s_fb; }
EXPORT(cycle_px)      uint32_t *cycle_px(void)       { return s_cyc_px; }
EXPORT(cycle_flushes) uint32_t *cycle_flushes(void)  { return s_cyc_flushes; }
EXPORT(areas)         area16_t *areas(void)          { return s_last_area; }
EXPORT(area_count)    uint32_t area_count(void)      { return s_last_areas; }
EXPORT(haptic_events) uint32_t haptic_events(void)   { return s_haptic_events; }

EXPORT(touch) void touch(int x, int y, int pressed)
{
    s_tx = (int16_t)x;
    s_ty = (int16_t)y;
    s_pressed = pressed != 0;
}

/* one detent, dt_ms since the previous one (main.c -> app_knob) */
EXPORT(knob) void knob(int delta, uint32_t dt_ms)
{
    if (!s_radar) app_knob(delta, dt_ms);
    else if (s_haptics) { radar_web_knob(delta); s_haptic_events++; }   /* a tick, or the end stop */
}

/* main.c update_fps(): the device prints its own measured numbers; the preview shows the
 * model's estimate in the same format. */
EXPORT(set_fps) void set_fps(uint32_t fps, uint32_t screens_pct, int te)
{
    char txt[48];
    if (s_radar) return;                    /* the radar shows no fps label */
    lv_snprintf(txt, sizeof txt, "%u fps  %u%% scr/s%s", (unsigned)fps, (unsigned)screens_pct, te ? "  TE" : "");
    ui_set_fps(txt);
}

/* main.c update_battery(), without the ADC. soc < 0 hides it. */
EXPORT(set_battery) void set_battery(int soc, int usb, int charging)
{
    if (!s_radar) ui_set_battery(soc, usb != 0, charging != 0);
}

/* main.c wake_display(): the screen comes back on the room summary */
EXPORT(wake) void wake(void) { if (!s_radar) app_wake(); }   /* the radar comes back as it was */

/* USB drive: what a settings button would call, and the computer's side. */
EXPORT(usb_open)  int  usb_open(void)          { return s_radar ? 0 : ui_open_usb_drive(); }
EXPORT(usb_state) int  usb_state(void)         { return s_usb; }
EXPORT(usb_eject) void usb_eject(void)         { if (s_usb == USBDISK_CONNECTED) s_usb = USBDISK_EJECTED; }
EXPORT(set_sd)    void set_sd(int present)     { s_sd_present = present != 0; }

/* Home Assistant through the proxy: on = the proxy connects (and is remembered) */
EXPORT(ha_connect) void ha_connect(int on) { s_ha_up = on != 0; if (on) s_ha_paired = true; }
EXPORT(ha_connected) int ha_connected(void) { return s_ha_up; }
/* lines as if from Home Assistant, '\n' between them: write them to ha_text(), then ha_inject() */
static char s_inject[LINK_WRITE_MAX + 1];
EXPORT(ha_text) char *ha_text(void) { return s_inject; }
EXPORT(ha_inject) void ha_inject(void)
{
    if (!s_ha_up) return;
    for (char *p = s_inject, *e; *p; p = e + (*e != 0)) {
        for (e = p; *e && *e != '\n'; e++) {}
        char c = *e;
        *e = 0;
        if (*p) ha_send(p);
        *e = c;
    }
    ha_flush();
    s_inject[0] = 0;
}

/* Wi-Fi setup: what the phone does on the setup page */
EXPORT(net_state) int net_state(void) { return s_net.state; }
EXPORT(net_phone_save) void net_phone_save(void)
{
    if (s_net.state == NET_SETUP || s_net.state == NET_SETUP_JOINED || s_net.state == NET_FAILED) {
        lv_strlcpy(s_net.ssid, "Home", sizeof s_net.ssid);
        net_set(NET_CONNECTING, NULL);
    }
}
EXPORT(welcome) void welcome(void) { if (!s_radar) ui_open_network(true); }
