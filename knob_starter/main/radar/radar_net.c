/* radar_net.c — see radar_net.h */
#include "radar_net.h"
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "netcfg.h"
#include "radar_mem.h"
#include "radar_ui.h"

static const char *TAG = "radar_net";

#define BIT_IP     BIT0
#define BIT_RUN    BIT1               /* not paused */
#define BIT_AREA   BIT2               /* radar_net_area has said what to ask for */
#define STACK      (10 * 1024)        /* TLS: in PSRAM, the task never writes flash */

static const struct { const char *name, *fmt; } FEEDS[] = {
    { "adsb.lol", "https://api.adsb.lol/v2/point/%.4f/%.4f/%d" },              /* first: no key */
    { "airplanes.live", "https://api.airplanes.live/v2/point/%.4f/%.4f/%d" },  /* asks for a key now */
};
#define N_FEEDS (int)(sizeof FEEDS / sizeof FEEDS[0])

static const radar_net_cb_t *s_cb;
static EventGroupHandle_t s_ev;
static volatile double s_lat, s_lon;
static volatile int s_radius = 40;
static char *s_body;                  /* PSRAM */
static size_t s_len;
static bool s_paused;
static uint32_t s_retry_after_ms;     /* the feed's Retry-After, from this answer's headers */
static uint32_t s_first_ms;           /* when this answer's headers came: it was made just before */

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/* The access point last joined, kept over the restart into the radar (and out and in again):
 * its channel and BSSID let the next join skip the scan of every channel. A power cut forgets it. */
#define HINT_MAGIC 0x57494649u                 /* "WIFI" */
typedef struct { uint32_t magic, ssid_hash; uint8_t channel, bssid[6]; } hint_t;
RTC_NOINIT_ATTR static hint_t s_hint;
static wifi_config_t s_wc;
static bool s_hinted;                          /* this join goes straight to the hint */

static uint32_t hash(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;                  /* FNV-1a */
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

static void hint_keep(void)
{
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) return;
    s_hint = (hint_t){ .magic = HINT_MAGIC, .ssid_hash = hash(s_wc.sta.ssid, sizeof s_wc.sta.ssid), .channel = ap.primary };
    memcpy(s_hint.bssid, ap.bssid, sizeof s_hint.bssid);
}

/* the hint's channel and access point, or (none, or it didn't work) the usual scan */
static void configure(bool hinted)
{
    s_hinted = hinted && s_hint.magic == HINT_MAGIC && s_hint.channel >= 1 && s_hint.channel <= 14 &&
               s_hint.ssid_hash == hash(s_wc.sta.ssid, sizeof s_wc.sta.ssid);
    wifi_config_t c = s_wc;
    if (s_hinted) {
        c.sta.channel = s_hint.channel;
        c.sta.bssid_set = true;
        memcpy(c.sta.bssid, s_hint.bssid, sizeof c.sta.bssid);
    }
    esp_wifi_set_config(WIFI_IF_STA, &c);
}

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
        if (s_cb->wifi) s_cb->wifi(RADAR_BUSY, "joining");
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_ev, BIT_IP);
        if (s_hinted && !s_paused) {           /* moved, or another access point: scan as usual */
            s_hint.magic = 0;
            configure(false);
        }
        if (!s_paused) {
            esp_wifi_connect();                /* the driver paces its own retries */
            if (s_cb->wifi) s_cb->wifi(RADAR_FAILED, "not joined, trying again");
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(s_ev, BIT_IP);
        hint_keep();
        if (s_cb->wifi) s_cb->wifi(RADAR_OK, "connected");
    }
}

static esp_err_t on_http(esp_http_client_event_t *e)
{
    if (e->event_id == HTTP_EVENT_ON_HEADER && !s_first_ms) s_first_ms = now_ms();
    if (e->event_id == HTTP_EVENT_ON_HEADER && !strcasecmp(e->header_key, "Retry-After")) {
        long s = strtol(e->header_value, NULL, 10);   /* seconds; an HTTP date reads as 0: our own backoff */
        if (s > 0) s_retry_after_ms = (uint32_t)(s > 3600 ? 3600 : s) * 1000;
    }
    if (e->event_id == HTTP_EVENT_ON_DATA && e->data_len > 0) {
        if (s_len + e->data_len >= RADAR_BODY_MAX) return ESP_FAIL;   /* cut: the parse fails */
        memcpy(s_body + s_len, e->data, e->data_len);
        s_len += e->data_len;
    }
    return ESP_OK;
}

/* one poll of feed f; false and why if it didn't work, with the HTTP status (0: no answer) */
static bool poll_feed(esp_http_client_handle_t *c, int f, char *why, size_t n, int *status_out)
{
    char url[96];
    snprintf(url, sizeof url, FEEDS[f].fmt, s_lat, s_lon, s_radius);
    if (!*c) {
        esp_http_client_config_t cfg = {
            .url = url,
            .event_handler = on_http,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .timeout_ms = 8000,
            .keep_alive_enable = true,
            .buffer_size = 4096,
            .user_agent = "knob-radar/1.0",
        };
        *c = esp_http_client_init(&cfg);
        if (!*c) { snprintf(why, n, "no memory"); return false; }
    } else {
        esp_http_client_set_url(*c, url);
    }
    s_len = 0;
    s_retry_after_ms = 0;
    s_first_ms = 0;
    esp_err_t err = esp_http_client_perform(*c);
    int status = err == ESP_OK ? esp_http_client_get_status_code(*c) : 0;
    *status_out = status;
    if (err != ESP_OK || status != 200) {
        if (err != ESP_OK) snprintf(why, n, "%s: %s", FEEDS[f].name, esp_err_to_name(err));
        else snprintf(why, n, "%s: HTTP %d", FEEDS[f].name, status);
        esp_http_client_cleanup(*c);           /* a new connection next time */
        *c = NULL;
        return false;
    }
    s_body[s_len] = 0;
    s_cb->body(s_body, s_len, s_first_ms ? s_first_ms : now_ms(), FEEDS[f].name);
    return true;
}

