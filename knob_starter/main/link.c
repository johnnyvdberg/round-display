#include "link.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_log.h"
#include "nvs.h"
#include "esp_mac.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "board_config.h"
#include "flash_safe.h"
#include "knob.h"
#include "lines.h"

static const char *TAG = "link";

/* a988a8ea-ea25-4f5c-a89e-c591c9246a8X, little-endian */
#define KNOB_UUID(last) BLE_UUID128_INIT(last, 0x6a, 0x24, 0xc9, 0x91, 0xc5, 0x9e, 0xa8, \
                                         0x5c, 0x4f, 0x25, 0xea, 0xea, 0xa8, 0x88, 0xa9)
static const ble_uuid128_t s_svc_uuid   = KNOB_UUID(0x80);
static const ble_uuid128_t s_cmd_uuid   = KNOB_UUID(0x81);
static const ble_uuid128_t s_state_uuid = KNOB_UUID(0x82);

typedef struct { char text[LINK_LINE_MAX]; } line_t;
#define LINK_RX_LINES 256                 /* 40 KB of PSRAM */

static QueueHandle_t s_rx;
static uint16_t s_cmd_handle;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static volatile bool s_subscribed, s_synced;
static bool s_awake = true;
static volatile bool s_hurry;             /* a sync is coming in: the fastest interval */
static volatile bool s_params_again;      /* an update was refused as one was under way */
static uint8_t s_own_addr_type;
static char s_name[32] = "Knob";
static ble_addr_t s_trust[LINK_TRUST_MAX];  /* the proxies accepted, by address */
static ble_addr_t s_conn_addr;            /* the connected proxy's address (s_trust_lock) */
static bool s_pinned;                     /* the list was set: no proxy is added by itself any
                                             more, even when the last one is removed */
static int s_trust_n;
static portMUX_TYPE s_trust_lock = portMUX_INITIALIZER_UNLOCKED;   /* host task vs setup page */
static SemaphoreHandle_t s_save_lock;     /* one NVS save at a time, of the list as it is then */
static volatile bool s_lost;              /* a line was dropped: the app asks for a new sync */

static void advertise(void);

/* ------------------------------------------------------------------ GATT ---- */
static bool queue_line(const char *line, void *ctx)
{
    line_t l;
    strlcpy(l.text, line, sizeof l.text);
    return xQueueSend(s_rx, &l, 0) == pdTRUE;
}

static int chr_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    switch (ctxt->op) {
    case BLE_GATT_ACCESS_OP_READ_CHR:
        return 0;                         /* the command value is empty between notifications */
    case BLE_GATT_ACCESS_OP_WRITE_CHR: {
        /* only the accepted proxy: a refused central can still write until its disconnect
         * goes through, a few connection events later */
        if (conn != s_conn) return BLE_ATT_ERR_INSUFFICIENT_AUTHOR;
        /* One write holds one or more lines, separated by '\n' (the blueprint packs them up
         * to LINK_WRITE_MAX bytes, so a sync takes a few writes instead of one per line).
         * The host task is the only caller: one static buffer will do. */
        static char buf[512 + 1];                  /* the largest attribute value, long writes too */
        uint16_t len = 0;
        int rc = ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof buf - 1, &len);
        if (rc != 0 && rc != BLE_HS_EMSGSIZE) return BLE_ATT_ERR_UNLIKELY;
        buf[len] = 0;
        if (lines_split(buf, LINK_LINE_MAX, queue_line, NULL) < 0) {
            ESP_LOGW(TAG, "rx queue full: lines dropped, asking for a new sync");
            s_lost = true;
        }
        knob_post(KNOB_SRC_POKE);                  /* the app task may be in a long wait */
        return 0;
    }
    default:
        return BLE_ATT_ERR_UNLIKELY;
    }
}

static const struct ble_gatt_svc_def s_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_svc_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            { .uuid = &s_cmd_uuid.u, .access_cb = chr_access,
              .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY, .val_handle = &s_cmd_handle },
            { .uuid = &s_state_uuid.u, .access_cb = chr_access,
              .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP },
            { 0 },
        },
    },
    { 0 },
};

