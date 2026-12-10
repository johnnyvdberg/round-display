#include "batt_est.h"
#include <math.h>
#include <string.h>

/* Process noise, per second: how fast each state may drift away from the model. */
#define Q_Z     (0.002f * 0.002f / 3600.0f)   /* charge: 0.2 % per sqrt(h) beyond the model */
#define Q_VP    (2.0f * 2.0f / 3600.0f)       /* polarisation: 2 mV per sqrt(h) */
#define Q_I     (2.0f * 2.0f / 3600.0f)       /* currents: 2 mA per sqrt(h) (habits, brightness) */
#define Q_R0    (5.0f * 5.0f / 3600.0f)       /* resistance: 5 mOhm per sqrt(h) (temperature, age) */
#define I_MIN   0.5f
#define I_MAX   1000.0f

float batt_est_ocv(const batt_est_cfg_t *c, float z, float *slope)
{
    const float step = 1.0f / (BATT_EST_OCV_POINTS - 1);
    float pos = (1.0f - z) / step;            /* 0 at 100 %, 20 at 0 % */
    int i = (int)floorf(pos);
    if (i < 0) i = 0;
    if (i > BATT_EST_OCV_POINTS - 2) i = BATT_EST_OCV_POINTS - 2;
    float f = pos - i;
    float hi = c->ocv_mv[i], lo = c->ocv_mv[i + 1];
    float s = (hi - lo) / step;
    if (s < 50.0f) s = 50.0f;                 /* >= 0.5 mV per %: keeps a flat stretch observable */
    if (slope) *slope = s;
    return hi + (lo - hi) * f;                /* extrapolates linearly past the ends */
}

float batt_est_z_from_mv(const batt_est_cfg_t *c, float mv)
{
    const float step = 1.0f / (BATT_EST_OCV_POINTS - 1);
    if (mv >= c->ocv_mv[0]) return 1.0f;
    for (int i = 1; i < BATT_EST_OCV_POINTS; i++) {
        if (mv >= c->ocv_mv[i]) {
            float dv = c->ocv_mv[i - 1] - c->ocv_mv[i];
            float f = dv > 0 ? (mv - c->ocv_mv[i]) / dv : 0;
            return 1.0f - step * i + step * f;
        }
    }
    return 0.0f;
}

void batt_est_init(batt_est_t *e, const batt_est_cfg_t *c, float i_on, float i_off, float i_sd)
{
    memset(e, 0, sizeof *e);
    e->c = *c;
    e->x[BE_Z] = 0.5f;
    e->P[BE_Z][BE_Z] = 0.5f * 0.5f;
    e->P[BE_VP][BE_VP] = 20.0f * 20.0f;
    e->P[BE_B][BE_B] = c->curve_sd_mv * c->curve_sd_mv;
    e->x[BE_R0] = c->r0_mohm;
    e->P[BE_R0][BE_R0] = (0.5f * c->r0_mohm) * (0.5f * c->r0_mohm);
    batt_est_set_currents(e, i_on, i_off, i_sd);
}

static void decouple(batt_est_t *e, int k)
{
    for (int j = 0; j < BE_N; j++) if (j != k) e->P[k][j] = e->P[j][k] = 0;
}

void batt_est_set_soc(batt_est_t *e, float z, float z_sd, float vp_mv, float vp_sd)
{
    e->x[BE_Z] = z;
    e->x[BE_VP] = vp_mv;
    decouple(e, BE_Z);
    decouple(e, BE_VP);
    e->P[BE_Z][BE_Z] = z_sd * z_sd;
    e->P[BE_VP][BE_VP] = vp_sd * vp_sd;
}

void batt_est_set_currents(batt_est_t *e, float i_on, float i_off, float i_sd)
{
    e->x[BE_ION] = i_on;
    e->x[BE_IOFF] = i_off;
    decouple(e, BE_ION);
    decouple(e, BE_IOFF);
    e->P[BE_ION][BE_ION] = i_sd * i_sd;
    float rel = i_off / (i_on > 1 ? i_on : 1);   /* as unsure of i_off, relatively, as of i_on */
    e->P[BE_IOFF][BE_IOFF] = i_sd * i_sd * rel * rel;
    if (e->P[BE_IOFF][BE_IOFF] < 4.0f) e->P[BE_IOFF][BE_IOFF] = 4.0f;
}

