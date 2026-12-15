/* ota.c — see ota.h */
#include "ota.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "cJSON.h"
#include "mbedtls/sha256.h"
#include "sdkconfig.h"
#include "battery.h"
#include "display.h"
#include "flash_safe.h"
#include "netcfg.h"
#include "ota_ver.h"
#include "ui.h"

static const char *TAG = "ota";

#define BOOT_CHECK      0x4F544143u    /* "OTAC" */
#define BOOT_INSTALL    0x4F544149u    /* "OTAI" */
/* esp_https_ota, TLS and the flash writes in one task: its stack must be internal RAM, which
 * update mode has plenty of (no Bluetooth, no Home Assistant screens) */
#define STACK           (12 * 1024)
#define JOIN_MS         30000
#define IDLE_EXIT_US    (5LL * 60 * 1000000)
#define TRIES           3              /* a download that breaks off starts again, this often */
#define GOOD_AFTER_US   (30LL * 1000000)   /* a new version that ran this long is kept */
#define GOOD_ON_RESTART_US (5LL * 1000000) /* or restarts on purpose after this */
#define MANIFEST_MAX    2048
/* GitHub sends release downloads on to a signed URL of about 1 KB; the request line for it must
 * fit the client's send buffer (default 512 bytes: "Out of buffer"). */
#define HTTP_TX_BUF     4096
#define HTTP_RX_BUF     4096

#define BIT_IP          BIT0
#define BIT_FAIL        BIT1

RTC_NOINIT_ATTR static uint32_t s_boot;
static bool s_on;
static TaskHandle_t s_task;
static EventGroupHandle_t s_ev;
static int s_disconnects;

/* what the screen shows, for the console too */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static char s_text[200];
static const char *s_state = "idle";
static int s_percent = -1;

/* ------------------------------------------------------------ boot mode ---- */
ota_boot_t ota_boot_requested(void)
{
    uint32_t b = s_boot;
    s_boot = 0;                         /* once: a crash in update mode comes back to normal */
    return b == BOOT_INSTALL ? OTA_BOOT_INSTALL : b == BOOT_CHECK ? OTA_BOOT_CHECK : OTA_BOOT_NONE;
}

void ota_request(bool install)
{
    s_boot = install ? BOOT_INSTALL : BOOT_CHECK;
    esp_restart();
}

bool ota_active(void) { return s_on; }

/* --------------------------------------------------------------- health ----
 * After an update the bootloader starts the new version "pending": unless it is marked good,
 * the next start goes back to the previous one. */
static volatile bool s_pending;

static void mark_job(void *arg)
{
    esp_err_t *e = arg;
    *e = esp_ota_mark_app_valid_cancel_rollback();
}

static void mark_good(const char *why)
{
    if (!s_pending) return;
    s_pending = false;
    esp_err_t e = ESP_FAIL;
    flash_safe_run(mark_job, &e);       /* otadata is flash; the caller's stack may be PSRAM */
    if (e == ESP_OK) ESP_LOGI(TAG, "%s: this version is kept", why);
    else ESP_LOGE(TAG, "could not mark this version good: %s", esp_err_to_name(e));
}

/* A restart on purpose (radar, Done on the setup screen, the console) after a few seconds:
 * the version works. A panic, a watchdog or a brownout doesn't come through here. */
static void on_restart(void)
{
    if (s_pending && esp_timer_get_time() > GOOD_ON_RESTART_US) mark_good("restarted on purpose");
}

void ota_health_start(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        s_pending = true;
        esp_register_shutdown_handler(on_restart);
        ESP_LOGW(TAG, "new version %s on trial: kept after %lld s", esp_app_get_description()->version,
                 GOOD_AFTER_US / 1000000);
    }
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    esp_app_desc_t d;
    if (bad && esp_ota_get_partition_description(bad, &d) == ESP_OK)
        ESP_LOGW(TAG, "%s in %s did not start and was undone", d.version, bad->label);
}

