/* radar_photo.c — see radar_photo.h */
#include "radar_photo.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "radar_json.h"
#include "radar_mem.h"
#include "radar_net.h"
#include "sdcard.h"
#define STBI_NO_STDIO
#include "stb_image.h"            /* declarations; built in radar_stb.c */

static const char *TAG = "radar_photo";

/* Planespotters wants a way to reach whoever asks, in the User-Agent: this project's page */
#define CONTACT    "https://github.com/johnnyvdberg/round-display"
#define USER_AGENT "knob-radar/1.0 (+" CONTACT ")"
#define API        "https://api.planespotters.net/pub/photos/%s/%s"

#define STACK      (12 * 1024)    /* PSRAM: the task never writes flash */
#define JSON_MAX   (8 * 1024)
#define JPEG_MAX   (128 * 1024)   /* a thumbnail is 5 to 25 KB */
#define SRC_MAX    640            /* larger pictures aren't decoded */
#define KEEP       12             /* photos kept in PSRAM, ~13 KB each */
#define NONE_MAX   128            /* aircraft known to have none, until the radar exits */
#define API_GAP_MS 1500           /* at most one question to planespotters this often */
#define QUIET_MS   (5 * 60000)    /* after a refusal (HTTP 429): none for this long */
#define DIR        SDCARD_MOUNT "/radar"     /* 8.3 names throughout: FAT without long names */
#define MAGIC      0x31485052u    /* "RPH1" */

typedef struct {
    uint32_t magic;
    uint16_t w, h;
    char credit[PHOTO_CREDIT];
} file_hdr_t;                     /* then w * h pixels */

typedef struct {
    uint32_t hex, used;           /* hex 0: free */
    uint16_t w, h;
    char credit[PHOTO_CREDIT];
    uint16_t px[PHOTO_W * PHOTO_H];
} entry_t;

static radar_photo_cb_t s_ready;
static TaskHandle_t s_task;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile uint32_t s_want;
static char s_want_reg[12];
static entry_t *s_keep;           /* KEEP, PSRAM */
static uint32_t s_clock;
static uint32_t s_none[NONE_MAX];
static int s_none_n;
static char *s_json, *s_jpeg;     /* PSRAM, from the first download on */
static uint32_t s_last_api, s_quiet_until;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static bool wanted(uint32_t hex) { return s_want == hex; }

/* ------------------------------------------------------------ the cache ---- */
static entry_t *kept(uint32_t hex)
{
    for (int i = 0; i < KEEP; i++)
        if (s_keep[i].hex == hex) return &s_keep[i];
    return NULL;
}

static entry_t *slot(void)        /* the least lately used, emptied */
{
    entry_t *e = &s_keep[0];
    for (int i = 1; i < KEEP; i++)
        if (s_keep[i].used < e->used) e = &s_keep[i];
    e->hex = 0;
    return e;
}

static bool none_has(uint32_t hex)
{
    for (int i = 0; i < s_none_n && i < NONE_MAX; i++)
        if (s_none[i] == hex) return true;
    return false;
}

static void none_add(uint32_t hex) { s_none[s_none_n++ % NONE_MAX] = hex; }

/* DIR/4c/4ca7b5.rgb (the dir alone: name NULL) */
static void path_of(uint32_t hex, char *buf, size_t n, const char *ext)
{
    unsigned h = (unsigned)(hex & 0xFFFFFF);
    if (ext) snprintf(buf, n, DIR "/%02x/%06x.%s", h >> 16, h, ext);
    else snprintf(buf, n, DIR "/%02x", h >> 16);
}

static bool sd_read(uint32_t hex, entry_t *e)
{
    if (!sdcard_ok()) return false;
    char path[64];
    path_of(hex, path, sizeof path, "rgb");
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    file_hdr_t h;
    bool ok = fread(&h, sizeof h, 1, f) == 1 && h.magic == MAGIC && h.w >= 1 && h.w <= PHOTO_W && h.h >= 1 &&
              h.h <= PHOTO_H && fread(e->px, 2, (size_t)h.w * h.h, f) == (size_t)h.w * h.h;
    fclose(f);
    if (!ok) return false;
    e->w = h.w;
    e->h = h.h;
    memcpy(e->credit, h.credit, PHOTO_CREDIT);
    e->credit[PHOTO_CREDIT - 1] = 0;
    return true;
}

