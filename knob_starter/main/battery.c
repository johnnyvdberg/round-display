#include "battery.h"
#include "battery_curve.h"
#include "board_config.h"
#include <stdio.h>
#include <stdlib.h>
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "driver/usb_serial_jtag.h"
#include "esp_timer.h"
#include "esp_log.h"
#if BOARD_BATT_LOG
#include <string.h>
#include "esp_partition.h"
#endif

static const char *TAG = "battery";

#define SAMPLE_MS_ACTIVE   5000      /* reading interval while the screen is on        */
#define SAMPLE_MS_REST    10000      /* ... while asleep                                */
#define REST_AFTER_MS      5000      /* screen asleep this long => reading is "at rest" */
#define CRITICAL_MV        3400
#define FULL_MV            4150

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cal;
static bool s_have_cal;
static battery_t s_b;
static float s_soc = -1;             /* hybrid estimate, % */
static int64_t s_last_sample_us, s_last_track_us;
static int s_rest_ref_mv;            /* rest voltage at the start of the current trend window */
static int64_t s_rest_ref_us;

static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

/* 32 samples, drop the 8 lowest and 8 highest, average the rest. Returns pin mV, or -1. */
static int read_pin_mv(void)
{
    int v[32], n = 0;
    for (int i = 0; i < 32; i++) {
        int raw, mv;
        if (adc_oneshot_read(s_adc, ADC_CHANNEL_0, &raw) != ESP_OK) continue;
        if (s_have_cal && adc_cali_raw_to_voltage(s_cal, raw, &mv) == ESP_OK) v[n++] = mv;
        else v[n++] = raw * 3300 / 4095;
    }
    if (n < 16) return -1;
    qsort(v, n, sizeof v[0], cmp_int);
    int lo = n / 4, hi = n - n / 4, sum = 0;
    for (int i = lo; i < hi; i++) sum += v[i];
    return sum / (hi - lo);
}

static int soc_from_mv(int mv)
{
    const int n = sizeof k_batt_curve / sizeof k_batt_curve[0];
    if (mv >= k_batt_curve[0].mv) return 100;
    if (mv <= k_batt_curve[n - 1].mv) return 0;
    for (int i = 1; i < n; i++) {
        if (mv >= k_batt_curve[i].mv) {
            int dv = k_batt_curve[i - 1].mv - k_batt_curve[i].mv;
            int ds = k_batt_curve[i - 1].soc - k_batt_curve[i].soc;
            return k_batt_curve[i].soc + (mv - k_batt_curve[i].mv) * ds / dv;
        }
    }
    return 0;
}

#if BOARD_BATT_LOG
/* ---------------------------------------------------------------------------------------
 * Discharge logger. USB powers (and charges) the board, so a discharge can't be logged over
 * USB. Instead: when USB goes away, a new log starts in the "battlog" flash partition, one
 * record per minute (survives the battery dying). While on USB, the stored log is printed
 * every minute between BATLOG_BEGIN / BATLOG_END, for `knob-flash monitor --log file`.
 * ------------------------------------------------------------------------------------- */
typedef struct __attribute__((packed)) {
    uint32_t t_s;          /* seconds since the log started */
    uint16_t mv, mv_rest;
    uint8_t  soc, flags;   /* bit0 screen on, bit1 usb */
    uint16_t pad;          /* 12 bytes; 0xFFFFFFFF t_s marks free space */
} batlog_rec_t;

static const esp_partition_t *s_part;
static size_t s_off;                  /* next free record offset */
static bool s_logging, s_prev_usb;
static int64_t s_log_start_us, s_last_rec_us, s_last_dump_us;

static void log_scan(void)
{
    s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "battlog");
    if (!s_part) { ESP_LOGW(TAG, "no battlog partition: logger off"); return; }
    batlog_rec_t r;
    for (s_off = 0; s_off + sizeof r <= s_part->size; s_off += sizeof r) {
        if (esp_partition_read(s_part, s_off, &r, sizeof r) != ESP_OK || r.t_s == 0xFFFFFFFF) break;
    }
}

static void log_start(int64_t now)
{
    if (!s_part) return;
    esp_partition_erase_range(s_part, 0, s_part->size);
    s_off = 0;
    s_logging = true;
    s_log_start_us = now;
    s_last_rec_us = 0;
    ESP_LOGI(TAG, "discharge log started");
}

static void log_record(int64_t now, bool screen_on)
{
    if (!s_part || !s_logging || s_off + sizeof(batlog_rec_t) > s_part->size) return;
    if (s_last_rec_us && now - s_last_rec_us < 60 * 1000000LL) return;
    s_last_rec_us = now;
    batlog_rec_t r = {
        .t_s = (uint32_t)((now - s_log_start_us) / 1000000), .mv = (uint16_t)s_b.mv,
        .mv_rest = (uint16_t)s_b.mv_rest, .soc = (uint8_t)s_b.soc,
        .flags = (uint8_t)((screen_on ? 1 : 0) | (s_b.usb ? 2 : 0)), .pad = 0,
    };
    if (esp_partition_write(s_part, s_off, &r, sizeof r) == ESP_OK) s_off += sizeof r;
}