static void task(void *arg)
{
    esp_http_client_handle_t c = NULL;
    int feed = 0, fails = 0;
    uint32_t backoff = 0;                     /* 0: all well */
    uint32_t last = now_ms() - RADAR_POLL_MS; /* the last ask */
    for (;;) {
        xEventGroupWaitBits(s_ev, BIT_IP | BIT_RUN | BIT_AREA, pdFALSE, pdTRUE, portMAX_DELAY);
        uint32_t gap = backoff ? backoff : RADAR_POLL_MS;
        int32_t wait = (int32_t)gap - (int32_t)(now_ms() - last);
        if (wait > 0) {                       /* a wake or a new Wi-Fi link doesn't ask any sooner */
            vTaskDelay(pdMS_TO_TICKS(wait > 1000 ? 1000 : wait));   /* and notices a pause */
            continue;
        }
        last = now_ms();
        char why[64];
        int status = 0;
        bool reused = c != NULL;
        if (poll_feed(&c, feed, why, sizeof why, &status)) {
            fails = 0;
            backoff = 0;
            continue;
        }
        /* no answer on the kept-alive connection: usually it died while Wi-Fi was off (the
         * screen slept). Not the feed's doing: once more at once, on a new connection. */
        if (reused && status == 0 && poll_feed(&c, feed, why, sizeof why, &status)) {
            fails = 0;
            backoff = 0;
            continue;
        }
        /* refused, the server's trouble or no answer: back off. Anything else (404, a key
         * wanted) is this feed's problem: after two, the other one, at the normal pace. */
        bool slow_down = status == 0 || status == 429 || status >= 500;
        if (slow_down) {
            backoff = backoff ? backoff * 2 : RADAR_BACKOFF_MS;
            if (backoff > RADAR_BACKOFF_MAX_MS) backoff = RADAR_BACKOFF_MAX_MS;
            if (s_retry_after_ms > backoff) backoff = s_retry_after_ms;
            size_t l = strlen(why);
            snprintf(why + l, sizeof why - l, ", again in %u s", (unsigned)(backoff / 1000));
        } else {
            backoff = 0;
            if (++fails >= 2) {
                feed = (feed + 1) % N_FEEDS;
                fails = 0;
            }
        }
        ESP_LOGW(TAG, "%s", why);
        if (s_cb->failed) s_cb->failed(why);
    }
}

bool radar_net_start(const radar_net_cb_t *cb)
{
    s_cb = cb;
    wifi_config_t wc = { 0 };
    char ssid[33], pass[65];
    if (s_ev) return true;                     /* once */
    if (!netcfg_saved(ssid, pass)) {
        if (cb->wifi) cb->wifi(RADAR_FAILED, "none saved: set it up first");
        return false;
    }
    memcpy(wc.sta.ssid, ssid, strnlen(ssid, sizeof wc.sta.ssid));   /* 32 bytes, need not end in 0 */
    strlcpy((char *)wc.sta.password, pass, sizeof wc.sta.password);
    s_body = RADAR_CALLOC(RADAR_BODY_MAX, 1);
    s_ev = xEventGroupCreate();
    if (!s_body || !s_ev) return false;
    xEventGroupSetBits(s_ev, BIT_RUN);
    esp_err_t e = esp_netif_init();
    if (e == ESP_OK) e = esp_event_loop_create_default();
    if (e == ESP_ERR_INVALID_STATE) e = ESP_OK;
    if (e != ESP_OK) return false;
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&ic) != ESP_OK) return false;
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi, NULL);
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_wifi_set_mode(WIFI_MODE_STA);
    wc.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    s_wc = wc;
    configure(true);
    if (esp_wifi_start() != ESP_OK) return false;
    /* core 0: TLS and the parse of a big answer never hold up LVGL, which draws on core 1 */
    return xTaskCreatePinnedToCoreWithCaps(task, "radar_net", STACK, NULL, 3, NULL, 0,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}

void radar_net_area(double lat, double lon, float radius_nm)
{
    s_lat = lat;
    s_lon = lon;
    int r = (int)(radius_nm + 0.99f);
    s_radius = r < 5 ? 5 : r > 250 ? 250 : r;
    if (s_ev) xEventGroupSetBits(s_ev, BIT_AREA);
}

void radar_net_pause(bool pause)
{
    if (!s_ev || pause == s_paused) return;
    s_paused = pause;
    if (pause) {
        xEventGroupClearBits(s_ev, BIT_RUN);
        esp_wifi_stop();
    } else {
        xEventGroupSetBits(s_ev, BIT_RUN);
        esp_wifi_start();                      /* STA_START: connect */
    }
}

bool radar_net_online(uint32_t wait_ms)
{
    if (!s_ev) return false;
    EventBits_t b = xEventGroupWaitBits(s_ev, BIT_IP | BIT_RUN, pdFALSE, pdTRUE, pdMS_TO_TICKS(wait_ms));
    return (b & (BIT_IP | BIT_RUN)) == (BIT_IP | BIT_RUN);
}