void batt_est_predict(batt_est_t *e, float dt_s, bool screen_on)
{
    if (dt_s <= 0) return;
    const int k = screen_on ? BE_ION : BE_IOFF;
    const float I = e->x[k];
    const float dz_di = -dt_s / (3600.0f * e->c.cap_mah);
    const float a = expf(-dt_s / e->c.tau_s);
    const float dvp_di = e->c.r1_mohm * (1.0f - a) / 1000.0f;
    const float r = expf(-fabsf(dz_di * I) / e->c.curve_len);

    e->x[BE_Z] += dz_di * I;
    e->x[BE_VP] = a * e->x[BE_VP] + dvp_di * I;
    e->x[BE_B] *= r;

    /* P = F P F' + Q, with F = identity except F[z][k] = dz_di, F[vp][vp] = a, F[vp][k] = dvp_di */
    float F[BE_N][BE_N] = {{0}};
    for (int i = 0; i < BE_N; i++) F[i][i] = 1.0f;
    F[BE_Z][k] = dz_di;
    F[BE_VP][BE_VP] = a;
    F[BE_VP][k] = dvp_di;
    F[BE_B][BE_B] = r;
    float FP[BE_N][BE_N], P[BE_N][BE_N];
    for (int i = 0; i < BE_N; i++)
        for (int j = 0; j < BE_N; j++) {
            float s = 0;
            for (int m = 0; m < BE_N; m++) s += F[i][m] * e->P[m][j];
            FP[i][j] = s;
        }
    for (int i = 0; i < BE_N; i++)
        for (int j = 0; j < BE_N; j++) {
            float s = 0;
            for (int m = 0; m < BE_N; m++) s += FP[i][m] * F[j][m];
            P[i][j] = s;
        }
    P[BE_Z][BE_Z] += Q_Z * dt_s;
    P[BE_VP][BE_VP] += Q_VP * dt_s;
    P[BE_ION][BE_ION] += Q_I * dt_s;
    P[BE_IOFF][BE_IOFF] += Q_I * dt_s * 0.25f;
    P[BE_R0][BE_R0] += Q_R0 * dt_s;
    P[BE_B][BE_B] += e->c.curve_sd_mv * e->c.curve_sd_mv * (1.0f - r * r);   /* stationary spread */
    memcpy(e->P, P, sizeof P);
}

bool batt_est_update(batt_est_t *e, float mv, bool screen_on, float sd_mv, float gate)
{
    const int k = screen_on ? BE_ION : BE_IOFF;
    float slope;
    float pred = batt_est_ocv(&e->c, e->x[BE_Z], &slope) + e->x[BE_B]
               - e->x[BE_R0] * e->x[k] / 1000.0f - e->x[BE_VP];
    float H[BE_N] = {0};
    H[BE_Z] = slope;
    H[BE_VP] = -1.0f;
    H[BE_B] = 1.0f;
    H[k] = -e->x[BE_R0] / 1000.0f;
    H[BE_R0] = -e->x[k] / 1000.0f;

    float PH[BE_N], S = sd_mv * sd_mv;
    for (int i = 0; i < BE_N; i++) {
        float s = 0;
        for (int j = 0; j < BE_N; j++) s += e->P[i][j] * H[j];
        PH[i] = s;
        S += H[i] * s;
    }
    float y = mv - pred;
    e->innov_mv = y;
    e->sigma_mv = sqrtf(S);
    if (gate > 0 && y * y > gate * gate * S) return false;

    float K[BE_N];
    for (int i = 0; i < BE_N; i++) K[i] = PH[i] / S;
    for (int i = 0; i < BE_N; i++) e->x[i] += K[i] * y;
    /* P -= K (H P) = K PH': symmetric by construction */
    for (int i = 0; i < BE_N; i++)
        for (int j = 0; j < BE_N; j++) e->P[i][j] -= K[i] * PH[j];

    if (e->x[BE_Z] < 0) e->x[BE_Z] = 0;
    if (e->x[BE_Z] > 1.05f) e->x[BE_Z] = 1.05f;
    for (int i = BE_ION; i <= BE_IOFF; i++) {
        if (e->x[i] < I_MIN) e->x[i] = I_MIN;
        if (e->x[i] > I_MAX) e->x[i] = I_MAX;
    }
    if (e->x[BE_R0] < 20) e->x[BE_R0] = 20;
    if (e->x[BE_R0] > 1000) e->x[BE_R0] = 1000;
    return true;
}

