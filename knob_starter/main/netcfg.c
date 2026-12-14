#include "netcfg.h"
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <sys/param.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_mac.h"
#include "esp_http_server.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_memory_utils.h"
#include "nvs.h"
#include "cJSON.h"
#include "lwip/sockets.h"
#include "settings.h"
#include "link.h"
#include "dns_server.h"
#include "flash_safe.h"

static const char *TAG = "netcfg";

#define AP_IP          "192.168.4.1"
#define IDLE_OFF_US    (10LL * 60 * 1000000)   /* Wi-Fi off after 10 min without a request */
#define AP_LINGER_US   (120LL * 1000000)       /* setup: keep the AP 2 min after joining */
#define CONNECT_TRIES  4
#define HTTPD_STACK_PSRAM     12288            /* the web server's stack (http_start) */
#define HTTPD_STACK_INTERNAL  8192

extern const char config_html_start[] asm("_binary_config_html_start");
extern const char config_html_end[]   asm("_binary_config_html_end");
extern const char blueprint_start[]   asm("_binary_knob_blueprint_yaml_start");
extern const char blueprint_end[]     asm("_binary_knob_blueprint_yaml_end");
extern const char proxy_start[]       asm("_binary_knob_proxy_yaml_start");
extern const char proxy_end[]         asm("_binary_knob_proxy_yaml_end");

static SemaphoreHandle_t s_mux;              /* netcfg_start/stop */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;   /* s_info */
static net_info_t s_info;
static bool s_inited, s_wifi_up, s_setup_flow;
static esp_netif_t *s_netif_ap, *s_netif_sta;
static int s_tries;
static char s_token[12];
static httpd_handle_t s_http;
static esp_timer_handle_t s_idle_timer, s_linger_timer;
static volatile int64_t s_last_req_us;
static dns_server_handle_t s_dns;

/* ----------------------------------------------------------------- state ---- */
static void set_state(net_state_t st, const char *url)
{
    portENTER_CRITICAL(&s_lock);
    s_info.state = st;
    if (url) strlcpy(s_info.url, url, sizeof s_info.url);
    s_info.gen++;
    portEXIT_CRITICAL(&s_lock);
}

void netcfg_get(net_info_t *out)
{
    portENTER_CRITICAL(&s_lock);
    *out = s_info;
    portEXIT_CRITICAL(&s_lock);
}

static net_state_t state(void) { net_info_t i; netcfg_get(&i); return i.state; }

/* the home network, saved in NVS once the knob joined it (pass may be NULL). NVS is flash:
 * through flash_safe_run(), as the setup page's handlers call this on a PSRAM stack. */
typedef struct { char *ssid, *pass; bool ok; } wifi_job_t;

static void load_job(void *arg)
{
    wifi_job_t *j = arg;
    char ssid[33] = "", pass[65] = "";          /* on this (internal) stack: NVS reads into it */
    nvs_handle_t h;
    j->ok = false;
    if (nvs_open("net", NVS_READONLY, &h) != ESP_OK) return;
    size_t len = sizeof ssid;
    j->ok = nvs_get_str(h, "ssid", ssid, &len) == ESP_OK && ssid[0];
    len = sizeof pass;
    if (j->pass && nvs_get_str(h, "pass", pass, &len) != ESP_OK) pass[0] = 0;
    nvs_close(h);
    memcpy(j->ssid, ssid, sizeof ssid);
    if (j->pass) memcpy(j->pass, pass, sizeof pass);
}

static bool saved_wifi(char ssid[33], char pass[65])
{
    wifi_job_t j = { .ssid = ssid, .pass = pass };
    ssid[0] = 0;
    if (pass) pass[0] = 0;
    return flash_safe_run(load_job, &j) && j.ok;
}

static void save_job(void *arg)                 /* the network just joined: remember it */
{
    wifi_job_t *j = arg;
    wifi_config_t c;
    nvs_handle_t h;
    j->ok = esp_wifi_get_config(WIFI_IF_STA, &c) == ESP_OK && nvs_open("net", NVS_READWRITE, &h) == ESP_OK;
    if (!j->ok) return;
    /* the driver's fields need not end in a NUL (a 32-byte name, a 64-digit hex key) */
    char ssid[33] = "", pass[65] = "";
    memcpy(ssid, c.sta.ssid, sizeof c.sta.ssid);
    memcpy(pass, c.sta.password, sizeof c.sta.password);
    j->ok = nvs_set_str(h, "ssid", ssid) == ESP_OK && nvs_set_str(h, "pass", pass) == ESP_OK &&
            nvs_commit(h) == ESP_OK;
    nvs_close(h);
}