/* --------------------------------------------------------------- trusted ----
 * The proxies the knob accepts, kept in NVS. While the list is empty the first proxy that
 * connects is added; the setup page adds and removes them by address. */
/* Saves from the host task and the setup page's take turns, and each takes its snapshot (list
 * and pin together) once it has the turn: the last save writes the latest state. The setup
 * page's task has its stack in PSRAM: trust_save() goes through flash_safe_run(). */
static void save_job(void *arg)
{
    bool *ok = arg;
    ble_addr_t a[LINK_TRUST_MAX];
    if (s_save_lock) xSemaphoreTake(s_save_lock, portMAX_DELAY);
    taskENTER_CRITICAL(&s_trust_lock);
    int n = s_trust_n;
    bool pinned = s_pinned;
    memcpy(a, s_trust, sizeof a);
    taskEXIT_CRITICAL(&s_trust_lock);
    nvs_handle_t h;
    esp_err_t e = nvs_open("link", NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = n ? nvs_set_blob(h, "trust", a, (size_t)n * sizeof a[0]) : nvs_erase_key(h, "trust");
        if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;              /* nothing to erase */
        if (e == ESP_OK) e = nvs_set_u8(h, "pinned", pinned);
        esp_err_t pe = nvs_erase_key(h, "peer");                 /* the one proxy of older firmware */
        if (e == ESP_OK && pe != ESP_ERR_NVS_NOT_FOUND) e = pe;
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    if (s_save_lock) xSemaphoreGive(s_save_lock);
    if (e != ESP_OK) ESP_LOGE(TAG, "trusted proxies not saved: %s", esp_err_to_name(e));
    *ok = e == ESP_OK;
}

static bool trust_save(void)
{
    bool ok = false;
    return flash_safe_run(save_job, &ok) && ok;
}

static void trust_load(void)
{
    nvs_handle_t h;
    s_trust_n = 0;
    if (nvs_open("link", NVS_READONLY, &h) != ESP_OK) return;
    size_t n = 0;
    if (nvs_get_blob(h, "trust", NULL, &n) == ESP_OK) {
        /* the first LINK_TRUST_MAX of a longer list (stored by firmware that allowed more) */
        ble_addr_t *all = malloc(n ? n : 1);
        if (all && nvs_get_blob(h, "trust", all, &n) == ESP_OK) {
            s_trust_n = (int)(n / sizeof all[0]);
            if (s_trust_n > LINK_TRUST_MAX) s_trust_n = LINK_TRUST_MAX;
            memcpy(s_trust, all, (size_t)s_trust_n * sizeof all[0]);
        } else {
            s_pinned = true;                 /* there is a list, unreadable: no stranger either */
        }
        free(all);
    } else {
        n = sizeof s_trust[0];
        if (nvs_get_blob(h, "peer", &s_trust[0], &n) == ESP_OK && n == sizeof s_trust[0]) s_trust_n = 1;
    }
    uint8_t pinned = 0;
    if (nvs_get_u8(h, "pinned", &pinned) != ESP_OK) pinned = s_trust_n > 0;   /* older firmware */
    s_pinned |= pinned;
    nvs_close(h);
}

/* by the 6 bytes only: an address typed on the setup page has no type */
static int trust_find(const uint8_t val[6])
{
    for (int i = 0; i < s_trust_n; i++) if (memcmp(s_trust[i].val, val, 6) == 0) return i;
    return -1;
}

#define SAVE_FAILED "Changed, but not saved: it is undone when the knob restarts"

/* NULL if added, else why not */
static const char *trust_add(const ble_addr_t *a)
{
    const char *err = NULL;
    taskENTER_CRITICAL(&s_trust_lock);
    if (trust_find(a->val) >= 0) err = "That proxy is trusted already";
    else if (s_trust_n >= LINK_TRUST_MAX) err = "The list is full: remove a proxy first";
    else { s_trust[s_trust_n++] = *a; s_pinned = true; }
    taskEXIT_CRITICAL(&s_trust_lock);
    if (!err && !trust_save()) err = SAVE_FAILED;
    return err;
}

static bool parse_addr(const char *s, uint8_t val[6])
{
    unsigned b[6];
    if (sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) return false;
    for (int i = 0; i < 6; i++) val[5 - i] = (uint8_t)b[i];    /* NimBLE keeps them reversed */
    return true;
}

static void format_addr(const uint8_t val[6], char out[18])
{
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", val[5], val[4], val[3], val[2], val[1], val[0]);
}

const char *link_trust_add(const char *addr)
{
    ble_addr_t a = { .type = BLE_ADDR_PUBLIC };
    if (!parse_addr(addr, a.val)) return "Write the address as AA:BB:CC:DD:EE:FF";
    return trust_add(&a);
}

/* the connected proxy is no longer trusted: let it go (val NULL: whichever it is). The host
 * task sets s_conn and s_conn_addr together, under the lock; this runs on the setup page's. */
static void drop_if(const uint8_t val[6])
{
    taskENTER_CRITICAL(&s_trust_lock);
    uint16_t conn = s_conn;
    bool match = conn != BLE_HS_CONN_HANDLE_NONE && (!val || memcmp(s_conn_addr.val, val, 6) == 0);
    taskEXIT_CRITICAL(&s_trust_lock);
    if (match) ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
}

const char *link_trust_remove(const char *addr)
{
    uint8_t val[6];
    if (!parse_addr(addr, val)) return "Write the address as AA:BB:CC:DD:EE:FF";
    bool removed = false;
    taskENTER_CRITICAL(&s_trust_lock);
    int i = trust_find(val);
    if (i >= 0) {
        s_trust[i] = s_trust[--s_trust_n];
        removed = true;
    }
    taskEXIT_CRITICAL(&s_trust_lock);
    if (!removed) return "That proxy is not in the list";
    bool saved = trust_save();
    drop_if(val);
    return saved ? NULL : SAVE_FAILED;
}

int link_trusted(char out[][18], int max)
{
    ble_addr_t a[LINK_TRUST_MAX];
    int n;
    taskENTER_CRITICAL(&s_trust_lock);
    n = s_trust_n < max ? s_trust_n : max;
    memcpy(a, s_trust, sizeof a);
    taskEXIT_CRITICAL(&s_trust_lock);
    for (int i = 0; i < n; i++) format_addr(a[i].val, out[i]);
    return n;
}

void link_forget(void)
{
    drop_if(NULL);
    taskENTER_CRITICAL(&s_trust_lock);
    s_trust_n = 0;
    s_pinned = false;                         /* the next proxy is accepted again */
    taskEXIT_CRITICAL(&s_trust_lock);
    trust_save();
    ESP_LOGI(TAG, "proxies forgotten: the next one to connect is accepted");
}

bool link_paired(void) { return s_trust_n > 0 || s_pinned; }
bool link_pinned(void) { return s_pinned; }

bool link_lost(void)
{
    bool lost = s_lost;
    s_lost = false;
    return lost;
}

/* accept this central? The first one is, while the list was never set (or was forgotten). */
static bool trusted(const ble_addr_t *a)
{
    taskENTER_CRITICAL(&s_trust_lock);
    bool first = !s_pinned, ok = trust_find(a->val) >= 0;
    taskEXIT_CRITICAL(&s_trust_lock);
    if (first) trust_add(a);
    return first || ok;
}

/* ------------------------------------------------------------------- GAP ---- */
static void request_params(void)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;
    /* units: interval 1.25 ms, timeout 10 ms. Asleep, slave latency lets the radio skip
     * events while it has nothing to send; the timeout must exceed (1 + latency) x interval
     * x 2 (BLE spec), so 22 s covers latency 9 at 1 s. A sync coming in: the shortest
     * interval, no latency (with latency the knob would hear a write only every 10 s
     * asleep), for the second or two it takes. */
    static const struct ble_gap_upd_params hurry = {
        .itvl_min = 6, .itvl_max = 12,              /* 7.5 ms / 15 ms */
        .latency = 0, .supervision_timeout = 400,   /* 4 s */
    };
    struct ble_gap_upd_params p = {
        .itvl_min = s_awake ? 24 : 400,             /* 30 ms  / 500 ms */
        .itvl_max = s_awake ? 40 : 800,             /* 50 ms  / 1 s    */
        .latency = s_awake ? 0 : BOARD_BLE_SLEEP_LATENCY,
        /* asleep: (1 + latency) x 1 s x 2 plus 2 s, more than the spec's minimum, which
         * NimBLE enforces (a timeout at the minimum is refused, and nothing slows down) */
        .supervision_timeout = s_awake ? 400 : 400 + 200 * BOARD_BLE_SLEEP_LATENCY,   /* 4 s / 22 s */
    };
    s_params_again = false;
    int rc = ble_gap_update_params(s_conn, s_hurry ? &hurry : &p);
    if (rc == BLE_HS_EALREADY) s_params_again = true;   /* asked again once that one is done */
    else if (rc) ESP_LOGD(TAG, "update params: %d", rc);
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    struct ble_gap_conn_desc d;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status != 0) { advertise(); break; }
        if (ble_gap_conn_find(ev->connect.conn_handle, &d) != 0) break;
        if (!trusted(&d.peer_id_addr)) {
            char a[18];
            format_addr(d.peer_id_addr.val, a);
            ESP_LOGW(TAG, "refused %s (not a trusted proxy)", a);
            ble_gap_terminate(ev->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            break;
        }
        taskENTER_CRITICAL(&s_trust_lock);
        s_conn_addr = d.peer_id_addr;
        s_conn = ev->connect.conn_handle;
        taskEXIT_CRITICAL(&s_trust_lock);
        ESP_LOGI(TAG, "proxy connected");
        s_hurry = true;                            /* the knob asks for a sync right away */
        request_params();
        /* Less time on air per write: a 240-byte write in one link-layer packet instead of
         * ten 27-byte ones (data length extension), sent at 2 Mbit/s where the proxy can.
         * Either may be refused by the proxy's controller; then nothing changes. */
        if (ble_gap_set_data_len(s_conn, 251, 2120)) ESP_LOGD(TAG, "data length: refused");
        if (ble_gap_set_prefered_le_phy(s_conn, BLE_GAP_LE_PHY_2M_MASK, BLE_GAP_LE_PHY_2M_MASK, BLE_GAP_LE_PHY_CODED_ANY))
            ESP_LOGD(TAG, "2M PHY: refused");
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        if (ev->disconnect.conn.conn_handle == s_conn) {
            taskENTER_CRITICAL(&s_trust_lock);
            s_conn = BLE_HS_CONN_HANDLE_NONE;
            taskEXIT_CRITICAL(&s_trust_lock);
            s_subscribed = false;
            ESP_LOGI(TAG, "proxy disconnected (reason 0x%x)", ev->disconnect.reason);
            knob_post(KNOB_SRC_POKE);              /* the app task may be in a long wait */
        }
        advertise();
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (ev->subscribe.attr_handle == s_cmd_handle && ev->subscribe.conn_handle == s_conn) {
            s_subscribed = ev->subscribe.cur_notify;
            knob_post(KNOB_SRC_POKE);              /* the app task sends "sync" */
        }
        break;
    case BLE_GAP_EVENT_CONN_UPDATE:
        if (ev->conn_update.conn_handle == s_conn && s_params_again) request_params();
        break;
    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "MTU %d", ev->mtu.value);
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        break;
    default:
        break;
    }
    return 0;
}

