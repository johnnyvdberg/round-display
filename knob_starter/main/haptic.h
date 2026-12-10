/*
 * haptic.h — DRV2605(L) driver for the knob's vibration motor.
 *
 * How the hardware works (from the schematic + vendor demos):
 *   - DRV2605 on the shared I2C bus at 0x5A. TRIG/IN pin is tied to GND, so effects are
 *     started by writing GO=1 over I2C ("internal trigger" mode). There is no GPIO trigger.
 *   - The motor is driven as an ERM in open-loop mode. That is what both vendor demos
 *     configure (SensorLib initImpl). rev_probe's feel test tells you whether it works.
 *   - The chip has a ROM of 123 effects in 5 ERM libraries (1-5) plus 1 LRA library (6).
 *     Effects are queued in 8 sequence slots (WAVESEQ1..8); slot value 0 ends the sequence.
 *   - Writing GO while an effect plays restarts it. This driver therefore coalesces: only
 *     the newest request survives, and a new effect starts at most every
 *     HAPTIC_MIN_GAP_MS. That keeps fast knob spins from turning into a continuous buzz.
 *   - After HAPTIC_IDLE_STANDBY_MS without requests the chip enters standby (~4 uA).
 *
 * Thread model: haptic_play() only posts to a queue. It is safe to call from any task,
 * including the esp_timer task and LVGL callbacks. All I2C traffic happens in one task.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

/* Named effects from the DRV2605 ROM (datasheet table "Waveform Library Effects List"). */
typedef enum {
    HAPTIC_STRONG_CLICK      = 1,    /* an action was sent */
    HAPTIC_STRONG_CLICK_60   = 2,    /* the menu's long press */
    HAPTIC_SHARP_CLICK       = 4,    /* a landmark on the dial */
    HAPTIC_SOFT_BUMP         = 7,    /* focus moved */
    HAPTIC_SOFT_BUMP_60      = 8,    /* turning further into an end */
    HAPTIC_DOUBLE_CLICK      = 10,
    HAPTIC_SHARP_TICK        = 24,   /* default detent */
    HAPTIC_SHARP_TICK_80     = 25,   /* medium-speed turns */
    HAPTIC_SHARP_TICK_60     = 26,   /* fast spins, browsing, waking up */
    HAPTIC_SHORT_DOUBLE      = 27,   /* default end-stop */
    HAPTIC_BUZZ              = 47,
} haptic_effect_t;

#define HAPTIC_DEFAULT_LIBRARY   1      /* ERM library A, as in the Arduino demo */
#define HAPTIC_MIN_GAP_MS        18
#define HAPTIC_IDLE_STANDBY_MS   3000

esp_err_t haptic_init(i2c_master_bus_handle_t bus);
bool      haptic_ready(void);
void      haptic_play(haptic_effect_t effect);          /* coalescing, non-blocking */
void      haptic_set_enabled(bool on);
bool      haptic_enabled(void);
void      haptic_set_library(uint8_t lib);              /* 1..5 (ERM libraries A-E) */
/* Screen off/on: with BOARD_HAPTIC_EN_DRIVE, EN low (shutdown) and back up with the registers
 * written again. Without it, a no-op: the chip already idles in standby. */
void      haptic_power(bool on);
