/* battsim.c — the battery gauge (batt_est.c) against a simulated cell, next to the old estimate.
 *
 * The simulated cell is deliberately not what the firmware assumes: it draws less than the
 * configured currents, its capacity is lower, it rests below the generic curve near full,
 * charging leaves surface charge that takes half an hour to fade, and the ADC is noisy with
 * the odd glitch. Each scenario prints how far the shown % is from the truth, for the old
 * estimate (battery.c before the filter) and the gauge, and fails if the gauge is off.
 *
 * make -C tests/host sim   (also run by make test) */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "batt_est.h"
#include "battery_curve.h"

/* -------------------------------------------------------------------- the cell ---- */
/* per scenario: the cell and how it's used (the firmware assumes 800 mAh, 90 / 45 mA) */
static double TRUE_CAP_MAH = 720, TRUE_I_ON = 65, TRUE_I_OFF = 9, TRUE_TOP = -30, TRUE_WIGGLE = 8;
static double TRUE_R0 = 0.180, TRUE_R1 = 0.080, TRUE_TAU1 = 90;   /* ohm, ohm, s: per run */
#define TRUE_TAU_SURF 1800.0    /* surface charge after charging */
#define CHG_MA        400.0
#define SETTLE_GRACE_S 1200.0    /* the shown % may go up this long after a start or a charge */

static uint64_t s_rng = 88172645463325252ull;
static double urand(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return (s_rng >> 11) * (1.0 / 9007199254740992.0); }
static double gauss(void) { double u = urand() + 1e-12, v = urand(); return sqrt(-2 * log(u)) * cos(6.283185307 * v); }

static double generic_ocv(double z)          /* battery_curve.h, linear between points */
{
    const int n = sizeof k_batt_curve / sizeof k_batt_curve[0];
    double soc = z * 100;
    if (soc >= k_batt_curve[0].soc) return k_batt_curve[0].mv;
    for (int i = 1; i < n; i++)
        if (soc >= k_batt_curve[i].soc) {
            double f = (soc - k_batt_curve[i].soc) / (k_batt_curve[i - 1].soc - k_batt_curve[i].soc);
            return k_batt_curve[i].mv + f * (k_batt_curve[i - 1].mv - k_batt_curve[i].mv);
        }
    return k_batt_curve[n - 1].mv;
}

/* this cell: rests TRUE_TOP mV off the generic curve near full, and wiggles around it */
static double true_ocv(double z)
{
    double top = z > 0.6 ? (z - 0.6) / 0.4 : 0;
    return generic_ocv(z) + TRUE_TOP * top + TRUE_WIGGLE * sin(9 * z);
}

typedef struct {
    double z, v1, vs;                        /* charge, fast polarisation (mV), surface charge (mV) */
    bool plugged, charged;                   /* on a charger; the charger has stopped */
    double cv_t;                             /* when the charger went to constant voltage, -1 */
} cell_t;

static double cell_load(bool screen_on, double t) { return screen_on ? TRUE_I_ON + 10 * sin(t / 37) : TRUE_I_OFF; }

/* one second; returns the terminal voltage */
static double cell_step(cell_t *c, double t, bool screen_on)
{
    double i;                                /* discharge current, mA (negative: charging) */
    if (c->plugged && !c->charged) {
        /* CC at CHG_MA until the terminal reaches 4.2 V, then CV: 4.2 V held while the current
         * tapers (the difference to the cell's own voltage builds up as surface charge); the
         * charger stops below C/20 */
        i = -CHG_MA;
        if (c->cv_t < 0 && true_ocv(c->z) - TRUE_R0 * i - c->v1 + c->vs >= 4200) c->cv_t = t;
        if (c->cv_t >= 0) i = -CHG_MA * exp(-(t - c->cv_t) / 1500.0);
        if (-i < TRUE_CAP_MAH / 20) { c->charged = true; i = 0; }
    } else if (c->plugged) {
        i = 0;                               /* USB powers the knob */
    } else {
        i = cell_load(screen_on, t);
    }
    c->z -= i / (3600.0 * TRUE_CAP_MAH);
    if (c->z > 1) c->z = 1;
    if (c->z < 0) c->z = 0;
    double a = exp(-1 / TRUE_TAU1);
    c->v1 = a * c->v1 + TRUE_R1 * (1 - a) * i;
    if (!(c->plugged && !c->charged)) c->vs *= exp(-1 / TRUE_TAU_SURF);
    double v = true_ocv(c->z) - TRUE_R0 * i - c->v1 + c->vs;
    if (c->plugged && !c->charged && c->cv_t >= 0) { c->vs += 4200 - v; v = 4200; }
    return v;
}