static void advertise(void)
{
    if (!s_synced || s_conn != BLE_HS_CONN_HANDLE_NONE) return;
    ble_gap_adv_stop();
    struct ble_hs_adv_fields f = { 0 };
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.uuids128 = &s_svc_uuid;
    f.num_uuids128 = 1;
    f.uuids128_is_complete = 1;
    ble_gap_adv_set_fields(&f);
    struct ble_hs_adv_fields rsp = { 0 };
    rsp.name = (const uint8_t *)s_name;
    rsp.name_len = (uint8_t)strlen(s_name);
    rsp.name_is_complete = 1;
    ble_gap_adv_rsp_set_fields(&rsp);
    struct ble_gap_adv_params p = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,
        .disc_mode = BLE_GAP_DISC_MODE_GEN,
        .itvl_min = s_awake ? 160 : 1600,         /* 100 ms / 1 s (units of 0.625 ms) */
        .itvl_max = s_awake ? 240 : 2000,
    };
    int rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc) ESP_LOGW(TAG, "advertising: %d", rc);
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    s_synced = true;
    char a[18];
    link_address(a);
    ESP_LOGI(TAG, "ready as \"%s\" %s%s", s_name, a, s_pinned ? "" : " (accepts the first proxy)");
    advertise();
}

/* esp_restart() (an update, a setting, the radar, the console): hang up first, so Home Assistant
 * knows at once and reconnects as soon as the knob is back, instead of waiting out the
 * supervision timeout (4 s awake, 22 s asleep). The proxy hears it at the next connection
 * event: up to a second asleep. */
