/* radar.c — see radar.h */
#include "radar.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_system.h"
#include "display.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "lvgl.h"
#include "power.h"
#include "radar_json.h"
#include "radar_map.h"
#include "radar_mem.h"
#include "radar_model.h"
#include "radar_net.h"
#include "radar_photo.h"
#include "radar_prof.h"
#include "radar_ui.h"
#include "radar_wx.h"
#include "settings.h"

static const char *TAG = "radar";

#define BOOT_RADAR   0x52414452u      /* "RADR" */
#define BOOT_BACK    0x4241434Bu      /* "BACK": Exit, back to the knob's Radar cover */
#define START_ZOOM   17               /* 47.6 NM: the Radar cover's picture, out to the coast */
#define BATCH        1200             /* aircraft read from one answer, before the nearest are kept */
#define ASK_MARGIN   1.15f            /* ask for a little past the edge: aircraft coming in */

extern const uint8_t map_start[] asm("_binary_radar_map_bin_start");
extern const uint8_t map_end[] asm("_binary_radar_map_bin_end");

RTC_NOINIT_ATTR static uint32_t s_boot;
static bool s_on;
static rmap_t s_map;
static rm_t s_m;
static rj_ac_t *s_batch;              /* PSRAM */
static int s_nb;
static double s_lat, s_lon;          /* home */
static double s_clat, s_clon;        /* the centre: home, or an airport (s_map.centre) */

static bool s_back;

bool radar_boot_requested(void)
{
    bool r = s_boot == BOOT_RADAR;
    s_back = s_boot == BOOT_BACK;
    s_boot = 0;                       /* once: a crash in the radar comes back to normal */
    s_on = r;                         /* from the start: the console never takes it for the knob's screens */
    return r;
}

void radar_request(void)
{
    s_boot = BOOT_RADAR;
    esp_restart();
}

bool radar_active(void) { return s_on; }
bool radar_came_back(void) { return s_back; }

static void exit_cb(void)
{
    s_boot = BOOT_BACK;
    esp_restart();
}
static void zoomed_cb(float range) { radar_net_area(s_clat, s_clon, range * ASK_MARGIN + 1); }

static void centre_at(int k, double *lat, double *lon)
{
    *lat = k > 0 ? s_map.centre[k].lat / 1e6 : s_lat;      /* 0: home itself, not where it was baked */
    *lon = k > 0 ? s_map.centre[k].lon / 1e6 : s_lon;
}

/* with the display lock held (the UI's): the model around centre k, remembered for next time */
static void centred_cb(int k)
{
    centre_at(k, &s_clat, &s_clon);
    rm_centre(&s_m, &s_map, s_clat, s_clon);
    char id[5] = "";
    if (k > 0) snprintf(id, sizeof id, "%.4s", s_map.centre[k].ident);
    settings_radar_centre(id);
    ESP_LOGI(TAG, "centred on %s", k > 0 ? id : "home");
}

/* with the display lock held (the UI's): a layer or setting changed, kept for next time */
static void prefs_cb(const radar_prefs_t *p)
{
    settings_radar_prefs(p->layers, (p->status ? RADAR_SHOW_STATUS : 0) | (p->fps ? RADAR_SHOW_FPS : 0) |
                         (p->zoom ? RADAR_SHOW_ZOOM : 0), p->limit,
                         (uint8_t)((p->motion & RADAR_MOTION_RATE) | (p->fine ? RADAR_MOTION_FINE : 0)));
}

/* with the display lock held (the UI's): an aircraft was tapped; its photo comes in the photo task */
static void photo_cb(uint32_t hex, const char *reg) { radar_photo_want(hex, reg); }

/* in the photo task: the copy into the card is all that waits for the display */
static void photo_ready(uint32_t hex, const uint16_t *px, int w, int h, const char *credit)
{
    if (display_lock(-1)) {
        radar_ui_photo(hex, px, w, h, credit);
        display_unlock();
    }
}

