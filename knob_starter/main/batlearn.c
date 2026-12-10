#include "batlearn.h"
#include "battery_curve.h"
#include "board_config.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <sys/stat.h>
#include "nvs.h"
#include "esp_log.h"

#ifndef BATLOG_DIR
#define BATLOG_DIR "/sdcard/battlog"     /* host tests point this at a temp folder */
#endif

static const char *TAG = "batlearn";

#define FULL_START_MV   4120             /* first reading at/above this = session started full */
#define RECORD_EVERY_S  60
#define MAX_SESSIONS    64               /* sessions used for the current fit (newest)        */
#define BLEND_NEW       0.3f             /* weight of a new session's curve                    */
#define PRIOR_WEIGHT    0.1f             /* configured estimates weigh like 1/10 of an average
                                            session: enough to split the very first session
                                            sensibly, quickly outweighed by real data         */

static batt_model_t *s_m;
static bool s_sd;                        /* log folder usable */

/* session state */
static bool     s_active, s_prev_usb = true, s_first_tick = true;   /* "usb": any external power */
static uint32_t s_id;
static int64_t  s_start_us, s_last_tick_us, s_last_rec_us;
static double   s_t_on, s_t_off;         /* seconds */
static int      s_first_mv, s_last_rest_mv;
static char     s_path[64];

/* ------------------------------------------------------------------ model storage ---- */
static void model_defaults(batt_model_t *m)
{
    memset(m, 0, sizeof *m);
    m->ma_on = BOARD_BATT_MA_SCREEN_ON;
    m->ma_off = BOARD_BATT_MA_SCREEN_OFF;
    m->has_curve = false;
}

static void model_save(void)
{
    nvs_handle_t h;
    if (nvs_open("batt", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "model", s_m, sizeof *s_m);
        nvs_set_u32(h, "sid", s_id);
        nvs_commit(h);
        nvs_close(h);
    }
    if (!s_sd) return;
    FILE *f = fopen(BATLOG_DIR "/model.txt", "w");
    if (!f) return;
    fprintf(f, "sessions=%u\nma_screen_on=%.1f\nma_screen_off=%.1f\n", s_m->sessions, s_m->ma_on, s_m->ma_off);
    fprintf(f, "curve_mv(100..0%%,step5)=");
    for (int i = 0; i < BATT_CURVE_POINTS; i++) fprintf(f, "%s%u", i ? "," : "", s_m->curve_mv[i]);
    fprintf(f, "\nhas_curve=%d\n", s_m->has_curve);
    fclose(f);
}