/* ----------------------------------------------------------- self-check ----
 * The bootloader starts the app without reading it back (BOOTLOADER_SKIP_VALIDATE_ALWAYS: most
 * of a second at every start). So the app checks itself, once, a while after the start: the
 * whole image against its SHA-256, at the lowest priority. Damaged: the other slot, if it holds a
 * good version that was never undone, becomes the boot app (the next start, any restart, runs
 * it), and the status line says to reflash over USB. Damage in code that runs before this check
 * shows as a knob that keeps restarting: reflash over USB (hold BOOT if it isn't seen). */
#define CHECK_AFTER_MS     15000
#define NOTICE_EVERY_US    (5LL * 60 * 1000000)

static const char *volatile s_check = "waiting";   /* the console's word */
static const char *volatile s_notice;              /* the status line's, while damaged */
static bool s_notify;

static bool image_ok(const esp_partition_t *p)
{
    if (!p) return false;
    const esp_partition_pos_t pos = { .offset = p->address, .size = p->size };
    esp_image_metadata_t md;
    return esp_image_verify(ESP_IMAGE_VERIFY_SILENT, &pos, &md) == ESP_OK;
}

static void boot_job(void *arg)
{
    esp_err_t *e = arg;
    *e = esp_ota_set_boot_partition(esp_ota_get_next_update_partition(NULL));
}

static void check_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(CHECK_AFTER_MS));
    s_check = "checking";
    int64_t t0 = esp_timer_get_time();
    const esp_partition_t *run = esp_ota_get_running_partition();
    if (image_ok(run)) {
        s_check = "ok";
        ESP_LOGI(TAG, "self-check: %s is whole (%lld ms)", run->label, (esp_timer_get_time() - t0) / 1000);
        vTaskDelete(NULL);
    }
    ESP_LOGE(TAG, "self-check: %s is damaged", run ? run->label : "the running app");
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    bool undone = other && esp_ota_get_state_partition(other, &st) == ESP_OK &&
                  (st == ESP_OTA_IMG_INVALID || st == ESP_OTA_IMG_ABORTED);
    esp_err_t e = ESP_FAIL;
    if (other && !undone && image_ok(other)) flash_safe_run(boot_job, &e);
    if (e == ESP_OK) {
        esp_app_desc_t d;
        bool named = esp_ota_get_partition_description(other, &d) == ESP_OK;
        ESP_LOGW(TAG, "self-check: the next start runs %s from %s", named ? d.version : "the other copy", other->label);
        s_check = "damaged: the next start runs the other copy";
        s_notice = "App damaged: reflash over USB";
    } else {
        s_check = "damaged: no good copy to fall back on";
        s_notice = "App damaged: reflash over USB";
    }
    vTaskDelete(NULL);
}

void ota_selfcheck_start(bool notify)
{
    s_notify = notify;
    /* internal-RAM stack: setting the boot app writes flash; priority 1, above idle only */
    xTaskCreate(check_task, "selfcheck", 5120, NULL, 1, NULL);
}

void ota_health_service(void)
{
    if (s_pending && esp_timer_get_time() > GOOD_AFTER_US) mark_good("ran 30 s");
    static int64_t shown_us = -NOTICE_EVERY_US;
    int64_t now = esp_timer_get_time();
    if (s_notify && s_notice && now - shown_us >= NOTICE_EVERY_US && display_lock(20)) {
        ui_set_status(s_notice);       /* again every few minutes, until it is reflashed */
        display_unlock();
        shown_us = now;
    }
}

/* ---------------------------------------------------------------- screen ---- */
static void show(const char *state, int percent, bool install, bool exit, const char *fmt, ...)
{
    char text[sizeof s_text];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    portENTER_CRITICAL(&s_lock);
    memcpy(s_text, text, sizeof s_text);
    s_state = state;
    s_percent = percent;
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "[%s] %s", state, text);
    if (display_lock(-1)) {
        ui_update_show(text, percent, install, exit);
        display_unlock();
    }
}