/* the rain radar: what the scope shows (display lock held: the UI's) ... */
static void wx_cb(bool on, double lat, double lon, float range) { radar_wx_want(on, lat, lon, range); }

/* ... and its picture, in its task: the UI takes a reference, and draws the background again */
static void wx_ready(wx_grid_t *g, const char *why)
{
    if (display_lock(-1)) {
        radar_ui_wx(g, why);
        display_unlock();
    }
}

/* The background (water, rings, runways, paths) is drawn here, from the snapshot the UI took,
 * with no lock held: on core 0 at 240 MHz while LVGL goes on drawing on core 1, then swapped in
 * under the lock. A newer request while it draws: once more after (the notification counts). */
static TaskHandle_t s_bg_task;
static void bg_kick(void) { xTaskNotifyGive(s_bg_task); }
/* radar_perf_text(): backgrounds drawn here and their time, running totals (us wraps: differences) */
static volatile uint32_t s_bg_n, s_bg_us, s_bg_max_us;

static void bg_task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        power_render_begin();
        int64_t t0 = esp_timer_get_time();
        bool drawn = radar_ui_bg_work();
        uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
        power_render_end();
        if (drawn) {
            s_bg_us += us;
            if (us > s_bg_max_us) s_bg_max_us = us;
            s_bg_n++;
        }
        if (drawn && display_lock(-1)) {
            radar_ui_bg_swap();
            display_unlock();
        }
    }
}

/* .bg once its task is there (radar_start): without, the UI draws the background itself */
static radar_ui_cb_t s_ui_cb = { .exit = exit_cb, .zoomed = zoomed_cb, .centred = centred_cb, .prefs = prefs_cb,
                                 .photo = photo_cb, .wx = wx_cb };

static void collect(const rj_ac_t *a, void *ctx)
{
    if (s_nb < BATCH && (a->have & RJ_POS)) s_batch[s_nb++] = *a;
}

static double s_k;                    /* for the sort: cos(lat) */
static double dist2(const rj_ac_t *a)
{
    double dy = a->lat - s_clat, dx = (a->lon - s_clon) * s_k;
    return dx * dx + dy * dy;
}
static int nearer(const void *x, const void *y)
{
    double a = dist2(x), b = dist2(y);
    return (a > b) - (a < b);
}

static void failed_cb(const char *why)
{
    if (display_lock(-1)) {
        radar_ui_row(RADAR_ROW_TRAFFIC, RADAR_FAILED, why);
        radar_ui_polled(false, why);
        display_unlock();
    }
}

/* parsed with no lock held (it takes a while), then into the model at once */
static void body_cb(const char *json, size_t len, uint32_t first_ms, const char *source)
{
    s_nb = 0;
    double t;
    uint32_t t0 = rp_t0();
    if (rj_parse(json, len, collect, NULL, &t) < 0) {
        char why[48];
        snprintf(why, sizeof why, "%s: not a feed answer", source);
        failed_cb(why);
        return;
    }
    if (s_nb > RM_MAX) {
        s_k = cos(s_clat * GEO_RAD);
        qsort(s_batch, s_nb, sizeof *s_batch, nearer);
        s_nb = RM_MAX;
    }
    if (!display_lock(-1)) return;
    /* now, not when it came: parsing and the lock took a while, the ages count it */
    rm_answer(&s_m, s_batch, s_nb, t, first_ms, (uint32_t)(esp_timer_get_time() / 1000));
    char row[32];
    snprintf(row, sizeof row, "%d aircraft", s_m.n);
    radar_ui_row(RADAR_ROW_TRAFFIC, RADAR_OK, row);
    radar_ui_polled(true, NULL);
    display_unlock();
    rp_end(RP_POLL, t0);
}