/* ------------------------------------------------------------------------- gauge ---- */
#define SD_ON_MV        15.0f      /* reading noise + curve error, screen on (load spikes) */
#define SD_OFF_MV       8.0f       /* ... screen off */
#define GATE            5.0f       /* sigmas: beyond this a reading isn't used */
#define SWITCH_MV       25.0f      /* right after the screen switches the cell is still relaxing, */
#define SWITCH_S        150.0f     /* which the model only roughly follows: trust such readings less */
#define CHG_ENTER_MV    40.0f      /* this far above the prediction, CHG_ENTER_N times in a row */
#define CHG_ENTER_N     3          /* ... over at least CHG_ENTER_S: a charger, not a glitch */
#define CHG_ENTER_S     60.0f
#define CHG_SHORT_S     300.0f     /* a "charge" over sooner than this changed nothing */
#define CHG_EXIT_MV     35.0f      /* this far below the charge's highest reading: unplugged */
#define CHG_MA          350.0f     /* a typical charge current: charging, the cell reads about
                                      this times its resistance above rest */
#define FULL_MV         4150.0f    /* charging, at or above this and no longer rising: full */
#define FULL_FLAT_MV    5.0f       /* ... "no longer rising": less than this in FULL_FLAT_S */
#define FULL_FLAT_S     300.0f
#define SETTLE_S        1200.0f    /* after a start or a partial charge the % may still go up */
#define SHOWN_STEP_S    30.0f      /* the shown % moves by at most 1 per this */

void batt_gauge_init(batt_gauge_t *g, const batt_est_cfg_t *c, float i_on, float i_off, float i_sd)
{
    memset(g, 0, sizeof *g);
    batt_est_init(&g->ekf, c, i_on, i_off, i_sd);
    g->shown = -1;
}

static void charge_start(batt_gauge_t *g, double t, float mv, bool usb)
{
    g->ext = g->charging = true;
    g->ext_usb = usb;
    g->full = false;
    g->chg_max_mv = g->chg_ref_mv = mv;
    g->chg_ref_t = g->chg_t0 = t;
    g->chg_z = g->ekf.x[BE_Z];
    g->chg_seen = 0;
}

static void charge_end(batt_gauge_t *g, double t)
{
    g->ext = g->ext_usb = g->charging = false;
    g->rest_mv = 0;                            /* the charger's voltage isn't the cell's rest */
    if (!g->full && t - g->chg_t0 < CHG_SHORT_S) return;     /* nothing charged: carry on */
    if (g->full) {
        batt_est_set_soc(&g->ekf, 1.0f, 0.01f, 0, 30.0f);     /* vp: from the next reading */
    } else {
        batt_est_set_soc(&g->ekf, g->chg_z, 0.10f, 0, 30.0f);
        g->settle_until = t + SETTLE_S;
    }
    g->after_charge = true;
}

static float charge_offset_mv(const batt_est_t *e)
{
    return CHG_MA * (e->x[BE_R0] + e->c.r1_mohm) / 1000.0f;
}

static int clamp_pct(float z)
{
    int p = (int)lroundf(z * 100.0f);
    return p < 0 ? 0 : p > 100 ? 100 : p;
}

/* The shown %: no jitter, and on battery it only goes down (except while still settling). */
static void show(batt_gauge_t *g, double t, float z)
{
    int target = clamp_pct(z);
    if (g->full && g->ext) target = 100;
    if (g->shown < 0) { g->shown = target; g->last_shown_t = t; return; }
    if (t - g->last_shown_t < SHOWN_STEP_S) return;
    bool may_rise = g->ext || t < g->settle_until;
    float zf = z * 100.0f;
    if (zf < g->shown - 0.6f) g->shown--;
    else if (may_rise && (zf > g->shown + 0.6f || target == 100) && g->shown < target) g->shown++;
    else return;
    g->last_shown_t = t;
}