static void log_dump(void)
{
    if (!s_part) return;
    printf("BATLOG_BEGIN,%u\n", (unsigned)(s_off / sizeof(batlog_rec_t)));
    batlog_rec_t r;
    for (size_t o = 0; o < s_off; o += sizeof r) {
        if (esp_partition_read(s_part, o, &r, sizeof r) != ESP_OK) break;
        printf("BATLOG,%lu,%u,%u,%s,%u,%u\n", (unsigned long)r.t_s, r.mv, r.mv_rest,
               (r.flags & 1) ? "on" : "off", (r.flags >> 1) & 1, r.soc);
    }
    printf("BATLOG_END\n");
}

static void log_tick(int64_t now, uint32_t screen_asleep_ms)
{
    if (!s_part) return;
    if (s_prev_usb && !s_b.usb) log_start(now);          /* unplugged: new discharge */
    s_prev_usb = s_b.usb;
    if (s_b.usb) {
        s_logging = false;
        if (now - s_last_dump_us >= 60 * 1000000LL) { s_last_dump_us = now; log_dump(); }
    } else if (s_b.valid) {
        log_record(now, screen_asleep_ms == 0);
    }
}
#endif

esp_err_t battery_init(void)
{
    adc_oneshot_unit_init_cfg_t uc = { .unit_id = ADC_UNIT_1 };
    esp_err_t err = adc_oneshot_new_unit(&uc, &s_adc);
    if (err != ESP_OK) return err;
    adc_oneshot_chan_cfg_t cc = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    if ((err = adc_oneshot_config_channel(s_adc, ADC_CHANNEL_0, &cc)) != ESP_OK) return err;
    adc_cali_curve_fitting_config_t cf = {
        .unit_id = ADC_UNIT_1, .chan = ADC_CHANNEL_0,
        .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    s_have_cal = adc_cali_create_scheme_curve_fitting(&cf, &s_cal) == ESP_OK;
    if (!s_have_cal) ESP_LOGW(TAG, "no ADC calibration in eFuse: readings less accurate");
#if BOARD_BATT_LOG
    log_scan();
    /* Booted on battery (not on USB): treat it as the start of a discharge. */
    s_prev_usb = usb_serial_jtag_is_connected();
    if (!s_prev_usb) log_start(esp_timer_get_time());
#endif
    return ESP_OK;
}

void battery_update(uint32_t screen_asleep_ms)
{
    int64_t now = esp_timer_get_time();
    bool at_rest = screen_asleep_ms >= REST_AFTER_MS;
    int interval = at_rest ? SAMPLE_MS_REST : SAMPLE_MS_ACTIVE;
    s_b.usb = usb_serial_jtag_is_connected();

    /* Track usage between readings (not while on USB). */
    if (s_soc >= 0 && s_last_track_us && !s_b.usb) {
        float ma = screen_asleep_ms ? BOARD_BATT_MA_SCREEN_OFF : BOARD_BATT_MA_SCREEN_ON;
        float hours = (now - s_last_track_us) / 3.6e9f;
        s_soc -= ma * hours / BOARD_BATT_MAH * 100.0f;
        if (s_soc < 0) s_soc = 0;
    }
    s_last_track_us = now;

    if (s_last_sample_us && now - s_last_sample_us < (int64_t)interval * 1000) goto out;
    s_last_sample_us = now;

    int pin = read_pin_mv();
    if (pin < 0) goto out;
    int mv = (int)(pin * BOARD_BATT_DIVIDER * BOARD_BATT_CAL + 0.5f);
    if (!at_rest && !s_b.usb) {
        mv += BOARD_BATT_MA_SCREEN_ON * BOARD_BATT_RINT_MOHM / 1000;   /* sag correction */
    }
    s_b.mv = mv;
    s_b.valid = true;

    if (at_rest) {
        s_b.mv_rest = s_b.mv_rest ? (s_b.mv_rest * 7 + mv * 3) / 10 : mv;
        /* Charging: on USB and the rest voltage keeps rising (>= 15 mV in 5 min). */
        if (!s_rest_ref_us || now - s_rest_ref_us > 5 * 60 * 1000000LL) {
            s_b.charging = s_b.usb && s_rest_ref_us && s_b.mv_rest - s_rest_ref_mv >= 15;
            s_rest_ref_mv = s_b.mv_rest;
            s_rest_ref_us = now;
        }
    }
    if (!s_b.usb) s_b.charging = false;

    int soc_v = soc_from_mv(at_rest ? s_b.mv_rest : mv);
    if (s_soc < 0) {
        s_soc = soc_v;                                   /* first reading */
    } else if (s_b.usb) {
        /* On USB the voltage reads the charger, not the cell: only accept "full". */
        if (!s_b.charging && s_b.mv_rest >= FULL_MV) s_soc = 100;
    } else {
        /* Pull towards the voltage-based value with a time constant: ~2 min for rest readings
         * (trusted), ~30 min for readings under load (sag and noise). */
        float tau_s = at_rest ? 120.0f : 1800.0f;
        float w = (interval / 1000.0f) / tau_s;
        s_soc += w * (soc_v - s_soc);
    }

out:
    if (s_soc >= 0) s_b.soc = (int)(s_soc + 0.5f);
    s_b.low = s_b.valid && s_b.soc <= 10 && !s_b.usb;
    s_b.critical = s_b.mv_rest && s_b.mv_rest < CRITICAL_MV && !s_b.usb;

#if BOARD_BATT_LOG
    log_tick(now, screen_asleep_ms);
#endif
}

battery_t battery_get(void) { return s_b; }
