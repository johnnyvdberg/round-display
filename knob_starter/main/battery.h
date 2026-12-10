/*
 * battery.h — state of charge from the battery voltage on GPIO1 (no fuel-gauge chip).
 *
 * The estimate itself is batt_est.h: a Kalman filter that learns this knob's real current draw
 * (screen on and off) and the cell's resistance from how the voltage actually moves, keeps the
 * relaxation after a charge apart from lost charge, and notices a charger without a USB host.
 * What it learns is kept in NVS. The shown % doesn't jitter and on battery only goes down.
 * With an SD card inserted, every discharge is also logged and the curve tunes itself (batlearn.h).
 */
#pragma once
#include <stdbool.h>
#include "esp_err.h"

typedef struct {
    bool valid;        /* at least one reading taken                          */
    int  mv;           /* latest reading, sag-corrected                       */
    int  mv_rest;      /* filtered rest voltage (0 until the first rest read) */
    int  soc;          /* 0..100 %, -1 before the first reading               */
    bool usb;          /* USB data link to a host detected (S3 side)          */
    bool ext;          /* external power: USB host, or a charger seen in the voltage */
    bool charging;     /* inferred                                            */
    bool low;          /* <= 10 %                                             */
    bool critical;     /* rest voltage < 3.40 V: shut things down             */
} battery_t;

esp_err_t battery_init(void);
/* Call often (e.g. every 100 ms); it rate-limits itself. `screen_asleep_ms`: how long the
 * display has been asleep (0 when on), used to decide whether a reading is a rest reading. */
void      battery_update(uint32_t screen_asleep_ms);
battery_t battery_get(void);
void      battery_print(void);    /* the estimate in detail (console "info") */