/* The buttons, in the LVGL task. Exit restarts at once, whatever the update task is doing: the
 * running slot is never written, and the other one boots only once it is complete and checked. */
static void on_button(ui_update_button_t b)
{
    if (b == UI_UPDATE_EXIT) {
        ESP_LOGI(TAG, "exit: restarting");
        esp_restart();
    }
    if (s_task) xTaskNotify(s_task, 1, eSetValueWithOverwrite);
}

static void __attribute__((noreturn)) idle_exit(void)
{
    show("exit", -1, false, false, "Restarting ...");
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
}

/* Install pressed: returns. Left alone for 5 minutes: back to normal mode. */
static void wait_install(void)
{
    xTaskNotifyStateClear(NULL);                /* a tap from an earlier screen doesn't count */
    if (xTaskNotifyWait(0, UINT32_MAX, NULL, pdMS_TO_TICKS(IDLE_EXIT_US / 1000)) != pdTRUE) idle_exit();
}

/* only Exit on screen: it restarts by itself; else after 5 minutes */
static void __attribute__((noreturn)) wait_exit(void)
{
    vTaskDelay(pdMS_TO_TICKS(IDLE_EXIT_US / 1000));
    idle_exit();
}

/* ----------------------------------------------------------------- Wi-Fi ---- */
static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_ev, BIT_IP);
        if (++s_disconnects >= 6) xEventGroupSetBits(s_ev, BIT_FAIL);   /* wrong password, out of range */
        else esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_disconnects = 0;
        xEventGroupSetBits(s_ev, BIT_IP);
    }
}

static bool wifi_join(const char *ssid, const char *pass)
{
    s_ev = xEventGroupCreate();
    if (!s_ev) return false;
    esp_err_t e = esp_netif_init();
    if (e == ESP_OK) e = esp_event_loop_create_default();
    if (e == ESP_ERR_INVALID_STATE) e = ESP_OK;
    if (e != ESP_OK || !esp_netif_create_default_wifi_sta()) return false;
    wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&ic) != ESP_OK) return false;
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi, NULL);
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_wifi_set_mode(WIFI_MODE_STA);
    wifi_config_t wc = { 0 };
    memcpy(wc.sta.ssid, ssid, strnlen(ssid, sizeof wc.sta.ssid));       /* need not end in a NUL */
    memcpy(wc.sta.password, pass, strnlen(pass, sizeof wc.sta.password));
    wc.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    if (esp_wifi_start() != ESP_OK) return false;
    EventBits_t b = xEventGroupWaitBits(s_ev, BIT_IP | BIT_FAIL, pdFALSE, pdFALSE, pdMS_TO_TICKS(JOIN_MS));
    return (b & BIT_IP) != 0;
}

/* ------------------------------------------------------------- manifest ---- */
typedef struct { char *buf; int len; } body_t;

static esp_err_t on_http(esp_http_client_event_t *e)
{
    body_t *b = e->user_data;
    /* only the final answer's body: a redirect's is skipped */
    if (e->event_id == HTTP_EVENT_ON_DATA && esp_http_client_get_status_code(e->client) == 200) {
        int room = MANIFEST_MAX - 1 - b->len;
        int n = e->data_len < room ? e->data_len : room;
        if (n > 0) memcpy(b->buf + b->len, e->data, n);
        b->len += n;
    }
    return ESP_OK;
}

static void copy_str(cJSON *j, const char *key, char *out, size_t n)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItem(j, key));
    out[0] = 0;
    if (s && strlen(s) < n) memcpy(out, s, strlen(s) + 1);   /* too long: left empty, refused */
}