static void link_shutdown(void)
{
    uint16_t conn = s_conn;
    if (conn == BLE_HS_CONN_HANDLE_NONE) return;
    if (ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM) != 0) return;
    for (int i = 0; i < 60 && s_conn != BLE_HS_CONN_HANDLE_NONE; i++) vTaskDelay(pdMS_TO_TICKS(20));
}

static void on_reset(int reason) { s_synced = false; ESP_LOGW(TAG, "host reset %d", reason); }

static void host_task(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* ------------------------------------------------------------------- API ---- */
esp_err_t link_start(const char *name)
{
    /* A sync: ~90 lines for twenty devices, read as they come. At the fast interval a whole
     * sync can land in a connection event or two, while the app task waits for a frame to be
     * drawn: room for it in PSRAM, so lines aren't dropped (which would mean another sync). */
    s_rx = xQueueCreateWithCaps(LINK_RX_LINES, sizeof(line_t), MALLOC_CAP_SPIRAM);
    bool caps = s_rx != NULL;
    if (!s_rx) s_rx = xQueueCreate(64, sizeof(line_t));
    s_save_lock = xSemaphoreCreateMutex();
    if (!s_rx || !s_save_lock) {
        if (s_rx && caps) vQueueDeleteWithCaps(s_rx);
        else if (s_rx) vQueueDelete(s_rx);
        if (s_save_lock) vSemaphoreDelete(s_save_lock);
        s_rx = NULL;
        s_save_lock = NULL;
        return ESP_ERR_NO_MEM;
    }
    strncpy(s_name, name, sizeof s_name - 1);
    trust_load();
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) return err;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    if (ble_gatts_count_cfg(s_svcs) || ble_gatts_add_svcs(s_svcs)) return ESP_FAIL;
    ble_svc_gap_device_name_set(s_name);
    nimble_port_freertos_init(host_task);
    esp_register_shutdown_handler(link_shutdown);
    return ESP_OK;
}

bool link_connected(void) { return s_conn != BLE_HS_CONN_HANDLE_NONE && s_subscribed; }

bool link_send(const char *text)
{
    if (!link_connected()) return false;
    struct os_mbuf *om = ble_hs_mbuf_from_flat(text, (uint16_t)strlen(text));
    return om && ble_gatts_notify_custom(s_conn, s_cmd_handle, om) == 0;
}

bool link_recv(char *line, size_t n)
{
    line_t l;
    if (!s_rx || xQueueReceive(s_rx, &l, 0) != pdTRUE) return false;
    strncpy(line, l.text, n - 1);
    line[n - 1] = 0;
    return true;
}

void link_set_awake(bool awake)
{
    if (awake == s_awake) return;
    s_awake = awake;
    request_params();
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) advertise();
}

void link_hurry(bool on)
{
    if (on == s_hurry) return;
    s_hurry = on;
    request_params();
}

void link_set_name(const char *name)
{
    strncpy(s_name, name, sizeof s_name - 1);
    ble_svc_gap_device_name_set(s_name);
    advertise();
}

void link_address(char out[18])
{
    uint8_t a[6] = { 0 };
    esp_read_mac(a, ESP_MAC_BT);              /* the public address; valid before the stack runs */
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
}
