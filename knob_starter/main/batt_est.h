/*
 * batt_est.h — state of charge from the battery voltage alone: a small extended Kalman filter.
 *
 * Why a filter: the board has no current sensor and no fuel gauge, only the cell's voltage. The
 * old estimate subtracted a *guessed* current between readings and treated the voltage right
 * after charging as the resting voltage, so the shown % fell by whatever those guesses were off.
 * Here neither is assumed:
 *
 *   state  z      state of charge, 0..1
 *          vp     polarisation, mV: the part of the voltage that relaxes with time (surface
 *                 charge after charging, the slow sag under load). terminal = ocv(z) - R0*I - vp
 *          i_on   average draw with the screen on, mA   } estimated from how the voltage
 *          i_off  average draw with the screen off, mA  } actually falls, kept in NVS
 *          b      curve offset, mV: how far this cell rests from the curve around the present
 *                 charge. A generic curve is easily 20-30 mV off near full, which a voltage-only
 *                 estimate reads as 4-5 % gone. A finished charge pins z at 100 %, so the gap it
 *                 sees then is curve, not charge; it fades as the charge moves on.
 *          r0     series resistance, mOhm: the voltage step when the screen switches shows it
 *
 *   model  z  -= I dt / capacity                       (I = i_on or i_off, by screen state)
 *          vp  = a vp + R1 (1 - a) I,  a = exp(-dt/tau)
 *          b   = r b,  r = exp(-|dz| / curve_len)       (plus noise that keeps its spread)
 *          mV  = ocv(z) + b - r0 I - vp  + noise
 *
 * Each reading corrects all four in proportion to how sure the filter is of each: a voltage
 * that falls faster than the model predicts raises the current estimate instead of only
 * knocking the % down, and after a charge the excess voltage goes into vp (which decays) rather
 * than into z. Readings far outside the model (a charger, a glitch) are rejected and reported,
 * which is how battery.c notices a charger that isn't a USB host.
 *
 * Plain C, no ESP-IDF: tests/host runs it against a simulated cell (make -C tests/host).
 */
#pragma once
#include <stdbool.h>

#define BATT_EST_OCV_POINTS 21                /* rest mV at 100, 95, ... 0 % */

typedef struct {
    float cap_mah;
    float r0_mohm;                            /* instant sag per mA: the starting value; the
                                                 filter refines it from the steps in voltage
                                                 when the screen turns on or off */
    float r1_mohm, tau_s;                     /* polarisation: size and time constant */
    float ocv_mv[BATT_EST_OCV_POINTS];        /* non-increasing */
    float curve_sd_mv;                        /* how far the cell may be from that curve */
    float curve_len;                          /* ... over what stretch of charge (0..1) that holds */
} batt_est_cfg_t;

enum { BE_Z, BE_VP, BE_ION, BE_IOFF, BE_B, BE_R0, BE_N };

typedef struct {
    batt_est_cfg_t c;
    float x[BE_N];
    float P[BE_N][BE_N];
    float innov_mv, sigma_mv;                 /* the last reading: measured - predicted, and the
                                                 expected spread of that difference */
} batt_est_t;

/* Start knowing nothing about the charge; currents from a prior (configured or learned). */
void  batt_est_init(batt_est_t *e, const batt_est_cfg_t *c, float i_on, float i_off, float i_sd);
/* Put the charge where it is known to be (after a charge, or from a first reading). */
void  batt_est_set_soc(batt_est_t *e, float z, float z_sd, float vp_mv, float vp_sd);
/* Replace the current estimates (e.g. a full-discharge fit from batlearn). */
void  batt_est_set_currents(batt_est_t *e, float i_on, float i_off, float i_sd);
/* Time passes with the screen on or off. */
void  batt_est_predict(batt_est_t *e, float dt_s, bool screen_on);
/* A reading. sd_mv: its noise (ADC + how well the curve fits). Returns false when the reading
 * was more than `gate` sigmas off the prediction and was not used (innov_mv says which way). */
bool  batt_est_update(batt_est_t *e, float mv, bool screen_on, float sd_mv, float gate);

float batt_est_ocv(const batt_est_cfg_t *c, float z, float *slope);   /* mV, mV per unit z */
float batt_est_z_from_mv(const batt_est_cfg_t *c, float rest_mv);     /* the curve, inverted */
static inline float batt_est_soc_sd(const batt_est_t *e) { return e->P[BE_Z][BE_Z] > 0 ? __builtin_sqrtf(e->P[BE_Z][BE_Z]) : 0; }

/* ------------------------------------------------------------------------- gauge ----
 * The filter plus everything around it, still without hardware: charger detection, what a
 * finished charge means, and the number shown. battery.c feeds it readings and reads it out. */
typedef struct {
    batt_est_t ekf;
    bool   started;                /* a first reading was taken */
    bool   ext;                    /* external power: a USB host, or a charger seen in the voltage */
    bool   ext_usb;                /* ... known from the USB link */
    bool   charging, full;         /* full: the last charge reached the top */
    int    chg_seen;               /* readings in a row well above what discharge explains */
    float  chg_max_mv, chg_ref_mv, chg_z;
    double chg_ref_t, chg_t0, chg_first_t;
    float  prev_mv;                /* the reading before, to see past a single glitch */
    bool   was_on;                 /* the screen at the last step */
    double switch_t;               /* when the screen last switched on or off */
    bool   after_charge;           /* the first reading after a charge sets vp */
    double settle_until;           /* until then the shown % may also go up */
    double last_t, last_shown_t;
    int    shown;                  /* %, -1 before the first reading */
    float  rest_mv;                /* filtered screen-off voltage, 0 = none yet */
} batt_gauge_t;

void batt_gauge_init(batt_gauge_t *g, const batt_est_cfg_t *c, float i_on, float i_off, float i_sd);
/* t_s: monotonic seconds. mv < 0: no reading this time, only time passes. at_rest: the screen
 * has been off for a while (a cleaner reading). */
void batt_gauge_step(batt_gauge_t *g, double t_s, bool screen_on, bool at_rest, bool usb, float mv);