static const char *fetch_manifest(ota_manifest_t *m)
{
    char url[160];
    if (!ota_manifest_url(url, sizeof url, CONFIG_KNOB_OTA_REPO)) return "The update source (KNOB_OTA_REPO) is not owner/name";
    body_t b = { .buf = calloc(1, MANIFEST_MAX), .len = 0 };
    if (!b.buf) return "Out of memory";
    esp_http_client_config_t cfg = {
        .url = url, .crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = 15000,
        .event_handler = on_http, .user_data = &b, .buffer_size = HTTP_RX_BUF, .buffer_size_tx = HTTP_TX_BUF,
        .max_redirection_count = 5,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    esp_err_t e = c ? esp_http_client_perform(c) : ESP_ERR_NO_MEM;
    int status = c ? esp_http_client_get_status_code(c) : 0;
    if (c) esp_http_client_cleanup(c);
    const char *err = NULL;
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "%s: %s", url, esp_err_to_name(e));
        err = "Could not reach GitHub";
    } else if (status == 404) {
        err = "No release with an update yet";
    } else if (status != 200) {
        ESP_LOGW(TAG, "%s: HTTP %d", url, status);
        err = "GitHub did not answer as expected";
    } else if (b.len >= MANIFEST_MAX - 1) {
        err = "The release's version.json is too long";
    }
    cJSON *j = err ? NULL : cJSON_ParseWithLength(b.buf, (size_t)b.len);
    free(b.buf);
    if (err) return err;
    if (!j) return "The release's version.json is not JSON";
    memset(m, 0, sizeof *m);
    copy_str(j, "version", m->version, sizeof m->version);
    copy_str(j, "project", m->project, sizeof m->project);
    copy_str(j, "chip", m->chip, sizeof m->chip);
    copy_str(j, "app", m->app, sizeof m->app);
    copy_str(j, "sha256", m->sha256, sizeof m->sha256);
    cJSON *size = cJSON_GetObjectItem(j, "size");
    m->size = cJSON_IsNumber(size) && size->valuedouble >= 0 && size->valuedouble < 1e9 ? (long)size->valuedouble : 0;
    cJSON_Delete(j);
    const esp_partition_t *slot = esp_ota_get_next_update_partition(NULL);
    if (!slot) return "This knob has no second app slot: flash it once over USB";
    return ota_manifest_check(m, slot->size);
}

/* ---------------------------------------------------------------- install ---- */
/* SHA-256 of the first `size` bytes of the slot: what was written, read back */
static bool slot_matches(const esp_partition_t *slot, long size, const char *want)
{
    const size_t chunk = 4096;
    uint8_t *buf = malloc(chunk);
    if (!buf) return false;
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    bool ok = mbedtls_sha256_starts(&ctx, 0) == 0;
    for (long at = 0; ok && at < size; at += chunk) {
        size_t n = (size_t)(size - at) < chunk ? (size_t)(size - at) : chunk;
        ok = esp_partition_read(slot, (size_t)at, buf, n) == ESP_OK && mbedtls_sha256_update(&ctx, buf, n) == 0;
    }
    unsigned char sha[32];
    ok = ok && mbedtls_sha256_finish(&ctx, sha) == 0 && ota_sha_matches(sha, want);
    mbedtls_sha256_free(&ctx);
    free(buf);
    return ok;
}