void batt_gauge_step(batt_gauge_t *g, double t, bool screen_on, bool at_rest, bool usb, float mv)
{
    float dt = g->started ? (float)(t - g->last_t) : 0;
    g->last_t = t;
    batt_est_t *e = &g->ekf;

    if (screen_on != g->was_on || !g->started) { g->was_on = screen_on; g->switch_t = t; }
    batt_est_predict(e, dt, screen_on);        /* also while charging: a real charge resets it,
                                                  a false alarm then loses nothing */

    if (!g->started) {                         /* first reading: the curve */
        if (mv <= 0) return;                   /* nothing to go on yet: nothing shown */
        g->started = true;
        g->settle_until = t + SETTLE_S;
        float i = e->x[screen_on ? BE_ION : BE_IOFF];
        if (usb) {                             /* charging: the voltage reads high */
            batt_est_set_soc(e, batt_est_z_from_mv(&e->c, mv - charge_offset_mv(e)), 0.15f, 0, 20.0f);
        } else {                               /* with the sag put back */
            float z = batt_est_z_from_mv(&e->c, mv + e->x[BE_R0] * i / 1000.0f);
            /* near the top it may also be a charger without USB data: then the next minutes
             * show it (and a rising voltage starts a charge); until then trust it less */
            bool high = mv >= FULL_MV - 50.0f;
            batt_est_set_soc(e, z, high ? 0.25f : 0.10f, 0, high ? 60.0f : 20.0f);
            show(g, t, z);
            g->prev_mv = mv;
            return;
        }
    }

    /* the USB link is the best evidence there is, both ways */
    if (usb && !g->ext) charge_start(g, t, mv > 0 ? mv : 0, true);
    if (!usb && g->ext_usb) charge_end(g, t);

    if (mv <= 0) { show(g, t, g->ext ? g->chg_z : e->x[BE_Z]); return; }
    if (at_rest && !g->ext) g->rest_mv = g->rest_mv ? g->rest_mv * 0.7f + mv * 0.3f : mv;

    float prev = g->prev_mv;
    g->prev_mv = mv;
    if (g->ext) {                              /* charging: the filter waits */
        float steady = prev > 0 && prev < mv ? prev : mv;   /* one glitch can't set the peak */
        if (steady > g->chg_max_mv) g->chg_max_mv = steady;
        float zc = batt_est_z_from_mv(&e->c, mv - charge_offset_mv(e));
        if (zc > g->chg_z) g->chg_z = zc;
        if (t - g->chg_ref_t >= FULL_FLAT_S) {
            if (mv >= FULL_MV && mv - g->chg_ref_mv < FULL_FLAT_MV) g->full = true;
            g->chg_ref_mv = mv;
            g->chg_ref_t = t;
        }
        if (g->full) g->chg_z = 1.0f;
        g->charging = !g->full;
        if (!g->ext_usb && mv < g->chg_max_mv - CHG_EXIT_MV) charge_end(g, t);
        else { show(g, t, g->chg_z); return; }
    }

    if (g->after_charge) {                     /* what the curve doesn't explain yet is vp */
        g->after_charge = false;
        float i = e->x[screen_on ? BE_ION : BE_IOFF];
        e->x[BE_VP] = batt_est_ocv(&e->c, e->x[BE_Z], NULL) + e->x[BE_B] - e->x[BE_R0] * i / 1000.0f - mv;
    }

    float sd = screen_on ? SD_ON_MV : SD_OFF_MV;
    float fresh = SWITCH_MV * expf(-(float)(t - g->switch_t) / SWITCH_S);
    bool used = batt_est_update(e, mv, screen_on, sqrtf(sd * sd + fresh * fresh), GATE);
    if (!used && e->innov_mv > CHG_ENTER_MV) {
        if (++g->chg_seen == 1) g->chg_first_t = t;
        if (g->chg_seen >= CHG_ENTER_N && t - g->chg_first_t >= CHG_ENTER_S) charge_start(g, t, mv, false);
    } else {
        g->chg_seen = 0;
    }
    show(g, t, g->ext ? g->chg_z : e->x[BE_Z]);
}
