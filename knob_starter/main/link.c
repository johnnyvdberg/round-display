#include "link.h"
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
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
#include "knob.h"

static const char *TAG = "link";

/* a988a8ea-ea25-4f5c-a89e-c591c9246a8X, little-endian */
#define KNOB_UUID(last) BLE_UUID128_INIT(last, 0x6a, 0x24, 0xc9, 0x91, 0xc5, 0x9e, 0xa8, \
                                         0x5c, 0x4f, 0x25, 0xea, 0xea, 0xa8, 0x88, 0xa9)
static const ble_uuid128_t s_svc_uuid   = KNOB_UUID(0x80);
static const ble_uuid128_t s_cmd_uuid   = KNOB_UUID(0x81);
static const ble_uuid128_t s_state_uuid = KNOB_UUID(0x82);

typedef struct { char text[LINK_LINE_MAX]; } line_t;

static QueueHandle_t s_rx;
static uint16_t s_cmd_handle;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static volatile bool s_subscribed, s_synced;
static bool s_awake = true;
static uint8_t s_own_addr_type;
static char s_name[32] = "Knob";
static ble_addr_t s_peer;                 /* the remembered proxy */
static bool s_have_peer;

static void advertise(void);

/* ------------------------------------------------------------------ GATT ---- */
static int chr_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    switch (ctxt->op) {
    case BLE_GATT_ACCESS_OP_READ_CHR:
        return 0;                         /* the command value is empty between notifications */
    case BLE_GATT_ACCESS_OP_WRITE_CHR: {
        /* One write holds one or more lines, separated by '\n' (the blueprint packs them up
         * to LINK_WRITE_MAX bytes, so a sync takes a few writes instead of one per line).
         * The host task is the only caller: one static buffer will do. */
        static char buf[512 + 1];                  /* the largest attribute value, long writes too */
        uint16_t len = 0;
        int rc = ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof buf - 1, &len);
        if (rc != 0 && rc != BLE_HS_EMSGSIZE) return BLE_ATT_ERR_UNLIKELY;
        buf[len] = 0;
        for (char *p = buf, *end; *p; p = end) {
            end = strchr(p, '\n');
            end = end ? end + 1 : p + strlen(p);
            size_t n = (size_t)(end - p);
            while (n && (p[n - 1] == '\n' || p[n - 1] == '\r')) n--;
            if (!n) continue;
            line_t l;
            /* a longer line is cut, not refused: with write-without-response nobody would
             * hear about a refusal, and targets_apply() copes with a shortened name */
            if (n > sizeof l.text - 1) {
                n = sizeof l.text - 1;
                while (n && ((unsigned char)p[n] & 0xC0) == 0x80) n--;   /* not mid-character */
            }
            memcpy(l.text, p, n);
            l.text[n] = 0;
            if (xQueueSend(s_rx, &l, 0) != pdTRUE) ESP_LOGW(TAG, "rx queue full, dropped \"%s\"", l.text);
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

/* ------------------------------------------------------------------ peer ---- */
static void peer_load(void)
{
    nvs_handle_t h;
    size_t n = sizeof s_peer;
    s_have_peer = false;
    if (nvs_open("link", NVS_READONLY, &h) != ESP_OK) return;
    s_have_peer = nvs_get_blob(h, "peer", &s_peer, &n) == ESP_OK && n == sizeof s_peer;
    nvs_close(h);
}

static void peer_save(const ble_addr_t *a)
{
    s_peer = *a;
    s_have_peer = true;
    nvs_handle_t h;
    if (nvs_open("link", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "peer", a, sizeof *a);
        nvs_commit(h);
        nvs_close(h);
    }
}

void link_forget(void)
{
    s_have_peer = false;
    nvs_handle_t h;
    if (nvs_open("link", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "peer");
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "proxy forgotten: the next one to connect is accepted");
}

bool link_paired(void) { return s_have_peer; }

/* ------------------------------------------------------------------- GAP ---- */
static void request_params(void)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;
    /* units: interval 1.25 ms, timeout 10 ms. Asleep, slave latency lets the radio skip
     * events while it has nothing to send; the timeout must exceed (1 + latency) x interval
     * x 2 (BLE spec), so 12 s covers latency 4 at 1 s. */
    struct ble_gap_upd_params p = {
        .itvl_min = s_awake ? 24 : 400,             /* 30 ms  / 500 ms */
        .itvl_max = s_awake ? 40 : 800,             /* 50 ms  / 1 s    */
        .latency = s_awake ? 0 : BOARD_BLE_SLEEP_LATENCY,
        .supervision_timeout = s_awake ? 400 : 200 + 200 * BOARD_BLE_SLEEP_LATENCY,   /* 4 s / 12 s */
    };
    int rc = ble_gap_update_params(s_conn, &p);
    if (rc) ESP_LOGD(TAG, "update params: %d", rc);
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    struct ble_gap_conn_desc d;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status != 0) { advertise(); break; }
        if (ble_gap_conn_find(ev->connect.conn_handle, &d) != 0) break;
        if (s_have_peer && ble_addr_cmp(&d.peer_id_addr, &s_peer) != 0) {
            ESP_LOGW(TAG, "refused %02X:%02X:%02X:%02X:%02X:%02X (not the remembered proxy)",
                     d.peer_id_addr.val[5], d.peer_id_addr.val[4], d.peer_id_addr.val[3],
                     d.peer_id_addr.val[2], d.peer_id_addr.val[1], d.peer_id_addr.val[0]);
            ble_gap_terminate(ev->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            break;
        }
        if (!s_have_peer) peer_save(&d.peer_id_addr);
        s_conn = ev->connect.conn_handle;
        ESP_LOGI(TAG, "proxy connected");
        request_params();
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        if (ev->disconnect.conn.conn_handle == s_conn) {
            s_conn = BLE_HS_CONN_HANDLE_NONE;
            s_subscribed = false;
            ESP_LOGI(TAG, "proxy disconnected (reason 0x%x)", ev->disconnect.reason);
        }
        advertise();
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (ev->subscribe.attr_handle == s_cmd_handle && ev->subscribe.conn_handle == s_conn) {
            s_subscribed = ev->subscribe.cur_notify;
            knob_post(KNOB_SRC_POKE);              /* the app task sends "sync" */
        }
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
    ESP_LOGI(TAG, "ready as \"%s\" %s%s", s_name, a, s_have_peer ? "" : " (accepts the first proxy)");
    advertise();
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
    s_rx = xQueueCreate(64, sizeof(line_t));   /* a sync: ~90 lines, read as they come */
    if (!s_rx) return ESP_ERR_NO_MEM;
    strncpy(s_name, name, sizeof s_name - 1);
    peer_load();
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) return err;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    if (ble_gatts_count_cfg(s_svcs) || ble_gatts_add_svcs(s_svcs)) return ESP_FAIL;
    ble_svc_gap_device_name_set(s_name);
    nimble_port_freertos_init(host_task);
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
