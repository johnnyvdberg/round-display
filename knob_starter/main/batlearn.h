/*
 * batlearn.h — learn this knob's battery behaviour from its own discharges, fully on-device.
 *
 * Every time the knob runs on battery (no USB, no charger), a "session" is logged to the SD card:
 *   /sdcard/battlog/sNNNN.csv    one line per minute: t_s,mv,mv_rest,screen(o/f),rest(0/1)
 *   /sdcard/battlog/sessions.csv one summary line per finished session:
 *                                id,full_start,end(u=USB/e=empty),t_on_s,t_off_s,first_mv,last_rest_mv
 *   /sdcard/battlog/model.txt    the current learned model (human readable copy)
 *
 * When a session runs from full to empty (critical voltage), the knob learns:
 *   1. Average current with the screen on / off: least-squares fit over all such sessions
 *      (capacity = I_on*h_on + I_off*h_off per session), anchored to the configured estimates
 *      so one session can't produce silly numbers.
 *   2. The voltage -> % curve of this cell: state of charge along the discharge follows from
 *      the fitted currents; rest readings are binned per 5 %, made monotonic (pool-adjacent-
 *      violators) and blended with the previous curve so it improves gradually.
 * The model lives in NVS (works without the card) and is used by battery.c immediately.
 *
 * Limitation: with no current sensor, the cell's true capacity can't be measured. Currents are
 * learned relative to BOARD_BATT_MAH; percentages are unaffected by that.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "battery.h"

#define BATT_CURVE_POINTS 21                 /* 100 %, 95 %, ... 0 % */

typedef struct {
    float    ma_on, ma_off;                  /* average draw, screen on / off */
    uint16_t curve_mv[BATT_CURVE_POINTS];    /* rest mV at 100, 95, ... 0 % (non-increasing) */
    bool     has_curve;                      /* false: use battery_curve.h */
    uint16_t sessions;                       /* full->empty sessions learned from */
} batt_model_t;

/* Load the model (NVS, else defaults from board_config.h / battery_curve.h). */
void batlearn_init(batt_model_t *model);
/* Called by battery_update() on every update. */
void batlearn_tick(int64_t now_us, const battery_t *b, bool screen_on, bool at_rest);
/* The SD card is going away (USB drive mode): stop writing logs. Learning in NVS goes on. */
void batlearn_sd_detach(void);