static double adc(double v)
{
    double r = v + 3 * gauss();
    if (urand() < 0.005) r += urand() < 0.5 ? 50 : -50;    /* glitch */
    return round(r);
}

/* ------------------------------------------------------- the old estimate (battery.c) ---- */
typedef struct { double soc; int mv_rest; bool charging; int ref_mv; double ref_t, last_sample; bool first; } old_t;

static batt_est_cfg_t s_cfg;

static void old_step(old_t *o, double t, double dt, bool screen_on, double asleep_s, bool usb, double v)
{
    bool at_rest = asleep_s >= 5;
    double interval = at_rest ? 60 : 5;
    if (o->soc >= 0 && !usb) o->soc -= (screen_on ? 90.0 : 45.0) * dt / 3600 / 800 * 100;
    if (o->soc < 0 && !o->first) o->soc = 0;
    if (o->first == false && t - o->last_sample < interval) return;
    o->last_sample = t;
    int mv = (int)adc(v);
    if (!at_rest && !usb) mv += 90 * 150 / 1000;
    if (at_rest) {
        o->mv_rest = o->mv_rest ? (o->mv_rest * 7 + mv * 3) / 10 : mv;
        if (!o->ref_t || t - o->ref_t > 300) {
            o->charging = usb && o->ref_t && o->mv_rest - o->ref_mv >= 15;
            o->ref_mv = o->mv_rest;
            o->ref_t = t;
        }
    }
    if (!usb) o->charging = false;
    int soc_v = (int)(100 * batt_est_z_from_mv(&s_cfg, at_rest ? o->mv_rest : mv));
    if (o->first) { o->soc = soc_v; o->first = false; }
    else if (usb) { if (!o->charging && o->mv_rest >= 4150) o->soc = 100; }
    else o->soc += interval / (at_rest ? 120.0 : 1800.0) * (soc_v - o->soc);
}

/* ------------------------------------------------------------------- scenarios ---- */
typedef struct {
    const char *name;
    double cap, i_on, i_off, top, wiggle;    /* the cell */
    double start_z;
    bool start_charged;                      /* starts plugged into USB, charging */
    double unplug_h;                         /* ... unplugged then, -1: 10 min after full */
    double hours;
    int  pattern;                            /* 0: screen on the first 30 min, then a day's use */
    double wall_at_h, wall_for_h;            /* a charger without USB data, -1: none */
} scenario_t;

static bool screen_at(int pattern, double t)
{
    double h = fmod(t / 3600, 24);
    if (pattern == 0 && t < 1800) return true;
    if (h < 7) return false;                 /* night */
    if (pattern == 2) return fmod(t, 3600) < 60;    /* a light user: a minute an hour */
    if (pattern == 3) return fmod(t, 900) < 300;    /* a heavy user: 5 minutes every quarter */
    return fmod(t, 900) < 60;                /* a minute every quarter of an hour */
}

typedef struct { double max_err, rms, err30, rises; int shown30, true30; double i_on, i_off; } result_t;