/* one attempt: NULL, or why it failed; *retry: worth another (the connection, not the image) */
static const char *install_once(const ota_manifest_t *m, int attempt, bool *retry)
{
    *retry = false;
    char url[200];
    if (!ota_asset_url(url, sizeof url, CONFIG_KNOB_OTA_REPO, m->version, m->app)) return "Bad download address";
    esp_http_client_config_t http = {
        .url = url, .crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = 20000, .keep_alive_enable = true,
        .buffer_size = HTTP_RX_BUF, .buffer_size_tx = HTTP_TX_BUF, .max_redirection_count = 5,
    };
    esp_https_ota_config_t oc = { .http_config = &http };   /* erases as it writes */
    esp_https_ota_handle_t h = NULL;
    esp_err_t e = esp_https_ota_begin(&oc, &h);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "begin: %s", esp_err_to_name(e));
        *retry = true;
        return "Could not start the download";
    }
    const char *err = NULL;
    esp_app_desc_t d;
    if (esp_https_ota_get_img_desc(h, &d) != ESP_OK) err = "The download is not an app image";
    else if (strcmp(d.project_name, m->project)) err = "The download is not knob_starter firmware";
    else if (strcmp(d.version, m->version)) err = "The download's version doesn't match the release";
    else if (esp_https_ota_get_image_size(h) != m->size) err = "The download's size doesn't match the release";
    int shown = -1;
    while (!err) {
        e = esp_https_ota_perform(h);
        if (e != ESP_ERR_HTTPS_OTA_IN_PROGRESS) break;
        int pct = (int)((long long)esp_https_ota_get_image_len_read(h) * 95 / m->size);   /* the check is the last 5 % */
        if (pct != shown) {
            shown = pct;
            show("installing", pct, false, false, "Installing %s%s\nKeep the knob near Wi-Fi", m->version,
                 attempt ? " (again)" : "");
        }
    }
    if (!err && e != ESP_OK) {
        ESP_LOGW(TAG, "download: %s", esp_err_to_name(e));
        err = "The download broke off";
        *retry = true;
    }
    if (!err && !esp_https_ota_is_complete_data_received(h)) {
        err = "The download is incomplete";
        *retry = true;
    }
    if (!err) {
        show("checking", 96, false, false, "Checking %s ...", m->version);
        const esp_partition_t *slot = esp_ota_get_next_update_partition(NULL);
        if (!slot || !slot_matches(slot, m->size, m->sha256)) err = "The written image doesn't match the release's checksum";
    }
    if (err) {
        esp_https_ota_abort(h);         /* the slot stays unused: the knob boots as before */
        return err;
    }
    e = esp_https_ota_finish(h);        /* verifies the image, then makes its slot the one to boot */
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "finish: %s", esp_err_to_name(e));
        return e == ESP_ERR_OTA_VALIDATE_FAILED ? "The image failed its own check" : "Could not switch to the new version";
    }
    return NULL;
}

