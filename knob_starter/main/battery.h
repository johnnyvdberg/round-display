/*
 * battery.h — state of charge from the battery voltage on GPIO1 (no fuel-gauge chip).
 *
 * Accuracy is limited by the hardware: a LiPo's voltage is nearly flat between ~20 and 80 %,
 * and load current pulls it down. This module gets as close as voltage allows:
 *   - trimmed-mean ADC readings with Espressif's factory calibration + BOARD_BATT_CAL
 *   - readings taken while the screen is asleep count as "rest" readings (trusted);
 *     readings under load are corrected for sag (I x R) and weighted much less
 *   - between readings the charge is tracked from a per-state current estimate and pulled
 *     towards the voltage-based value (hybrid)
 *   - "on USB" from the S3's USB link + rising rest voltage => charging; full when it levels
 *     off near 4.2 V
 * Expect a usable icon and a reliable low-battery warning, not phone-grade percentages.
 * Build the curve for your own cell with BOARD_BATT_LOG=1 + tools/batt-curve.mjs: unplug at
 * full charge (a log starts in flash), let it run flat, plug in and capture the printed log.
 */
#pragma once
#include <stdbool.h>
#include "esp_err.h"

typedef struct {
    bool valid;        /* at least one reading taken                          */
    int  mv;           /* latest reading, sag-corrected                       */
    int  mv_rest;      /* filtered rest voltage (0 until the first rest read) */
    int  soc;          /* 0..100 %                                            */
    bool usb;          /* USB data link to a host detected (S3 side)          */
    bool charging;     /* inferred                                            */
    bool low;          /* <= 10 %                                             */
    bool critical;     /* rest voltage < 3.40 V: shut things down             */
} battery_t;

esp_err_t battery_init(void);
/* Call often (e.g. every 100 ms); it rate-limits itself. `screen_asleep_ms`: how long the
 * display has been asleep (0 when on), used to decide whether a reading is a rest reading. */
void      battery_update(uint32_t screen_asleep_ms);
battery_t battery_get(void);