static bool save_wifi(void)
{
    wifi_job_t j = { 0 };
    bool ok = flash_safe_run(save_job, &j) && j.ok;
    if (!ok) ESP_LOGE(TAG, "the network was joined but could not be saved");
    return ok;
}

static bool saved_ssid(char *out, size_t n) { char s[33]; bool ok = saved_wifi(s, NULL); strlcpy(out, ok ? s : "", n); return ok; }

bool netcfg_has_wifi(void) { char s[33]; return saved_wifi(s, NULL); }
bool netcfg_saved(char ssid[33], char pass[65]) { return saved_wifi(ssid, pass); }

static void random_text(char *out, size_t len)
{
    static const char abc[] = "abcdefghjkmnpqrstuvwxyz23456789";   /* nothing to misread */
    for (size_t i = 0; i < len; i++) out[i] = abc[esp_random() % (sizeof abc - 1)];
    out[len] = 0;
}

/* ------------------------------------------------------------ captive DNS ----
 * Every name resolves to the knob on the access point, so a phone's captive-portal check
 * opens the setup page by itself. dns_server is ESP-IDF's captive_portal example component
 * (components/dns_server), changed where it says knob_starter. */
static void dns_start(void)
{
    /* Runs while Wi-Fi is on; dns_stop() ends it with Wi-Fi. The component is changed so its
     * task notices the stop and closes its own socket (it was deleted holding port 53), and
     * so its stack is in PSRAM. It
     * listens on all interfaces: on the home network it would answer a DNS query sent to the
     * knob with the access point's address. Nothing on a normal network asks it. */
    if (s_dns) return;
    esp_log_level_set("example_dns_redirect_server", ESP_LOG_WARN);   /* one line per query */
    dns_server_config_t c = DNS_SERVER_CONFIG_SINGLE("*", "WIFI_AP_DEF");
    s_dns = start_dns_server(&c);
}

static void dns_stop(void)
{
    if (!s_dns) return;
    stop_dns_server(s_dns);
    s_dns = NULL;
}

/* ----------------------------------------------------------------- HTTP ---- */
static bool via_ap(httpd_req_t *req)
{
    struct sockaddr_storage a;
    socklen_t l = sizeof a;
    if (getsockname(httpd_req_to_sockfd(req), (struct sockaddr *)&a, &l) != 0) return false;
    uint32_t ap = inet_addr(AP_IP);
    if (a.ss_family == AF_INET) return ((struct sockaddr_in *)&a)->sin_addr.s_addr == ap;
#if CONFIG_LWIP_IPV6
    if (a.ss_family == AF_INET6) return ((struct sockaddr_in6 *)&a)->sin6_addr.un.u32_addr[3] == ap;
#endif
    return false;
}

/* On the access point, seeing the screen got you in already; on the home network the token
 * from the QR code is needed. */
static bool authorised(httpd_req_t *req)
{
    s_last_req_us = esp_timer_get_time();
    if (via_ap(req)) return true;
    char t[16] = "";
    if (httpd_req_get_hdr_value_str(req, "X-Token", t, sizeof t) != ESP_OK) {
        char q[64];
        if (httpd_req_get_url_query_str(req, q, sizeof q) == ESP_OK) httpd_query_key_value(q, "t", t, sizeof t);
    }
    if (s_token[0] && strcmp(t, s_token) == 0) return true;
    httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Scan the QR code on the knob again");
    return false;
}

static esp_err_t send_json(httpd_req_t *req, cJSON *j)
{
    char *s = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    if (!s) return httpd_resp_send_500(req);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t e = httpd_resp_sendstr(req, s);
    free(s);
    return e;
}

static cJSON *recv_json(httpd_req_t *req)
{
    char buf[512];
    int len = MIN(req->content_len, sizeof buf - 1), got = 0;
    while (got < len) {
        int r = httpd_req_recv(req, buf + got, len - got);
        if (r <= 0) return NULL;
        got += r;
    }
    buf[got] = 0;
    return cJSON_Parse(buf);
}

