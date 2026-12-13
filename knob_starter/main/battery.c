#include "battery.h"
#include "battery_curve.h"
#include "batlearn.h"
#include "batt_est.h"
#include "board_config.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include "nvs.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "driver/usb_serial_jtag.h"
#include "esp_timer.h"
#include "esp_log.h"

static const char *TAG = "battery";

#define SAMPLE_MS_ACTIVE   5000      /* reading interval while the screen is on        */
#define SAMPLE_MS_REST    (BOARD_BATT_REST_SAMPLE_S * 1000)   /* ... while asleep          */
#define REST_AFTER_MS      5000      /* screen asleep this long => reading is "at rest" */
#define CRITICAL_MV        3400
#define SAVE_EVERY_US      (30 * 60 * 1000000LL)   /* learned currents to NVS at most this often */

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cal;
static bool s_have_cal;
static battery_t s_b;
static batt_model_t s_model;        /* batlearn: learned (or default) currents + curve */
static batt_gauge_t s_g;            /* the estimate: batt_est.h */
static int64_t s_last_sample_us, s_saved_us;
static float s_model_on, s_model_off;   /* batlearn's currents last time we looked */
static uint16_t s_model_curve[BATT_CURVE_POINTS];   /* ... and its curve */

typedef struct { float i_on, i_off, r0; } est_store_t;   /* NVS "batt"/"est": what the filter learned */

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

/* the rest-voltage curve the filter uses: this cell's (batlearn), else the generic one */
static void curve_into(batt_est_cfg_t *c)
{
    for (int i = 0; i < BATT_EST_OCV_POINTS; i++)
        c->ocv_mv[i] = s_model.has_curve ? s_model.curve_mv[i] : (float)k_batt_curve_mv_at(100 - 5 * i);
    c->curve_sd_mv = s_model.has_curve ? 6.0f : 10.0f;   /* a learned curve fits better */
}

static bool est_load(est_store_t *st)
{
    nvs_handle_t h;
    size_t len = sizeof *st;
    bool ok = false;
    if (nvs_open("batt", NVS_READONLY, &h) == ESP_OK) {
        ok = nvs_get_blob(h, "est", st, &len) == ESP_OK && len == sizeof *st &&
             st->i_on > 1 && st->i_on < 1000 && st->i_off > 0 && st->i_off < 1000 && st->r0 > 10 && st->r0 < 2000;
        nvs_close(h);
    }
    return ok;
}

static void est_save(void)
{
    est_store_t st = { s_g.ekf.x[BE_ION], s_g.ekf.x[BE_IOFF], s_g.ekf.x[BE_R0] };
    nvs_handle_t h;
    if (nvs_open("batt", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "est", &st, sizeof st);
    nvs_commit(h);
    nvs_close(h);
}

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
    batlearn_init(&s_model);

    batt_est_cfg_t c = {
        .cap_mah = BOARD_BATT_MAH,
        .r0_mohm = BOARD_BATT_RINT_MOHM,
        .r1_mohm = BOARD_BATT_R1_MOHM,
        .tau_s = BOARD_BATT_TAU_S,
        .curve_len = 0.15f,
    };
    curve_into(&c);
    est_store_t st;
    if (est_load(&st)) {                      /* what the filter learned before */
        c.r0_mohm = st.r0;
        batt_gauge_init(&s_g, &c, st.i_on, st.i_off, 15);
        ESP_LOGI(TAG, "learned: %.0f mA screen on, %.1f mA off, %.0f mOhm", st.i_on, st.i_off, st.r0);
    } else {                                  /* the configured guesses, or batlearn's fit */
        batt_gauge_init(&s_g, &c, s_model.ma_on, s_model.ma_off, s_model.sessions ? 15 : 40);
    }
    s_model_on = s_model.ma_on;
    s_model_off = s_model.ma_off;
    memcpy(s_model_curve, s_model.curve_mv, sizeof s_model_curve);
    return ESP_OK;
}

void battery_update(uint32_t screen_asleep_ms)
{
    int64_t now = esp_timer_get_time();
    bool at_rest = screen_asleep_ms >= REST_AFTER_MS;
    bool screen_on = screen_asleep_ms == 0;
    int interval = at_rest ? SAMPLE_MS_REST : SAMPLE_MS_ACTIVE;
    s_b.usb = usb_serial_jtag_is_connected();

    /* batlearn finished a full discharge and fitted new currents or a curve: use them */
    if (s_model.ma_on != s_model_on || s_model.ma_off != s_model_off) {
        batt_est_set_currents(&s_g.ekf, s_model.ma_on, s_model.ma_off, 10);
        s_model_on = s_model.ma_on;
        s_model_off = s_model.ma_off;
    }
    if (memcmp(s_model_curve, s_model.curve_mv, sizeof s_model_curve)) {
        memcpy(s_model_curve, s_model.curve_mv, sizeof s_model_curve);
        curve_into(&s_g.ekf.c);
    }

    float mv = -1;
    /* a second early is on time: the app task's 60 s wake mustn't miss a 60 s sample by a hair */
    if (!s_last_sample_us || now - s_last_sample_us >= ((int64_t)interval - 1000) * 1000) {
        s_last_sample_us = now;
        int pin = read_pin_mv();
        if (pin >= 0) mv = pin * BOARD_BATT_DIVIDER * BOARD_BATT_CAL;
    }
    batt_gauge_step(&s_g, now / 1e6, screen_on, at_rest, s_b.usb, mv);

    if (mv > 0) {
        /* for batlearn's log: the reading with the sag put back, as before */
        float i = s_g.ekf.x[screen_on ? BE_ION : BE_IOFF];
        s_b.mv = (int)(mv + (s_g.ext ? 0 : s_g.ekf.x[BE_R0] * i / 1000.0f) + 0.5f);
        s_b.valid = true;
    }
    s_b.mv_rest = (int)(s_g.rest_mv + 0.5f);
    s_b.soc = s_g.shown;
    s_b.ext = s_g.ext;
    s_b.charging = s_g.charging;
    s_b.low = s_b.valid && s_b.soc >= 0 && s_b.soc <= 10 && !s_b.ext;
    s_b.critical = s_b.mv_rest && s_b.mv_rest < CRITICAL_MV && !s_b.ext;

    if (now - s_saved_us > SAVE_EVERY_US && s_g.started) {
        s_saved_us = now;
        est_save();
    }

#if BOARD_BATT_LEARN
    batlearn_tick(now, &s_b, screen_on, at_rest);
#endif
}

battery_t battery_get(void) { return s_b; }

void battery_print(void)
{
    const batt_est_t *e = &s_g.ekf;
    printf("battery %d%% shown, %.1f%% +- %.1f estimated  %d mV (rest %d)  usb %d  ext %d  charging %d  full %d\n",
           s_b.soc, e->x[BE_Z] * 100, batt_est_soc_sd(e) * 100, s_b.mv, s_b.mv_rest, s_b.usb, s_b.ext,
           s_b.charging, s_g.full);
    printf("  learned: %.0f +- %.0f mA screen on, %.1f +- %.1f mA off, %.0f mOhm; curve %s, off by %.0f mV here, "
           "relaxing %.0f mV; last reading %+.0f mV from the model (+- %.0f)\n",
           e->x[BE_ION], sqrtf(e->P[BE_ION][BE_ION]), e->x[BE_IOFF], sqrtf(e->P[BE_IOFF][BE_IOFF]), e->x[BE_R0],
           s_model.has_curve ? "learned" : "generic", e->x[BE_B], e->x[BE_VP], e->innov_mv, e->sigma_mv);
}