/* written beside it, then renamed: a power cut leaves no half a photo */
static void sd_write(uint32_t hex, const entry_t *e)
{
    if (!sdcard_ok()) return;
    char dir[64], tmp[64], path[64];
    path_of(hex, dir, sizeof dir, NULL);
    path_of(hex, tmp, sizeof tmp, "tmp");
    path_of(hex, path, sizeof path, "rgb");
    if (mkdir(DIR, 0775) && errno != EEXIST) return;
    if (mkdir(dir, 0775) && errno != EEXIST) return;
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    file_hdr_t h = { .magic = MAGIC, .w = e->w, .h = e->h };
    memcpy(h.credit, e->credit, PHOTO_CREDIT);
    bool ok = fwrite(&h, sizeof h, 1, f) == 1 && fwrite(e->px, 2, (size_t)e->w * e->h, f) == (size_t)e->w * e->h;
    ok = fclose(f) == 0 && ok;
    unlink(path);
    if (!ok || rename(tmp, path)) {
        unlink(tmp);
        ESP_LOGW(TAG, "couldn't keep %s", path);
    }
}

/* -------------------------------------------------------------- fetching ---- */
typedef struct { char *buf; size_t len, max; bool over; } sink_t;

static esp_err_t on_http(esp_http_client_event_t *ev)
{
    sink_t *s = ev->user_data;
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

/* the body into buf (0-terminated): its length, or -1; *status: HTTP's (0: no answer) */
static int http_get(const char *url, char *buf, size_t size, int *status)
{
    sink_t s = { .buf = buf, .max = size - 1 };
    esp_http_client_config_t cfg = {
        .url = url,
        .event_handler = on_http,
        .user_data = &s,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 10000,
        .buffer_size = 2048,
        .user_agent = USER_AGENT,
        .max_redirection_count = 3,
    };
    *status = 0;
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return -1;
    esp_err_t err = esp_http_client_perform(c);
    if (err == ESP_OK) *status = esp_http_client_get_status_code(c);
    esp_http_client_cleanup(c);
    if (err != ESP_OK || *status != 200 || s.over) return -1;
    buf[s.len] = 0;
    return (int)s.len;
}

/* a JSON string's value after key (from p on), unescaped, as UTF-8 cut on a whole character */
static bool jstr(const char *p, const char *key, char *out, size_t n)
{
    if (!p || !(p = strstr(p, key))) return false;
    p += strlen(key);
    while (*p == ' ' || *p == ':') p++;
    if (*p++ != '"') return false;
    size_t k = 0;
    while (*p && *p != '"') {
        uint32_t c = (unsigned char)*p++;
        char u[4];
        int m = 1;
        if (c == '\\') {
            char e = *p++;
            if (!e) return false;
            c = e == 'n' || e == 't' || e == 'r' ? ' ' : (unsigned char)e;
            if (e == 'u') {
                char hx[5] = { 0 };
                for (int i = 0; i < 4; i++) {
                    if (!p[i]) return false;
                    hx[i] = p[i];
                }
                p += 4;
                c = (uint32_t)strtoul(hx, NULL, 16);
                if (c >= 0xD800 && c < 0xE000) c = '?';   /* outside the fonts anyway */
            }
        }
        if (c < 0x80) u[0] = (char)c;
        else if (c < 0x800) { u[0] = (char)(0xC0 | c >> 6); u[1] = (char)(0x80 | (c & 0x3F)); m = 2; }
        else if (c == '?' || c >= 0x10000) u[0] = '?';
        else { u[0] = (char)(0xE0 | c >> 12); u[1] = (char)(0x80 | ((c >> 6) & 0x3F)); u[2] = (char)(0x80 | (c & 0x3F)); m = 3; }
        if (k + m >= n) break;
        memcpy(out + k, u, m);
        k += m;
    }
    while (k > 0 && ((unsigned char)out[k - 1] & 0xC0) == 0x80) k--;   /* raw UTF-8 cut short */
    if (k > 0 && ((unsigned char)out[k - 1] & 0xC0) == 0xC0) k--;
    out[k] = 0;
    return true;
}

/* planespotters' first photo of hex (by "hex") or of a registration (by "reg"): 1 and its
 * thumbnail's address and photographer, 0 if it has none, -1 if the question didn't work */
static int ask(const char *by, const char *what, uint32_t hex, char *src, size_t n, char *credit)
{
    for (;;) {                                     /* gently, and not for one no longer wanted */
        if (!wanted(hex)) return -1;
        int32_t wait = (int32_t)API_GAP_MS - (int32_t)(now_ms() - s_last_api);
        if ((int32_t)(s_quiet_until - now_ms()) > wait) wait = (int32_t)(s_quiet_until - now_ms());
        if (wait <= 0) break;
        vTaskDelay(pdMS_TO_TICKS(wait > 500 ? 500 : wait));
    }
    char url[96];
    snprintf(url, sizeof url, API, by, what);
    s_last_api = now_ms();
    int status;
    if (http_get(url, s_json, JSON_MAX, &status) < 0) {
        ESP_LOGW(TAG, "%s %s: HTTP %d", by, what, status);
        if (status == 429) s_quiet_until = now_ms() + QUIET_MS;
        return -1;
    }
    if (!strstr(s_json, "\"photos\"")) return -1;
    const char *t = strstr(s_json, "\"thumbnail\"");    /* not "thumbnail_large" */
    if (!t) return 0;
    char who[PHOTO_CREDIT - 3];          /* after "\xC2\xA9 " */
    if (!jstr(t, "\"src\"", src, n) || strncmp(src, "https://", 8)) return 0;
    if (!jstr(s_json, "\"photographer\"", who, sizeof who)) who[0] = 0;
    snprintf(credit, PHOTO_CREDIT, "%s%s", who[0] ? "\xC2\xA9 " : "", who);
    return 1;
}

/* an RGB picture into e, shrunk to fit PHOTO_W x PHOTO_H (never enlarged), each pixel the average
 * of those it covers */
static void fit(const uint8_t *rgb, int w, int h, entry_t *e)
{
    int dw = w, dh = h;
    if (dw > PHOTO_W) { dh = (h * PHOTO_W + w / 2) / w; dw = PHOTO_W; }
    if (dh > PHOTO_H) { dw = (w * PHOTO_H + h / 2) / h; dh = PHOTO_H; }
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    for (int y = 0; y < dh; y++) {
        int y0 = y * h / dh, y1 = (y + 1) * h / dh;
        if (y1 <= y0) y1 = y0 + 1;
        for (int x = 0; x < dw; x++) {
            int x0 = x * w / dw, x1 = (x + 1) * w / dw;
            if (x1 <= x0) x1 = x0 + 1;
            uint32_t r = 0, g = 0, b = 0, k = 0;
            for (int sy = y0; sy < y1; sy++)
                for (const uint8_t *p = rgb + ((size_t)sy * w + x0) * 3, *end = p + (x1 - x0) * 3; p < end; p += 3, k++) {
                    r += p[0];
                    g += p[1];
                    b += p[2];
                }
            uint16_t v = (uint16_t)((r / k >> 3) << 11 | (g / k >> 2) << 5 | (b / k >> 3));
            e->px[y * dw + x] = (uint16_t)(v >> 8 | v << 8);   /* big-endian, as the panel */
        }
    }
    e->w = (uint16_t)dw;
    e->h = (uint16_t)dh;
}

/* hex's photo off the network into e: 1, 0 none, -1 couldn't (ask again another time) */
static int fetch(uint32_t hex, const char *reg, entry_t *e)
{
    if (!s_json) s_json = RADAR_CALLOC(JSON_MAX, 1);
    if (!s_jpeg) s_jpeg = RADAR_CALLOC(JPEG_MAX, 1);
    if (!s_json || !s_jpeg) return -1;
    for (int i = 0; i < 60 && !radar_net_online(500); i++)   /* Wi-Fi coming, or the screen off */
        if (!wanted(hex)) return -1;
    if (!radar_net_online(0)) return -1;
    char src[192], hx[8];
    int r = 0;
    if (!(hex & RJ_HEX_OTHER)) {                   /* not an ICAO address: by registration only */
        snprintf(hx, sizeof hx, "%06X", (unsigned)(hex & 0xFFFFFF));
        r = ask("hex", hx, hex, src, sizeof src, e->credit);
    }
    if (r == 0 && reg[0]) r = ask("reg", reg, hex, src, sizeof src, e->credit);
    if (r <= 0 || !wanted(hex)) return r < 0 || !wanted(hex) ? -1 : 0;
    int status, len = http_get(src, s_jpeg, JPEG_MAX, &status);
    if (len < 0) {
        ESP_LOGW(TAG, "%06X: picture HTTP %d", (unsigned)(hex & 0xFFFFFF), status);
        return -1;
    }
    int w, h, comp;
    if (!stbi_info_from_memory((const uint8_t *)s_jpeg, len, &w, &h, &comp) || w < 8 || h < 8 || w > SRC_MAX ||
        h > SRC_MAX)
        return 0;
    int64_t t0 = esp_timer_get_time();
    uint8_t *rgb = stbi_load_from_memory((const uint8_t *)s_jpeg, len, &w, &h, &comp, 3);
    if (!rgb) {
        ESP_LOGW(TAG, "%06X: %s", (unsigned)(hex & 0xFFFFFF), stbi_failure_reason());
        return 0;
    }
    fit(rgb, w, h, e);
    stbi_image_free(rgb);
    ESP_LOGI(TAG, "%06X: %dx%d, %d bytes, decoded in %d ms", (unsigned)(hex & 0xFFFFFF), e->w, e->h, len,
             (int)((esp_timer_get_time() - t0) / 1000));
    return 1;
}

/* ------------------------------------------------------------------ task ---- */
static void deliver(entry_t *e)
{
    e->used = ++s_clock;
    s_ready(e->hex, e->px, e->w, e->h, e->credit);
}

static void get(uint32_t hex, const char *reg)
{
    entry_t *e = kept(hex);
    if (e) {
        deliver(e);
        return;
    }
    if (none_has(hex)) {
        s_ready(hex, NULL, 0, 0, "");
        return;
    }
    e = slot();
    if (sd_read(hex, e)) {
        e->hex = hex;
        deliver(e);
        return;
    }
    int r = fetch(hex, reg, e);
    if (r > 0) {
        e->hex = hex;
        if (wanted(hex)) deliver(e);
        sd_write(hex, e);
        return;
    }
    if (r == 0) none_add(hex);
    if (wanted(hex)) s_ready(hex, NULL, 0, 0, "");
}

static void task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        uint32_t hex;
        char reg[sizeof s_want_reg];
        taskENTER_CRITICAL(&s_mux);
        hex = s_want;
        memcpy(reg, s_want_reg, sizeof reg);
        taskEXIT_CRITICAL(&s_mux);
        if (hex) get(hex, reg);
    }
}

bool radar_photo_start(radar_photo_cb_t ready)
{
    if (s_task) return true;
    s_ready = ready;
    s_keep = RADAR_CALLOC(KEEP, sizeof *s_keep);
    if (!s_keep) return false;
    /* the lowest priority, on core 0: LVGL draws on core 1, and the decoding never holds it up */
    return xTaskCreatePinnedToCoreWithCaps(task, "radar_photo", STACK, NULL, 1, &s_task, 0,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}

void radar_photo_want(uint32_t hex, const char *reg)
{
    if (!s_task) return;
    char r[sizeof s_want_reg];
    size_t k = 0;
    for (; reg && reg[k] && k + 1 < sizeof r; k++) {   /* for the address: letters, digits, '-' */
        char c = reg[k];
        r[k] = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ? c : 0;
        if (!r[k]) break;
    }
    r[k] = 0;
    taskENTER_CRITICAL(&s_mux);
    s_want = hex;
    memcpy(s_want_reg, r, sizeof r);
    taskEXIT_CRITICAL(&s_mux);
    xTaskNotifyGive(s_task);
}