static esp_err_t send_text(httpd_req_t *req, const char *type, const char *start, const char *end)
{
    s_last_req_us = esp_timer_get_time();
    httpd_resp_set_type(req, type);
    return httpd_resp_send(req, start, end - start - 1);    /* EMBED_TXTFILES adds a NUL */
}

static esp_err_t page_get(httpd_req_t *req) { return send_text(req, "text/html", config_html_start, config_html_end); }
static esp_err_t blueprint_get(httpd_req_t *req) { return send_text(req, "text/plain", blueprint_start, blueprint_end); }
static esp_err_t proxy_get(httpd_req_t *req) { return send_text(req, "text/plain", proxy_start, proxy_end); }

static esp_err_t info_get(httpd_req_t *req)
{
    if (!authorised(req)) return ESP_OK;
    settings_t s = settings_get();
    char addr[18], ssid[33] = "";
    link_address(addr);
    saved_ssid(ssid, sizeof ssid);
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "name", s.name);
    cJSON_AddBoolToObject(j, "haptics", s.haptics);
    cJSON_AddNumberToObject(j, "sleep_s", s.sleep_s);
    cJSON_AddNumberToObject(j, "deep_h", s.deep_h);
    cJSON_AddBoolToObject(j, "home_set", s.home_set);
    if (s.home_set) {
        cJSON_AddNumberToObject(j, "home_lat", s.home_lat / 1e6);
        cJSON_AddNumberToObject(j, "home_lon", s.home_lon / 1e6);
    }
    if (s.ha_home) {
        cJSON_AddNumberToObject(j, "ha_lat", s.ha_lat / 1e6);
        cJSON_AddNumberToObject(j, "ha_lon", s.ha_lon / 1e6);
    }
    cJSON_AddStringToObject(j, "address", addr);
    cJSON_AddBoolToObject(j, "ble_paired", link_paired());
    cJSON_AddBoolToObject(j, "pinned", link_pinned());
    char trusted[LINK_TRUST_MAX][18];
    int nt = link_trusted(trusted, LINK_TRUST_MAX);
    cJSON *ta = cJSON_AddArrayToObject(j, "trusted");
    for (int i = 0; i < nt; i++) cJSON_AddItemToArray(ta, cJSON_CreateString(trusted[i]));
    cJSON_AddNumberToObject(j, "trust_max", LINK_TRUST_MAX);
    cJSON_AddBoolToObject(j, "ble_connected", link_connected());
    cJSON_AddStringToObject(j, "ssid", ssid);
    cJSON_AddBoolToObject(j, "setup", via_ap(req));
    cJSON_AddStringToObject(j, "build", __DATE__ " " __TIME__);
    cJSON *fa = cJSON_AddArrayToObject(j, "feel");     /* Knob feel: the page builds its fields from this */
    for (int i = 0; i < FEEL_N; i++) {
        const feel_param_t *p = &feel_params[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "key", p->key);
        cJSON_AddStringToObject(o, "name", p->name);
        cJSON_AddStringToObject(o, "unit", p->unit);
        cJSON_AddStringToObject(o, "help", p->help);
        cJSON_AddNumberToObject(o, "min", p->min);
        cJSON_AddNumberToObject(o, "max", p->max);
        cJSON_AddNumberToObject(o, "step", p->step);
        cJSON_AddNumberToObject(o, "def", p->def);
        cJSON_AddBoolToObject(o, "can_off", p->can_off);
        cJSON_AddNumberToObject(o, "value", s.feel[i]);
        cJSON_AddItemToArray(fa, o);
    }
    return send_json(req, j);
}

static esp_err_t status_get(httpd_req_t *req)
{
    if (!authorised(req)) return ESP_OK;
    net_info_t ni;
    netcfg_get(&ni);
    static const char *names[] = { "off", "starting", "setup", "setup", "connecting", "ready", "failed" };
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "state", names[ni.state]);
    cJSON_AddStringToObject(j, "ssid", ni.ssid);
    cJSON_AddStringToObject(j, "url", ni.state == NET_READY ? ni.url : "");
    return send_json(req, j);
}

