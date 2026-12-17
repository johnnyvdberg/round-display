/* radar_wx.c — see radar_wx.h */
#include "radar_wx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "radar_mem.h"
#include "radar_net.h"
#include "radar_prof.h"
#define STBI_NO_STDIO
#include "stb_image.h"            /* declarations; built in radar_stb.c */

static const char *TAG = "radar_wx";

#define USER_AGENT "knob-radar/1.0 (+https://github.com/johnnyvdberg/round-display)"
#define MAPS       "https://api.rainviewer.com/public/weather-maps.json"
/* 256 px tiles, colour scheme 2 (Universal Blue: the only one left on the free plan), smoothed,
 * snow shown as snow */
#define TILE       "%s%s/256/%d/%d/%d/2/1_1.png"

#define STACK      (16 * 1024)    /* PSRAM: the task never writes flash; TLS, then zlib's tables */
#define JSON_MAX   (16 * 1024)    /* the list of pictures: ~2 KB */
#define PNG_MAX    (96 * 1024)    /* a tile: 1 to 30 KB */
#define CHECK_MS   (5 * 60000)    /* which pictures there are: a new one every 10 minutes */
#define IDLE_MS    30000          /* the task wakes this often anyway (the screen back on) */
#define SETTLE_MS  400            /* a zoom: wait for the knob to rest before fetching */
#define RETRY_MS   60000          /* after a failure; doubling to BACKOFF_MAX_MS */
#define BACKOFF_MAX_MS (10 * 60000)

static radar_wx_cb_t s_ready;
static TaskHandle_t s_task;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static struct { bool on; double lat, lon; float range; uint32_t gen; } s_want;

static wx_grid_t *s_grid[2];      /* PSRAM, from the first time the layer is on */
static wx_grid_t *s_pub;          /* the one handed over last */
static char *s_json, *s_png;
static char s_host[48] = "https://tilecache.rainviewer.com", s_path[64];
static uint32_t s_time;           /* the newest picture's, Unix s */
static uint32_t s_maps_ms, s_fail_until, s_backoff = RETRY_MS;
static esp_http_client_handle_t s_tiles;   /* kept alive between tiles */

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/* -------------------------------------------------------------- fetching ---- */
typedef struct { char *buf; size_t len, max; bool over; } sink_t;
static sink_t s_sink;

static esp_err_t on_http(esp_http_client_event_t *ev)
{
    sink_t *s = &s_sink;
    if (ev->event_id == HTTP_EVENT_ON_DATA && ev->data_len > 0 && esp_http_client_get_status_code(ev->client) == 200) {
        if (s->len + ev->data_len > s->max) {
            s->over = true;
            return ESP_FAIL;
        }
        memcpy(s->buf + s->len, ev->data, ev->data_len);
        s->len += ev->data_len;
    }
    return ESP_OK;
}

static esp_http_client_handle_t client(const char *url)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .event_handler = on_http,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 10000,
        .buffer_size = 2048,
        .user_agent = USER_AGENT,
        .max_redirection_count = 3,
    };
    return esp_http_client_init(&cfg);
}

/* url's body into buf (0-terminated): its length, or -1; *status: HTTP's (0: no answer). The
 * tiles' connection (keep) stays open for the next one */
static int http_get(const char *url, char *buf, size_t size, int *status, bool keep)
{
    s_sink = (sink_t){ .buf = buf, .max = size - 1 };
    *status = 0;
    esp_http_client_handle_t c = keep ? s_tiles : NULL;
    if (c && esp_http_client_set_url(c, url) != ESP_OK) {
        esp_http_client_cleanup(c);
        c = s_tiles = NULL;
    }
    if (!c) c = client(url);
    if (!c) return -1;
    uint32_t t = rp_t0();
    esp_err_t err = esp_http_client_perform(c);
    rp_end(RP_WX_HTTP, t);
    if (err == ESP_OK) *status = esp_http_client_get_status_code(c);
    if (keep && err == ESP_OK) {
        s_tiles = c;
    } else {
        esp_http_client_cleanup(c);
        if (keep) s_tiles = NULL;
    }
    if (err != ESP_OK || *status != 200 || s_sink.over) return -1;
    buf[s_sink.len] = 0;
    return (int)s_sink.len;
}

/* after "key": the string value into out */
static bool jstr(const char *p, const char *key, char *out, size_t n)
{
    if (!p || !(p = strstr(p, key))) return false;
    p += strlen(key);
    while (*p == ' ' || *p == ':') p++;
    if (*p++ != '"') return false;
    size_t k = 0;
    while (*p && *p != '"' && k + 1 < n) {
        if (*p == '\\' && p[1]) p++;
        out[k++] = *p++;
    }
    out[k] = 0;
    return *p == '"';
}

/* the newest radar picture: its time and path (s_time, s_path) */
static bool maps(char *why, size_t n)
{
    int status;
    if (http_get(MAPS, s_json, JSON_MAX, &status, false) < 0) {
        snprintf(why, n, status ? "RainViewer: HTTP %d" : "RainViewer: no answer", status);
        return false;
    }
    char host[sizeof s_host];
    if (jstr(s_json, "\"host\"", host, sizeof host) && !strncmp(host, "https://", 8)) memcpy(s_host, host, sizeof host);
    const char *p = strstr(s_json, "\"radar\""), *end;
    p = p ? strstr(p, "\"past\"") : NULL;
    end = p ? strchr(p, ']') : NULL;
    uint32_t best = 0;
    char path[sizeof s_path] = "";
    while (p && end && (p = strstr(p, "\"time\"")) && p < end) {   /* the last one is the newest */
        uint32_t t = (uint32_t)strtoul(p + 7, NULL, 10);
        char q[sizeof s_path];
        if (t > best && jstr(p, "\"path\"", q, sizeof q) && q[0] == '/') {
            best = t;
            memcpy(path, q, sizeof q);
        }
        p++;
    }
    if (!best) {
        snprintf(why, n, "RainViewer: no picture");
        return false;
    }
    if (best != s_time) ESP_LOGI(TAG, "picture %lu (%s)", (unsigned long)best, path);
    s_time = best;
    memcpy(s_path, path, sizeof path);
    return true;
}