static void run(const scenario_t *s, result_t *r_old, result_t *r_new, bool verbose)
{
    cell_t c = { .z = s->start_z, .cv_t = -1 };
    batt_gauge_t g;
    batt_gauge_init(&g, &s_cfg, 90, 45, 40);
    old_t o = { .soc = -1, .first = true };
    double t = 0, plug_until = -1, last_sample = -1e9, asleep_since = -1, unplug_t = 0, settle_t = 0;
    bool usb = false;
    if (s->start_charged) { c.plugged = usb = true; }
    double se_old = 0, se_new = 0;
    int n = 0, prev_new = -1, prev_old = -1;
    memset(r_old, 0, sizeof *r_old);
    memset(r_new, 0, sizeof *r_new);
    double end = s->hours * 3600;
    for (; t < end; t += 1) {
        bool on = screen_at(s->pattern, t - unplug_t);
        if (c.plugged && c.charged && usb && plug_until < 0) plug_until = t + 600;   /* 10 min more */
        if (usb && s->unplug_h >= 0 && plug_until < 0) plug_until = s->unplug_h * 3600;
        if (plug_until > 0 && t >= plug_until) { c.plugged = usb = false; plug_until = -1; unplug_t = settle_t = t; }
        if (s->wall_at_h >= 0 && fabs(t - s->wall_at_h * 3600) < 0.5) { c.plugged = true; c.charged = false; c.cv_t = -1; }
        if (s->wall_at_h >= 0 && fabs(t - (s->wall_at_h + s->wall_for_h) * 3600) < 0.5) { c.plugged = false; settle_t = t; }
        double v = cell_step(&c, t, on);
        if (on) asleep_since = -1; else if (asleep_since < 0) asleep_since = t;
        double asleep = asleep_since < 0 ? 0 : t - asleep_since;
        bool at_rest = asleep >= 5;

        double interval = at_rest ? 60 : 5;
        double mv = -1;
        if (t - last_sample >= interval) { mv = adc(v); last_sample = t; }
        batt_gauge_step(&g, (float)t, on, at_rest, usb, (float)mv);
        old_step(&o, t, 1, on, asleep, usb, v);


        if (c.plugged || g.shown < 0) continue;
        double truth = c.z * 100;
        int shown_old = (int)lround(o.soc);
        if (shown_old > 100) shown_old = 100;
        double e_old = shown_old - truth, e_new = g.shown - truth;
        if (fabs(e_old) > r_old->max_err) r_old->max_err = fabs(e_old);
        if (fabs(e_new) > r_new->max_err) r_new->max_err = fabs(e_new);
        se_old += e_old * e_old; se_new += e_new * e_new; n++;
        if (prev_new >= 0 && g.shown > prev_new && t - settle_t > SETTLE_GRACE_S) r_new->rises++;
        if (prev_old >= 0 && shown_old > prev_old && t - settle_t > SETTLE_GRACE_S) r_old->rises++;
        prev_new = g.shown; prev_old = shown_old;
        if (fabs(t - settle_t - 1800) < 0.5) {
            r_old->shown30 = shown_old; r_new->shown30 = g.shown;
            r_old->true30 = r_new->true30 = (int)lround(truth);
        }
        if (verbose && (fmod(t, 1800) < 0.5 || (t - settle_t < 5400 && fmod(t, 300) < 0.5)))
            printf("    %5.1f h  true %5.1f  old %3d  new %3d  (+-%.1f)  R0 %.0f  I %.0f/%.1f mA  vp %.0f  b %.0f  v %.0f\n", t / 3600,
                   truth, shown_old, g.shown, 100 * batt_est_soc_sd(&g.ekf), g.ekf.x[BE_R0], g.ekf.x[BE_ION], g.ekf.x[BE_IOFF], g.ekf.x[BE_VP], g.ekf.x[BE_B], v);
        if (c.z <= 0.02) break;
    }
    r_old->rms = n ? sqrt(se_old / n) : 0;
    r_new->rms = n ? sqrt(se_new / n) : 0;
    r_new->i_on = g.ekf.x[BE_ION];
    r_new->i_off = g.ekf.x[BE_IOFF];
}