static esp_err_t scan_get(httpd_req_t *req)
{
    if (!authorised(req)) return ESP_OK;
    cJSON *arr = cJSON_CreateArray();
    if (esp_wifi_scan_start(NULL, true) == ESP_OK) {
        uint16_t n = 20;
        wifi_ap_record_t *r = calloc(n, sizeof *r);
        if (r && esp_wifi_scan_get_ap_records(&n, r) == ESP_OK) {
            for (int i = 0; i < n; i++) {                 /* sorted by signal; keep the first of each name */
                if (!r[i].ssid[0]) continue;
                bool dup = false;
                for (int k = 0; k < i; k++) dup |= strcmp((char *)r[k].ssid, (char *)r[i].ssid) == 0;
                if (dup) continue;
                cJSON *o = cJSON_CreateObject();
                cJSON_AddStringToObject(o, "ssid", (char *)r[i].ssid);
                cJSON_AddNumberToObject(o, "rssi", r[i].rssi);
                cJSON_AddBoolToObject(o, "open", r[i].authmode == WIFI_AUTH_OPEN);
                cJSON_AddItemToArray(arr, o);
            }
        }
        free(r);
    }
    return send_json(req, arr);
}

static esp_err_t wifi_post(httpd_req_t *req)
{
    if (!authorised(req)) return ESP_OK;
    cJSON *j = recv_json(req);
    const char *ssid = cJSON_GetStringValue(cJSON_GetObjectItem(j, "ssid"));
    const char *pass = cJSON_GetStringValue(cJSON_GetObjectItem(j, "pass"));
    const char *bad = !j ? "bad request" : !ssid || !ssid[0] ? "network name missing"
                    : strlen(ssid) > 32 || (pass && strlen(pass) > 63) ? "network name or password too long" : NULL;
    if (bad) {
        cJSON_Delete(j);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, bad);
    }
    wifi_config_t c = { 0 };
    memcpy(c.sta.ssid, ssid, strlen(ssid));         /* up to 32 bytes: need not end in a NUL */
    if (pass) memcpy(c.sta.password, pass, strlen(pass));
    portENTER_CRITICAL(&s_lock);
    strlcpy(s_info.ssid, ssid, sizeof s_info.ssid);
    portEXIT_CRITICAL(&s_lock);
    cJSON_Delete(j);
    /* If the station is connected or trying, disconnect: its DISCONNECTED event starts the
     * new attempt (and must not count as a failed try). Otherwise connect right away. */
    net_state_t prev = state();
    bool busy = prev == NET_READY || prev == NET_CONNECTING;
    s_tries = busy ? -1 : 0;
    set_state(NET_CONNECTING, NULL);
    esp_wifi_set_config(WIFI_IF_STA, &c);
    if (busy) esp_wifi_disconnect();
    else esp_wifi_connect();
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t settings_post(httpd_req_t *req)
{
    if (!authorised(req)) return ESP_OK;
    cJSON *j = recv_json(req);
    if (!j) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad JSON");
    settings_t s = settings_get();
    const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(j, "name"));
    cJSON *h = cJSON_GetObjectItem(j, "haptics"), *sl = cJSON_GetObjectItem(j, "sleep_s");
    cJSON *dh = cJSON_GetObjectItem(j, "deep_h");
    if (name) {
        strlcpy(s.name, name, sizeof s.name);
        size_t n = strlen(s.name), k = n;              /* don't end in half a UTF-8 character */
        while (k && ((unsigned char)s.name[k - 1] & 0xC0) == 0x80) k--;
        if (k && ((unsigned char)s.name[k - 1] & 0x80)) {
            unsigned char lead = (unsigned char)s.name[k - 1];
            size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
            if (n - (k - 1) < need) s.name[k - 1] = 0;
        }
    }
    if (cJSON_IsBool(h)) s.haptics = cJSON_IsTrue(h);
    if (cJSON_IsNumber(sl)) s.sleep_s = (uint16_t)MAX(0, MIN(3600, sl->valueint));
    if (cJSON_IsNumber(dh)) s.deep_h = (uint8_t)MAX(0, MIN(72, dh->valueint));
    cJSON *fe = cJSON_GetObjectItem(j, "feel");          /* { "settle": 300, ... }: clamped */
    for (int i = 0; cJSON_IsObject(fe) && i < FEEL_N; i++) {
        cJSON *v = cJSON_GetObjectItem(fe, feel_params[i].key);
        if (cJSON_IsNumber(v)) s.feel[i] = (uint16_t)feel_clamp(i, (int)MAX(0, MIN(65535, v->valuedouble)));
    }
    cJSON *hs = cJSON_GetObjectItem(j, "home_set"), *la = cJSON_GetObjectItem(j, "home_lat"), *lo = cJSON_GetObjectItem(j, "home_lon");
    if (cJSON_IsBool(hs)) {
        bool set = cJSON_IsTrue(hs) && cJSON_IsNumber(la) && cJSON_IsNumber(lo) && fabs(la->valuedouble) <= 90 &&
                   fabs(lo->valuedouble) <= 180;
        if (cJSON_IsTrue(hs) && !set) {
            cJSON_Delete(j);
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "latitude -90 to 90, longitude -180 to 180");
        }
        s.home_set = set;
        if (set) {
            s.home_lat = (int32_t)lround(la->valuedouble * 1e6);
            s.home_lon = (int32_t)lround(lo->valuedouble * 1e6);
        }
    }
    cJSON_Delete(j);
    if (!settings_put(&s))                          /* in use until the next restart all the same */
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Applied, but not saved: try again");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t forget_post(httpd_req_t *req)
{
    if (!authorised(req)) return ESP_OK;
    settings_request(SET_REQ_FORGET);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

/* {"add": "AA:BB:CC:DD:EE:FF"} or {"remove": "..."}: the proxies the knob accepts */
static esp_err_t trust_post(httpd_req_t *req)
{
    if (!authorised(req)) return ESP_OK;
    cJSON *j = recv_json(req);
    if (!j) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad JSON");
    const char *add = cJSON_GetStringValue(cJSON_GetObjectItem(j, "add"));
    const char *rm = cJSON_GetStringValue(cJSON_GetObjectItem(j, "remove"));
    const char *err = add ? link_trust_add(add)
                    : rm ? link_trust_remove(rm)
                    : "Expected \"add\" or \"remove\"";
    cJSON_Delete(j);
    if (err) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, err);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t reboot_post(httpd_req_t *req)
{
    if (!authorised(req)) return ESP_OK;
    settings_request(SET_REQ_REBOOT);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

/* everything else: captive-portal checks (/generate_204, /hotspot-detect.html, ...) go to the page */
static esp_err_t other_get(httpd_req_t *req)
{
    s_last_req_us = esp_timer_get_time();
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://" AP_IP "/");
    return httpd_resp_send(req, NULL, 0);
}

static void http_start(void)
{
    if (s_http) return;
    httpd_config_t c = HTTPD_DEFAULT_CONFIG();
    c.max_uri_handlers = 16;
    c.uri_match_fn = httpd_uri_match_wildcard;
    c.lru_purge_enable = true;
    /* The server's stack in PSRAM: 8 KB of internal RAM less while the setup page is open, and
     * room to spare there costs nothing. Its handlers may then not touch flash themselves: what
     * they call that does (settings_put, saved_wifi, link_trust_*) uses flash_safe_run().
     * PSRAM is chosen before the start, not retried after: a failed httpd_start leaves its
     * sockets open (ESP-IDF 5.4), so a second try couldn't have port 80. */
    c.stack_size = HTTPD_STACK_PSRAM;
    c.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < HTTPD_STACK_PSRAM + 4096) {
        c.stack_size = HTTPD_STACK_INTERNAL;       /* no PSRAM to spare: as before */
        c.task_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    }
    esp_err_t e = httpd_start(&s_http, &c);
    ESP_LOGI(TAG, "web server start: %s (stack in %s)", esp_err_to_name(e),
             c.task_caps & MALLOC_CAP_SPIRAM ? "PSRAM" : "internal RAM");
    if (e != ESP_OK) { s_http = NULL; return; }
    const httpd_uri_t uris[] = {
        { .uri = "/",               .method = HTTP_GET,  .handler = page_get },
        { .uri = "/blueprint.yaml", .method = HTTP_GET,  .handler = blueprint_get },
        { .uri = "/proxy.yaml",     .method = HTTP_GET,  .handler = proxy_get },
        { .uri = "/api/info",       .method = HTTP_GET,  .handler = info_get },
        { .uri = "/api/status",     .method = HTTP_GET,  .handler = status_get },
        { .uri = "/api/scan",       .method = HTTP_GET,  .handler = scan_get },
        { .uri = "/api/wifi",       .method = HTTP_POST, .handler = wifi_post },
        { .uri = "/api/settings",   .method = HTTP_POST, .handler = settings_post },
        { .uri = "/api/forget",     .method = HTTP_POST, .handler = forget_post },
        { .uri = "/api/trust",      .method = HTTP_POST, .handler = trust_post },
        { .uri = "/api/reboot",     .method = HTTP_POST, .handler = reboot_post },
        { .uri = "/*",              .method = HTTP_GET,  .handler = other_get },     /* last: wildcard */
    };
    for (size_t i = 0; i < sizeof uris / sizeof uris[0]; i++) httpd_register_uri_handler(s_http, &uris[i]);
}

/* ---------------------------------------------------------------- Wi-Fi ---- */
static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (state() == NET_CONNECTING) {
            esp_err_t e = esp_wifi_connect();
            if (e != ESP_OK) {                      /* no DISCONNECTED follows: say so, don't wait */
                ESP_LOGE(TAG, "connect: %s", esp_err_to_name(e));
                set_state(NET_FAILED, NULL);
            }
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
        if (state() == NET_SETUP) set_state(NET_SETUP_JOINED, "http://" AP_IP "/");
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        net_state_t st = state();
        if (st == NET_CONNECTING) {
            if (++s_tries < CONNECT_TRIES) esp_wifi_connect();
            else set_state(NET_FAILED, NULL);
        } else if (st == NET_READY) {
            esp_wifi_connect();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        char url[72];
        snprintf(url, sizeof url, "http://" IPSTR "/?t=%s", IP2STR(&e->ip_info.ip), s_token);
        net_info_t ni;
        netcfg_get(&ni);
        save_wifi();                                /* it worked: remember it */
        settings_t s = settings_get();
        if (!s.onboarded) { s.onboarded = true; settings_put(&s); }
        set_state(NET_READY, url);
        ESP_LOGI(TAG, "on %s: %s", ni.ssid, url);
        if (s_setup_flow) esp_timer_start_once(s_linger_timer, AP_LINGER_US);
    }
}

static void linger_done(void *arg)            /* setup finished: drop the access point */
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    if (state() == NET_READY) {
        esp_wifi_set_mode(WIFI_MODE_STA);
        s_setup_flow = false;
    }
    xSemaphoreGive(s_mux);
}