static bool tile(wx_grid_t *g, int z, int x, int y, char *why, size_t n)
{
    char url[160];
    snprintf(url, sizeof url, TILE, s_host, s_path, z, x, y);
    int status, len = http_get(url, s_png, PNG_MAX, &status, true);
    if (len < 0) {
        snprintf(why, n, status ? "Rain: HTTP %d" : "Rain: no answer", status);
        return false;
    }
    int w, h, comp;
    uint32_t t = rp_t0();
    uint8_t *rgba = stbi_load_from_memory((const uint8_t *)s_png, len, &w, &h, &comp, 4);
    bool ok = rgba && wx_put(g, x, y, rgba, w, h);
    if (rgba) stbi_image_free(rgba);
    rp_end(RP_WX_PNG, t);
    if (!ok) snprintf(why, n, "Rain: not a picture");
    return ok;
}

/* ------------------------------------------------------------------ task ---- */
static wx_grid_t *free_grid(void)
{
    for (int k = 0; k < 2; k++)
        if (s_grid[k] != s_pub && atomic_load(&s_grid[k]->refs) == 0) return s_grid[k];
    return NULL;
}

static bool alloc(void)
{
    for (int k = 0; k < 2; k++)
        if (!s_grid[k] && !(s_grid[k] = RADAR_CALLOC(1, sizeof *s_grid[k]))) return false;
    if (!s_json) s_json = RADAR_CALLOC(JSON_MAX, 1);
    if (!s_png) s_png = RADAR_CALLOC(PNG_MAX, 1);
    return s_json && s_png;
}

static void fail(const char *why)
{
    ESP_LOGW(TAG, "%s, again in %lu s", why, (unsigned long)(s_backoff / 1000));
    s_fail_until = now_ms() + s_backoff;
    s_backoff = s_backoff * 2 > BACKOFF_MAX_MS ? BACKOFF_MAX_MS : s_backoff * 2;
    s_ready(NULL, why);
}

/* the picture for what the scope shows now, if it hasn't got it */
static void update(void)
{
    taskENTER_CRITICAL(&s_mux);
    bool on = s_want.on;
    double lat = s_want.lat, lon = s_want.lon;
    float range = s_want.range;
    uint32_t gen = s_want.gen;
    taskEXIT_CRITICAL(&s_mux);
    if (!on || !radar_net_online(0) || (int32_t)(s_fail_until - now_ms()) > 0) return;
    if (!alloc()) {
        s_ready(NULL, "Rain: no memory");
        return;
    }
    char why[48];
    if ((!s_time || now_ms() - s_maps_ms >= CHECK_MS)) {
        if (!maps(why, sizeof why)) {
            fail(why);
            return;
        }
        s_maps_ms = now_ms();
    }
    int z = wx_zoom(range, lat), tx0, ty0, nx, ny;
    wx_span(lat, lon, range, z, &tx0, &ty0, &nx, &ny);
    if (wx_covers(s_pub, s_time, z, tx0, ty0, nx, ny)) return;
    wx_grid_t *g = free_grid();
    for (int i = 0; !g && i < 50; i++) {               /* the scope drawing from it: soon done */
        vTaskDelay(pdMS_TO_TICKS(100));
        g = free_grid();
    }
    if (!g) return;                                     /* the next wake tries again */
    int64_t t0 = esp_timer_get_time();
    int fetched = 0;
    wx_begin(g, s_time, z, tx0, ty0, nx, ny);
    for (int j = 0; j < ny; j++)
        for (int i = 0; i < nx; i++) {
            if (s_want.gen != gen) return;              /* the scope moved on: that first */
            if (wx_copy(g, s_pub, tx0 + i, ty0 + j)) continue;
            if (!tile(g, z, tx0 + i, ty0 + j, why, sizeof why)) {
                fail(why);
                return;
            }
            fetched++;
        }
    s_backoff = RETRY_MS;
    s_pub = g;
    ESP_LOGI(TAG, "z%d %dx%d tiles (%d fetched) in %d ms, %d colours", z, nx, ny, fetched,
             (int)((esp_timer_get_time() - t0) / 1000), g->n_pal);
    s_ready(g, NULL);
}

static void task(void *arg)
{
    for (;;) {
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(IDLE_MS))) {
            while (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(SETTLE_MS))) {}   /* the knob still turning */
        }
        update();
    }
}

bool radar_wx_start(radar_wx_cb_t ready)
{
    if (s_task) return true;
    s_ready = ready;
    /* core 0 (LVGL draws on core 1), at the photos' priority, below the feed and the background */
    return xTaskCreatePinnedToCoreWithCaps(task, "radar_wx", STACK, NULL, 1, &s_task, 0,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}

void radar_wx_want(bool on, double lat, double lon, float range_nm)
{
    if (!s_task) return;
    taskENTER_CRITICAL(&s_mux);
    bool same = s_want.on == on && s_want.lat == lat && s_want.lon == lon && s_want.range == range_nm;
    s_want.on = on;
    s_want.lat = lat;
    s_want.lon = lon;
    s_want.range = range_nm;
    if (!same) s_want.gen++;
    taskEXIT_CRITICAL(&s_mux);
    if (!same) xTaskNotifyGive(s_task);
}