static const char *install(const ota_manifest_t *m)
{
    battery_t b = battery_get();
    if (b.valid && (b.low || b.critical) && !b.ext) return "The battery is low: plug in USB first";
    const char *err = NULL;
    for (int i = 0; i < TRIES; i++) {
        bool retry;
        err = install_once(m, i, &retry);
        if (!err) return NULL;
        ESP_LOGW(TAG, "attempt %d: %s", i + 1, err);
        if (!retry) break;                  /* a wrong image stays wrong */
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
    return err;
}

/* ------------------------------------------------------------------ task ---- */
/* the release that failed to start here before, if it is this one */
static bool failed_here_before(const char *version)
{
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    esp_app_desc_t d;
    return bad && esp_ota_get_partition_description(bad, &d) == ESP_OK && !strcmp(d.version, version);
}

static void task(void *arg)
{
    bool auto_install = arg != NULL;
    const char *running = esp_app_get_description()->version;
    char ssid[33], pass[65];
    if (!netcfg_saved(ssid, pass)) {
        show("failed", -1, false, true, "No Wi-Fi saved.\nSet it up in Settings,\nWi-Fi & setup.");
        wait_exit();
    }
    show("joining", -1, false, true, "Joining %s ...", ssid);
    if (!wifi_join(ssid, pass)) {
        show("failed", -1, false, true, "Could not join\n%s.", ssid);
        wait_exit();
    }
    show("checking", -1, false, true, "Looking for updates ...");
    ota_manifest_t m;
    const char *err = fetch_manifest(&m);
    if (err) {
        show("failed", -1, false, true, "%s.\nRunning %s.", err, running);
        wait_exit();
    }
    const char *again = failed_here_before(m.version) ? "\nIt failed to start here before." : "";
    switch (ota_offer(running, m.version)) {
    case OTA_OFFER_NONE:
        show("current", -1, false, true, "Up to date:\n%s", running);
        wait_exit();
        break;
    case OTA_OFFER_OLDER:              /* never back by itself: Install is not offered */
        show("current", -1, false, true, "Running %s,\nnewer than the latest\nrelease %s.", running, m.version);
        wait_exit();
        break;
    case OTA_OFFER_BAD:
        show("failed", -1, false, true, "The latest release has no usable version.");
        wait_exit();
        break;
    case OTA_OFFER_DEV:
        show("offer", -1, true, true, "Running a dev build\n(%s).\nThe latest release is %s.%s", running, m.version, again);
        if (!auto_install || again[0]) wait_install();
        break;
    case OTA_OFFER_NEWER:
        show("offer", -1, true, true, "%s is available.\nRunning %s.%s", m.version, running, again);
        if (!auto_install || again[0]) wait_install();
        break;
    }
    for (;;) {
        show("installing", 0, false, false, "Installing %s ...", m.version);
        err = install(&m);
        if (!err) break;
        show("failed", -1, true, true, "%s.\nThe knob still runs %s.", err, running);
        wait_install();                 /* Install: try again */
    }
    show("done", 100, false, false, "Installed %s.\nRestarting ...", m.version);
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

void ota_start(bool install)
{
    s_on = true;
    if (display_lock(-1)) {
        ui_update_open(on_button);
        display_unlock();
    }
    ESP_LOGI(TAG, "update mode: running %s, releases of %s", esp_app_get_description()->version, CONFIG_KNOB_OTA_REPO);
    /* core 0: the download's TLS and hashing stay off the core LVGL draws the progress on */
    if (xTaskCreatePinnedToCore(task, "ota", STACK, install ? (void *)1 : NULL, 4, &s_task, 0) != pdPASS) {
        show("failed", -1, false, false, "Out of memory. Restarting ...");
        vTaskDelay(pdMS_TO_TICKS(2000));
        esp_restart();
    }
}

/* -------------------------------------------------------------- console ---- */
static const char *state_name(const esp_partition_t *p)
{
    esp_ota_img_states_t st;
    if (!p || esp_ota_get_state_partition(p, &st) != ESP_OK) return "-";
    switch (st) {
    case ESP_OTA_IMG_NEW:            return "new";
    case ESP_OTA_IMG_PENDING_VERIFY: return "trial";
    case ESP_OTA_IMG_VALID:          return "good";
    case ESP_OTA_IMG_INVALID:        return "undone";
    case ESP_OTA_IMG_ABORTED:        return "undone";
    default:                         return "-";
    }
}

static void print_slot(const char *what, const esp_partition_t *p)
{
    esp_app_desc_t d;
    bool has = p && esp_ota_get_partition_description(p, &d) == ESP_OK;
    printf("%s %s %s state %s\n", what, p ? p->label : "none", has ? d.version : "(empty)", state_name(p));
}

const char *ota_console(int argc, char **argv)
{
    const char *w = argc > 1 ? argv[1] : "status";
    if (!strcmp(w, "check") || !strcmp(w, "install")) {
        if (s_on) return "in update mode already";
        printf("restarting into update mode\n");
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(100));
        ota_request(w[0] == 'i');      /* doesn't return */
    }
    if (strcmp(w, "status")) return "ota [status|check|install]";
    const esp_partition_t *run = esp_ota_get_running_partition();
    print_slot("running", run);
    print_slot("other", esp_ota_get_next_update_partition(NULL));
    print_slot("boots", esp_ota_get_boot_partition());
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    if (bad) print_slot("undone", bad);
    printf("repo %s  trial %s\n", CONFIG_KNOB_OTA_REPO, s_pending ? "yes" : "no");
    printf("self-check %s\n", s_check);
    if (s_on) {
        char text[sizeof s_text];
        portENTER_CRITICAL(&s_lock);
        const char *st = s_state;
        int pct = s_percent;
        memcpy(text, s_text, sizeof text);
        portEXIT_CRITICAL(&s_lock);
        for (char *p = text; *p; p++) if (*p == '\n') *p = ' ';
        printf("update %s %d \"%s\"\n", st, pct, text);
    }
    return NULL;
}