static void idle_check(void *arg)
{
    if (state() != NET_OFF && esp_timer_get_time() - s_last_req_us > IDLE_OFF_US) {
        ESP_LOGI(TAG, "idle: Wi-Fi off");
        netcfg_stop();
    }
}

static esp_err_t init_once(void)
{
    if (s_inited) return ESP_OK;
    ESP_ERROR_CHECK(esp_netif_init());
    const esp_timer_create_args_t idle = { .callback = idle_check, .name = "net_idle" };
    const esp_timer_create_args_t linger = { .callback = linger_done, .name = "net_linger" };
    esp_timer_create(&idle, &s_idle_timer);
    esp_timer_create(&linger, &s_linger_timer);
    s_inited = true;
    return ESP_OK;
}

/* The driver only while Wi-Fi is on: stopped but initialised it keeps about 50 KB of internal
 * RAM (its task, buffers and the netifs), which the display and Bluetooth need. The default
 * event loop (task sys_evt) carries only Wi-Fi's events here, so it comes and goes with it.
 * lwIP's own task (tiT) stays once started: ESP-IDF can't deinitialise esp_netif. */
static esp_err_t wifi_up(void)
{
    if (s_wifi_up) return ESP_OK;
    esp_err_t le = esp_event_loop_create_default();
    if (le != ESP_OK && le != ESP_ERR_INVALID_STATE) return le;
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi, NULL);
    s_netif_ap = esp_netif_create_default_wifi_ap();
    s_netif_sta = esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t e = esp_wifi_init(&cfg);
    if (e != ESP_OK) {
        esp_netif_destroy_default_wifi(s_netif_ap);
        esp_netif_destroy_default_wifi(s_netif_sta);
        s_netif_ap = s_netif_sta = NULL;
        esp_event_loop_delete_default();
        return e;
    }
    /* RAM: a network typed on the page is kept (saved_wifi) only once it worked */
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    s_wifi_up = true;
    return ESP_OK;
}