void batlearn_init(batt_model_t *model)
{
    s_m = model;
    model_defaults(s_m);
    nvs_handle_t h;
    if (nvs_open("batt", NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof *s_m;
        batt_model_t tmp;
        if (nvs_get_blob(h, "model", &tmp, &len) == ESP_OK && len == sizeof tmp &&
            tmp.ma_on > 1 && tmp.ma_on < 1000) {
            *s_m = tmp;
        }
        nvs_get_u32(h, "sid", &s_id);
        nvs_close(h);
    }
    struct stat st;
    if (stat(BATLOG_DIR, &st) != 0) mkdir(BATLOG_DIR, 0775);
    s_sd = stat(BATLOG_DIR, &st) == 0;
    ESP_LOGI(TAG, "model: %u sessions, %.0f / %.0f mA (screen on/off), %s curve; logging %s",
             s_m->sessions, s_m->ma_on, s_m->ma_off, s_m->has_curve ? "learned" : "generic",
             s_sd ? "to SD" : "off (no SD card)");
}

void batlearn_sd_detach(void) { s_sd = false; }

/* ------------------------------------------------------------------ helpers ---- */
/* Pool-adjacent-violators: make v[0..n-1] non-increasing (least-squares closest). */
static void make_non_increasing(float *v, int n)
{
    float val[BATT_CURVE_POINTS];
    int   cnt[BATT_CURVE_POINTS], k = 0;
    for (int i = 0; i < n; i++) {
        val[k] = v[i];
        cnt[k] = 1;
        k++;
        while (k > 1 && val[k - 2] < val[k - 1]) {          /* violation: merge blocks */
            val[k - 2] = (val[k - 2] * cnt[k - 2] + val[k - 1] * cnt[k - 1]) / (cnt[k - 2] + cnt[k - 1]);
            cnt[k - 2] += cnt[k - 1];
            k--;
        }
    }
    for (int b = 0, i = 0; b < k; b++) for (int j = 0; j < cnt[b]; j++) v[i++] = val[b];
}

/* ------------------------------------------------------------------ learning ---- */
/* 1. Currents: least squares over all full->empty sessions + prior pseudo-observations. */
static void learn_currents(void)
{
    FILE *f = fopen(BATLOG_DIR "/sessions.csv", "r");
    if (!f) return;
    double a11 = 0, a12 = 0, a22 = 0, r1 = 0, r2 = 0;
    int n = 0;
    char line[128];
    const double cap = BOARD_BATT_MAH;
    while (fgets(line, sizeof line, f)) {
        unsigned id, full; char end; double ton, toff; int fm, lr;
        if (sscanf(line, "%u,%u,%c,%lf,%lf,%d,%d", &id, &full, &end, &ton, &toff, &fm, &lr) != 7) continue;
        if (!full || end != 'e') continue;
        double a = ton / 3600.0, b = toff / 3600.0;           /* hours */
        a11 += a * a; a12 += a * b; a22 += b * b; r1 += a * cap; r2 += b * cap;
        if (++n >= MAX_SESSIONS) break;
    }
    fclose(f);
    if (!n) return;
    /* Prior: "I_on = configured" and "I_off = configured", each weighted like a fraction of
     * an average session's information about that current. With one session (one equation,
     * two unknowns) this decides the split; with more sessions the data dominates. */
    double w_on  = PRIOR_WEIGHT * (a11 / n > 0.01 ? a11 / n : 0.01);
    double w_off = PRIOR_WEIGHT * (a22 / n > 0.01 ? a22 / n : 0.01);
    a11 += w_on; a22 += w_off;
    r1 += w_on * BOARD_BATT_MA_SCREEN_ON;
    r2 += w_off * BOARD_BATT_MA_SCREEN_OFF;
    double det = a11 * a22 - a12 * a12;
    if (fabs(det) < 1e-9) return;
    double i_on = (r1 * a22 - r2 * a12) / det;
    double i_off = (a11 * r2 - a12 * r1) / det;
    if (i_on < 5) i_on = 5;
    if (i_on > 500) i_on = 500;
    if (i_off < 0.5) i_off = 0.5;
    if (i_off > 500) i_off = 500;
    s_m->ma_on = (float)i_on;
    s_m->ma_off = (float)i_off;
    s_m->sessions = (uint16_t)n;
}

/* 2. Curve from one finished full->empty session file. */
static void learn_curve(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return;
    /* pass 1: total "charge used" with the fitted currents (units cancel out) */
    char line[96];
    double used_total = 0;
    long prev_t = -1; char prev_s = 'o';
    int rest_points = 0;
    while (fgets(line, sizeof line, f)) {
        long t; int mv, mvr, rest; char s;
        if (sscanf(line, "%ld,%d,%d,%c,%d", &t, &mv, &mvr, &s, &rest) != 5) continue;
        if (prev_t >= 0) used_total += (t - prev_t) * (prev_s == 'o' ? s_m->ma_on : s_m->ma_off);
        prev_t = t; prev_s = s;
        rest_points += rest && mvr > 0;
    }
    if (used_total <= 0) { fclose(f); return; }
    const bool rest_only = rest_points >= 30;

    /* pass 2: state of charge per record, average voltage per 5 % bin */
    double sum[BATT_CURVE_POINTS] = {0};
    int cnt[BATT_CURVE_POINTS] = {0};
    rewind(f);
    double used = 0;
    prev_t = -1; prev_s = 'o';
    while (fgets(line, sizeof line, f)) {
        long t; int mv, mvr, rest; char s;
        if (sscanf(line, "%ld,%d,%d,%c,%d", &t, &mv, &mvr, &s, &rest) != 5) continue;
        if (prev_t >= 0) used += (t - prev_t) * (prev_s == 'o' ? s_m->ma_on : s_m->ma_off);
        prev_t = t; prev_s = s;
        int v = (rest && mvr > 0) ? mvr : mv;               /* mv is already sag-corrected */
        if (rest_only && !(rest && mvr > 0)) continue;
        double soc = 100.0 * (1.0 - used / used_total);
        int bin = (int)lround((100.0 - soc) / 5.0);
        if (bin < 0 || bin >= BATT_CURVE_POINTS) continue;
        sum[bin] += v;
        cnt[bin]++;
    }
    fclose(f);

    /* bins -> curve; fill gaps by interpolation, extend the ends */
    float sess[BATT_CURVE_POINTS];
    int known = 0, last = -1;
    for (int i = 0; i < BATT_CURVE_POINTS; i++) {
        if (!cnt[i]) continue;
        sess[i] = (float)(sum[i] / cnt[i]);
        if (last >= 0) for (int j = last + 1; j < i; j++)
            sess[j] = sess[last] + (sess[i] - sess[last]) * (j - last) / (float)(i - last);
        else for (int j = 0; j < i; j++) sess[j] = sess[i];
        last = i;
        known++;
    }
    if (known < 8) { ESP_LOGW(TAG, "too few points in %s for a curve (%d bins)", path, known); return; }
    for (int j = last + 1; j < BATT_CURVE_POINTS; j++) sess[j] = sess[last];
    make_non_increasing(sess, BATT_CURVE_POINTS);

    /* blend with the previous curve (or the generic one the first time) */
    float out[BATT_CURVE_POINTS];
    float wn = s_m->has_curve ? BLEND_NEW : 0.5f;
    for (int i = 0; i < BATT_CURVE_POINTS; i++) {
        float old = s_m->has_curve ? s_m->curve_mv[i] : (float)k_batt_curve_mv_at(100 - 5 * i);
        out[i] = (1 - wn) * old + wn * sess[i];
    }
    make_non_increasing(out, BATT_CURVE_POINTS);
    for (int i = 0; i < BATT_CURVE_POINTS; i++) s_m->curve_mv[i] = (uint16_t)lroundf(out[i]);
    s_m->has_curve = true;
}

/* ------------------------------------------------------------------ sessions ---- */
static void session_start(int64_t now, int first_mv)
{
    s_id++;
    s_active = true;
    s_start_us = now;
    s_last_rec_us = 0;
    s_t_on = s_t_off = 0;
    s_first_mv = first_mv;
    s_last_rest_mv = 0;
    snprintf(s_path, sizeof s_path, BATLOG_DIR "/s%04u.csv", (unsigned)(s_id % 10000));
    if (s_sd) {
        FILE *f = fopen(s_path, "w");
        if (f) { fprintf(f, "t_s,mv,mv_rest,screen,rest\n"); fclose(f); }
    }
    ESP_LOGI(TAG, "session %u started (first reading %d mV)", (unsigned)s_id, first_mv);
}

static void session_end(char why)            /* 'u' = back on USB, 'e' = empty (critical) */
{
    if (!s_active) return;
    s_active = false;
    bool full = s_first_mv >= FULL_START_MV;
    if (s_sd) {
        FILE *f = fopen(BATLOG_DIR "/sessions.csv", "a");
        if (f) {
            fprintf(f, "%u,%d,%c,%.0f,%.0f,%d,%d\n", (unsigned)s_id, full, why, s_t_on, s_t_off,
                    s_first_mv, s_last_rest_mv);
            fclose(f);
        }
    }
    ESP_LOGI(TAG, "session %u ended (%s, %s): %.1f h screen on, %.1f h off", (unsigned)s_id,
             why == 'e' ? "empty" : "USB", full ? "started full" : "partial", s_t_on / 3600, s_t_off / 3600);
    if (s_sd && why == 'e' && full) {
        learn_currents();
        learn_curve(s_path);
        ESP_LOGI(TAG, "learned: %.0f / %.0f mA, curve 100%%=%u mV 50%%=%u mV 0%%=%u mV (%u sessions)",
                 s_m->ma_on, s_m->ma_off, s_m->curve_mv[0], s_m->curve_mv[10], s_m->curve_mv[20], s_m->sessions);
    }
    model_save();                            /* also persists the session counter */
}

void batlearn_tick(int64_t now, const battery_t *b, bool screen_on, bool at_rest)
{
    if (!s_m || !b->valid) return;
    if (s_first_tick) {                       /* boot: on battery => a session starts now */
        s_first_tick = false;
        s_prev_usb = b->ext;
        if (!b->ext) session_start(now, b->mv);
        s_last_tick_us = now;
        return;
    }
    if (s_prev_usb && !b->ext) session_start(now, b->mv);
    if (!s_prev_usb && b->ext) session_end('u');
    s_prev_usb = b->ext;
    if (!s_active) { s_last_tick_us = now; return; }

    double dt = (now - s_last_tick_us) / 1e6;
    s_last_tick_us = now;
    if (screen_on) s_t_on += dt; else s_t_off += dt;
    if (at_rest && b->mv_rest) s_last_rest_mv = b->mv_rest;

    if (b->critical) { session_end('e'); return; }

    if (!s_sd || (s_last_rec_us && now - s_last_rec_us < RECORD_EVERY_S * 1000000LL)) return;
    s_last_rec_us = now;
    FILE *f = fopen(s_path, "a");             /* open/append/close: survives power loss */
    if (!f) return;
    fprintf(f, "%ld,%d,%d,%c,%d\n", (long)((now - s_start_us) / 1000000), b->mv,
            at_rest ? b->mv_rest : 0, screen_on ? 'o' : 'f', at_rest ? 1 : 0);
    fclose(f);
}