/* ------------------------------------------------------------------------ main ---- */
int main(int argc, char **argv)
{
    bool verbose = argc > 1;
    (void)argv;
    for (int i = 0; i < BATT_EST_OCV_POINTS; i++) s_cfg.ocv_mv[i] = (float)k_batt_curve_mv_at(100 - 5 * i);
    s_cfg.cap_mah = 800;
    s_cfg.r0_mohm = 150;
    s_cfg.r1_mohm = 80;
    s_cfg.tau_s = 90;
    s_cfg.curve_sd_mv = 10;
    s_cfg.curve_len = 0.15f;

    const scenario_t sc[] = {
        /* worn cell (720 mAh) drawing less than the guess, resting 30 mV under the curve */
        { "full charge, 30 min screen on, then a day's use", 720, 65, 9, -30, 8, 0.30, true, -1, 60, 0, -1, 0 },
        { "start at 60 % (reboot)",                           720, 65, 9, -30, 8, 0.60, false, -1, 60, 1, -1, 0 },
        { "wall charger (no USB data) at 4 h for 1 h",        720, 65, 9, -30, 8, 0.70, false, -1, 60, 1, 4, 1 },
        /* new cell drawing more than the guess, resting above the curve */
        { "heavy use, new cell above the curve",              800, 130, 30, 15, -10, 0.30, true, -1, 60, 3, -1, 0 },
        /* starting on a charger: on USB, unplugged half way; on a wall charger, nearly full */
        { "boots on USB at 30 %, unplugged at 50 min",        720, 65, 9, -30, 8, 0.30, true, 0.83, 60, 1, -1, 0 },
        { "boots on a wall charger at 80 %, off after 40 min", 720, 65, 9, -30, 8, 0.80, false, -1, 60, 1, 0, 0.67 },
        { "light use, start at 85 %",                         800, 70, 6, 0, 12, 0.85, false, -1, 120, 2, -1, 0 },
    };
    /* the cell's resistance and relaxation, which the firmware only guesses (150 mOhm, 80 / 90 s) */
    const struct { double r0, r1, tau; } res[] = { { 0.180, 0.080, 90 }, { 0.250, 0.120, 40 }, { 0.120, 0.050, 200 } };
    int failed = 0;
    for (size_t k = 0; k < sizeof res / sizeof res[0]; k++) {
    TRUE_R0 = res[k].r0; TRUE_R1 = res[k].r1; TRUE_TAU1 = res[k].tau;
    printf("--- cell resistance %.0f + %.0f mOhm, relaxing in %.0f s\n", res[k].r0 * 1000, res[k].r1 * 1000, res[k].tau);
    for (size_t i = 0; i < sizeof sc / sizeof sc[0]; i++) {
        result_t ro, rn;
        printf("%s\n", sc[i].name);
        TRUE_CAP_MAH = sc[i].cap; TRUE_I_ON = sc[i].i_on; TRUE_I_OFF = sc[i].i_off;
        TRUE_TOP = sc[i].top; TRUE_WIGGLE = sc[i].wiggle;
        s_rng = 88172645463325252ull;
        run(&sc[i], &ro, &rn, verbose);
        printf("  old:   max error %4.1f %%  rms %4.1f %%  rises %3.0f  at 30 min %3d %% (true %d %%)\n",
               ro.max_err, ro.rms, ro.rises, ro.shown30, ro.true30);
        printf("  gauge: max error %4.1f %%  rms %4.1f %%  rises %3.0f  at 30 min %3d %% (true %d %%)  "
               "currents %.0f / %.1f mA (true %.0f / %.0f, x%.2f capacity)\n",
               rn.max_err, rn.rms, rn.rises, rn.shown30, rn.true30, rn.i_on, rn.i_off,
               TRUE_I_ON, TRUE_I_OFF, 800 / TRUE_CAP_MAH);
        /* never up on battery, a worst case under 6 % and under the old one's; rms may be a
         * little worse than the old estimate's, whose jumping both ways averages out */
        bool ok = rn.max_err <= 6 && rn.rms <= 3 && rn.rises == 0 && rn.max_err < ro.max_err &&
                  rn.rms <= ro.rms + 0.5;
        if (!ok) { failed++; printf("  FAIL\n"); }
    }
    }
    printf("%s\n", failed ? "battsim: FAILED" : "battsim: ok");
    return failed != 0;
}