static void wifi_down(void)
{
    if (!s_wifi_up) return;
    esp_wifi_stop();
    esp_wifi_deinit();
    esp_netif_destroy_default_wifi(s_netif_ap);
    esp_netif_destroy_default_wifi(s_netif_sta);
    s_netif_ap = s_netif_sta = NULL;
    esp_event_loop_delete_default();             /* and the handlers registered on it */
    s_wifi_up = false;
}

static void stop_locked(void)
{
    if (s_http) {
        esp_err_t e = httpd_stop(s_http);
        ESP_LOGI(TAG, "web server stopped: %s", esp_err_to_name(e));
        s_http = NULL;
    }
    dns_stop();
    if (s_inited) {
        esp_timer_stop(s_idle_timer);
        esp_timer_stop(s_linger_timer);
    }
    wifi_down();
    s_setup_flow = false;
    s_token[0] = 0;
}

esp_err_t netcfg_start(bool setup)
{
    if (!s_mux) s_mux = xSemaphoreCreateMutex();
    xSemaphoreTake(s_mux, portMAX_DELAY);
    esp_err_t e = init_once();
    if (e != ESP_OK) { xSemaphoreGive(s_mux); return e; }
    stop_locked();
    if ((e = wifi_up()) != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi init: %s", esp_err_to_name(e));
        set_state(NET_FAILED, NULL);
        xSemaphoreGive(s_mux);
        return e;
    }
    random_text(s_token, 8);
    s_last_req_us = esp_timer_get_time();
    s_tries = 0;

    char ssid[33] = "", pass[65] = "";
    bool have = saved_wifi(ssid, pass);
    /* the station's network is set after the mode: before it, the driver refuses it
     * (ESP_ERR_WIFI_MODE) and the station starts with no network to join */
    wifi_config_t sta = { 0 };
    memcpy(sta.sta.ssid, ssid, strnlen(ssid, sizeof sta.sta.ssid));      /* need not end in a NUL */
    memcpy(sta.sta.password, pass, strnlen(pass, sizeof sta.sta.password));
    portENTER_CRITICAL(&s_lock);
    strlcpy(s_info.ssid, ssid, sizeof s_info.ssid);
    portEXIT_CRITICAL(&s_lock);

    if (!setup && have) {
        set_state(NET_CONNECTING, "");
        esp_wifi_set_mode(WIFI_MODE_STA);
        e = esp_wifi_set_config(WIFI_IF_STA, &sta);
        if (e != ESP_OK) ESP_LOGE(TAG, "saved network \"%s\": %s", ssid, esp_err_to_name(e));
        if (e == ESP_OK) e = esp_wifi_start();      /* STA_START connects */
    } else {
        uint8_t mac[6];
        esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
        wifi_config_t ap = { .ap = { .channel = 6, .max_connection = 2, .authmode = WIFI_AUTH_WPA2_PSK } };
        char pass[12];
        random_text(pass, 8);
        int n = snprintf((char *)ap.ap.ssid, sizeof ap.ap.ssid, "Knob-%02X%02X", mac[4], mac[5]);
        ap.ap.ssid_len = (uint8_t)n;
        strlcpy((char *)ap.ap.password, pass, sizeof ap.ap.password);
        portENTER_CRITICAL(&s_lock);
        strlcpy(s_info.ap_ssid, (char *)ap.ap.ssid, sizeof s_info.ap_ssid);
        strlcpy(s_info.ap_pass, pass, sizeof s_info.ap_pass);
        portEXIT_CRITICAL(&s_lock);
        set_state(NET_SETUP, "http://" AP_IP "/");
        s_setup_flow = true;
        esp_wifi_set_mode(WIFI_MODE_APSTA);
        if (have) esp_wifi_set_config(WIFI_IF_STA, &sta);
        esp_wifi_set_config(WIFI_IF_AP, &ap);
        e = esp_wifi_start();
        dns_start();
    }
    if (e == ESP_OK) {
        http_start();
        esp_timer_start_periodic(s_idle_timer, 5 * 1000000);
    } else {
        ESP_LOGE(TAG, "Wi-Fi start: %s", esp_err_to_name(e));
        set_state(NET_FAILED, NULL);
    }
    xSemaphoreGive(s_mux);
    return e;
}