static void wifi_cb(int state, const char *text)
{
    if (display_lock(-1)) {
        radar_ui_row(RADAR_ROW_WIFI, state, text);
        if (state == RADAR_OK) radar_ui_row(RADAR_ROW_TRAFFIC, RADAR_BUSY, "asking");
        display_unlock();
    }
}

static const radar_net_cb_t s_net_cb = { .body = body_cb, .failed = failed_cb, .wifi = wifi_cb };

static bool s_loading;

void radar_loading(void)
{
    if (s_loading || !display_lock(-1)) return;
    radar_ui_loading(&s_ui_cb);
    radar_ui_row(RADAR_ROW_MAP, RADAR_BUSY, "loading");
    display_unlock();
    s_loading = true;
}

void radar_start(void)
{
    radar_loading();
    bool ok = rmap_load(&s_map, map_start, (size_t)(map_end - map_start));
    if (!settings_radar_home(&s_lat, &s_lon)) {   /* none from Home Assistant yet: the map's */
        s_lat = s_map.lat;
        s_lon = s_map.lon;
    }
    int centre = 0;                               /* the last one, if this map has it */
    char saved[5];
    snprintf(saved, sizeof saved, "%s", settings_get().radar_centre);
    for (int k = 1; ok && saved[0] && k < s_map.n_centre; k++)
        if (!strncmp(s_map.centre[k].ident, saved, 4)) centre = k;
    if (ok) centre_at(centre, &s_clat, &s_clon);
    /* Wi-Fi joins while the scope is built: the first ask goes out once the map is up */
    if (display_lock(-1)) {
        radar_ui_row(RADAR_ROW_TRAFFIC, RADAR_WAIT, "after Wi-Fi");
        display_unlock();
    }
    bool net = ok && radar_net_start(&s_net_cb);
    if (ok && !net) ESP_LOGW(TAG, "no Wi-Fi: nothing to show");
    if (net && !radar_photo_start(photo_ready)) ESP_LOGW(TAG, "no aircraft photos: no memory");
    if (net && !radar_wx_start(wx_ready)) ESP_LOGW(TAG, "no rain radar: no memory");
    ok = ok && rm_init(&s_m, &s_map, s_clat, s_clon);
    s_batch = ok ? RADAR_CALLOC(BATCH, sizeof *s_batch) : NULL;
    ok = ok && s_batch;
    /* the background task: core 0, above the photos (1), below the feed (3); stack in PSRAM */
    if (ok && xTaskCreatePinnedToCoreWithCaps(bg_task, "radar_bg", 6 * 1024, NULL, 2, &s_bg_task, 0,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS)
        s_ui_cb.bg = bg_kick;
    else if (ok)
        ESP_LOGW(TAG, "no background task: drawn under the lock");
    settings_t set = settings_get();
    const radar_prefs_t prefs = { .layers = set.radar_layers, .status = set.radar_flags & RADAR_SHOW_STATUS,
                                  .fps = set.radar_flags & RADAR_SHOW_FPS, .zoom = set.radar_flags & RADAR_SHOW_ZOOM,
                                  .limit = set.radar_limit, .motion = set.radar_motion & RADAR_MOTION_RATE,
                                  .fine = set.radar_motion & RADAR_MOTION_FINE };
    if (display_lock(-1)) {
        radar_ui_prefs(&prefs);
        ok = ok && radar_ui_open(&s_map, &s_m, START_ZOOM, centre, s_lat, s_lon);
        char row[32];
        snprintf(row, sizeof row, "%d airports", s_map.n_apt);
        radar_ui_row(RADAR_ROW_MAP, ok ? RADAR_OK : RADAR_FAILED, ok ? row : "no memory");
        display_unlock();
    }
    ESP_LOGI(TAG, "map %s, home %.4f %.4f, centre %.4f %.4f, %u bytes PSRAM free", ok ? "loaded" : "FAILED", s_lat,
             s_lon, s_clat, s_clon, (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    if (!ok) return;
    radar_net_area(s_clat, s_clon, rmap_zoom_nm(&s_map, START_ZOOM) * ASK_MARGIN + 1);   /* asking starts */
}

bool radar_knob(int delta)
{
    bool moved = false;
    uint32_t t = rp_t0();
    if (display_lock(50)) {
        rp_end(RP_LOCK, t);
        moved = radar_ui_knob(delta);
        display_unlock();
    }
    return moved;
}

/* "radar zoom": a detent run by LVGL itself, as a turn would be, then the frame it asks for */
typedef struct { int delta; bool moved; int64_t knob_us, frame_us; SemaphoreHandle_t done; } zoom_job_t;

static void zoom_async(void *arg)
{
    zoom_job_t *j = arg;
    int64_t t = esp_timer_get_time();
    j->moved = radar_ui_knob(j->delta);
    int64_t t1 = esp_timer_get_time();
    lv_refr_now(NULL);
    j->frame_us = esp_timer_get_time() - t1;
    j->knob_us = t1 - t;
    xSemaphoreGive(j->done);
}

static const char *zoom_bench(int n, int gap)
{
    static zoom_job_t j;
    if (!j.done) j.done = xSemaphoreCreateBinary();
    if (display_is_asleep()) return "the screen is off: wake first";
    if (n < 1) n = 1;
    if (n > 20) n = 20;
    rp_reset();
    int64_t sum_k = 0, sum_f = 0, max_t = 0;
    int runs = 0;
    printf("zoom: %d in, %d out, %d ms apart (detent = labels + background at once; frame = drawn and sent)\n", n, n, gap);
    for (int i = 0; i < 2 * n; i++) {
        j.delta = i < n ? 1 : -1;
        if (!display_lock(500)) return "display busy";
        lv_async_call(zoom_async, &j);
        display_unlock();
        if (xSemaphoreTake(j.done, pdMS_TO_TICKS(3000)) != pdTRUE) return "LVGL did not run it";
        if (j.moved) {
            printf("  %-3s %6.1f NM  detent %6.2f ms  frame %6.2f ms  total %6.2f ms\n", j.delta > 0 ? "in" : "out",
                   radar_ui_range(), j.knob_us / 1e3, j.frame_us / 1e3, (j.knob_us + j.frame_us) / 1e3);
            sum_k += j.knob_us;
            sum_f += j.frame_us;
            if (j.knob_us + j.frame_us > max_t) max_t = j.knob_us + j.frame_us;
            runs++;
        }
        vTaskDelay(pdMS_TO_TICKS(gap));
    }
    if (runs)
        printf("  avg detent %.2f ms  frame %.2f ms  total %.2f ms  max total %.2f ms\n", sum_k / 1e3 / runs,
               sum_f / 1e3 / runs, (sum_k + sum_f) / 1e3 / runs, max_t / 1e3);
    char buf[1400];
    rp_text(buf, sizeof buf, false);
    fputs(buf, stdout);
    return NULL;
}

/* "radar prof watch": a line a second, each second's own */
static void prof_watch(int secs)
{
    rp_reset();
    char buf[600];
    for (int i = 0; i < secs; i++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        rp_line(buf, sizeof buf, true);
        printf("%3d s  %s\n", i + 1, buf);
    }
}

static const char USAGE[] =
    "radar                      the state\n"
    "radar ac|apt               the aircraft or airports on the scope, where\n"
    "radar prof                 where the time went since the last reset (avg/max/last ms, % of the time)\n"
    "radar prof reset|on|off    start counting again; stop or start timing\n"
    "radar prof watch [s]       a line a second for s seconds (10): count avg/max ms of each section\n"
    "radar zoom [n] [ms]        n detents in, then out (4), ms apart (300): each timed, then the sections\n"
    "radar set                  the layers and settings\n"
    "radar set <what> <value>   a layer or setting, as the rings set it (saved): e.g. weather off, fine on,\n"
    "                           motion 20|30|60, limit 50|100|200|0\n"
    "radar set blit off|on      LVGL draws the aircraft symbols, not the radar (not saved): to compare\n"
    "radar bg                   the background task: draws a second, avg and max ms";

/* the console's "radar ...": formatted under the display lock, printed after it */
const char *radar_console(int argc, char **argv)
{
    const char *w = argc > 1 ? argv[1] : "";
    if (!strcmp(w, "help")) {
        puts(USAGE);
        return NULL;
    }
    if (!strcmp(w, "prof")) {                       /* works outside the radar too: the last numbers */
        const char *a = argc > 2 ? argv[2] : "";
        if (!strcmp(a, "reset")) rp_reset();
        else if (!strcmp(a, "on")) { rp_reset(); rp_on = true; }
        else if (!strcmp(a, "off")) rp_on = false;
        else if (!strcmp(a, "watch")) prof_watch(argc > 3 ? atoi(argv[3]) > 0 ? atoi(argv[3]) : 10 : 10);
        else if (a[0]) return USAGE;
        else {
            char buf[1400];
            rp_text(buf, sizeof buf, false);
            fputs(buf, stdout);
        }
        return NULL;
    }
    if (!s_on) return "not in the radar (open radar)";
    if (!strcmp(w, "zoom")) return zoom_bench(argc > 2 ? atoi(argv[2]) : 4, argc > 3 ? atoi(argv[3]) : 300);
    if (!strcmp(w, "bg")) {
        char buf[96];
        radar_perf_text(buf, sizeof buf);
        puts(buf + (buf[0] == '\n'));
        return NULL;
    }
    if (!strcmp(w, "set")) {
        char buf[256];
        if (!display_lock(500)) return "display busy";
        const char *err = argc > 3 ? radar_ui_set(argv[2], argv[3]) : argc == 2 ? NULL : radar_ui_set(NULL, NULL);
        radar_ui_settings_text(buf, sizeof buf);
        display_unlock();
        if (err) return err;
        fputs(buf, stdout);
        return NULL;
    }
    int what = !strcmp(w, "ac") ? RADAR_DESCRIBE_AIRCRAFT : !strcmp(w, "apt") ? RADAR_DESCRIBE_AIRPORTS : RADAR_DESCRIBE_STATE;
    if (w[0] && what == RADAR_DESCRIBE_STATE) return USAGE;
    const size_t n = 8192;
    char *buf = RADAR_CALLOC(n, 1);
    if (!buf) return "out of memory";
    if (!display_lock(500)) {
        RADAR_FREE(buf);
        return "display busy";
    }
    radar_ui_describe(buf, n, what);
    display_unlock();
    fputs(buf, stdout);
    RADAR_FREE(buf);
    return NULL;
}

bool radar_fps_wanted(void) { return s_on && radar_ui_fps_wanted(); }
void radar_fps(const char *text) { radar_ui_fps(text); }

void radar_perf_text(char *buf, size_t n)
{
    static uint32_t last_n, last_us;
    static int64_t last_t;
    int64_t now = esp_timer_get_time();
    uint32_t cnt = s_bg_n, us = s_bg_us, max_us = s_bg_max_us;
    s_bg_max_us = 0;
    float secs = last_t ? (now - last_t) / 1e6f : 1.0f;
    uint32_t k = cnt - last_n;
    unsigned avg = k ? (unsigned)(((us - last_us) / k + 500) / 1000) : 0;
    last_n = cnt; last_us = us; last_t = now;
    if (!s_bg_task) { snprintf(buf, n, "\nbg on the lvgl task"); return; }
    snprintf(buf, n, "\nbg %u/s  %u ms  max %u (core 0)", (unsigned)(k / secs + 0.5f), avg,
             (unsigned)((max_us + 500) / 1000));
}

void radar_sleep(void) { radar_net_pause(true); }
void radar_wake(void) { radar_net_pause(false); }