void netcfg_stop(void)
{
    if (!s_mux) return;
    xSemaphoreTake(s_mux, portMAX_DELAY);
    stop_locked();
    set_state(NET_OFF, "");
    xSemaphoreGive(s_mux);
}

bool netcfg_started(void) { return s_inited; }

/* ------------------------------------------------------------- self-test ----
 * For the console (`wifi selftest`) and knob-flash's tests: the setup page's own requests, sent
 * by the knob to itself (127.0.0.1, with the token), so its handlers run on the web server's
 * PSRAM stack and their NVS reads and writes go through flash_safe_run(). A handler that
 * touched flash itself would restart the knob here, where the tests see it. */
static esp_err_t selftest_req(const char *path, const char *body, const char *token, int *status)
{
    char url[48];
    snprintf(url, sizeof url, "http://127.0.0.1%s", path);
    esp_http_client_config_t cfg = { .url = url, .timeout_ms = 5000,
                                     .method = body ? HTTP_METHOD_POST : HTTP_METHOD_GET };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return ESP_ERR_NO_MEM;
    esp_http_client_set_header(c, "X-Token", token);
    if (body) {
        esp_http_client_set_header(c, "Content-Type", "application/json");
        esp_http_client_set_post_field(c, body, (int)strlen(body));
    }
    esp_err_t e = esp_http_client_perform(c);
    *status = esp_http_client_get_status_code(c);
    esp_http_client_cleanup(c);
    return e;
}

static const char *stack_where(const char *task, unsigned *left)
{
    TaskHandle_t t = xTaskGetHandle(task);
    if (!t) return "none";
    *left = (unsigned)uxTaskGetStackHighWaterMark(t);
    return esp_ptr_external_ram(pxTaskGetStackStart(t)) ? "psram" : "internal";
}

const char *netcfg_selftest(void)
{
    char token[sizeof s_token];
    if (!s_mux) return "the setup page is not running: wifi setup (or on) first";
    xSemaphoreTake(s_mux, portMAX_DELAY);
    bool up = s_http != NULL;
    memcpy(token, s_token, sizeof token);
    xSemaphoreGive(s_mux);
    if (!up) return "the setup page is not running: wifi setup (or on) first";

    flash_safe_stats_t before = flash_safe_stats();
    static const struct { const char *path, *body; } reqs[] = {
        { "/api/info", NULL },              /* reads the saved network from NVS */
        { "/api/settings", "{}" },          /* writes the settings, unchanged */
        { "/api/status", NULL },
    };
    for (size_t i = 0; i < sizeof reqs / sizeof reqs[0]; i++) {
        int status = 0;
        esp_err_t e = selftest_req(reqs[i].path, reqs[i].body, token, &status);
        printf("  %-4s %-14s %s, HTTP %d\n", reqs[i].body ? "POST" : "GET", reqs[i].path, esp_err_to_name(e), status);
        if (e != ESP_OK || status != 200) return "a setup page request failed";
    }
    flash_safe_stats_t after = flash_safe_stats();

    unsigned http_left = 0, dns_left = 0;
    const char *http_at = stack_where("httpd", &http_left);
    const char *dns_at = stack_where("dns_server", &dns_left);
    unsigned handed = after.handed_off - before.handed_off;
    printf("selftest httpd=%s left=%u dns=%s left=%u handed_off=%u failed=%u helper_left=%u internal_free=%u\n",
           http_at, http_left, dns_at, dns_left, handed, after.failed - before.failed, after.min_free,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    if (after.failed != before.failed) return "flash work could not be handed off (no internal RAM)";
    /* on a PSRAM stack the info and settings requests each hand their NVS work off */
    if (!strcmp(http_at, "psram") && handed < 2) return "the handlers' flash work was not handed off";
    return NULL;
}
