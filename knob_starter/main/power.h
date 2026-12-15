/*
 * power.h — CPU clock, light sleep and wake sources (board_config.h, "power" section).
 *
 * Screen on:  a NO_LIGHT_SLEEP lock is held (QSPI DMA, LEDC backlight and the 1 kHz knob
 *             sampling need the clocks). The CPU runs at BOARD_PM_MIN_MHZ, and at 240 MHz only
 *             while LVGL works (power_render_begin/end around lv_timer_handler).
 * Screen off: no lock is held. When every task waits, the S3 light-sleeps. The knob's sampling
 *             timer stops; a level change on GPIO8/7, or the CST816 pulling INT (GPIO9) low,
 *             wakes the chip and posts KNOB_SRC_WAKE to the knob queue. The BLE controller
 *             keeps the connection through light sleep (modem sleep, main-XTAL clock).
 */
#pragma once
#include <stdbool.h>

void power_init(void);                 /* first thing in app_main */
void power_render_begin(void);         /* CPU to 240 MHz (counted: the LVGL task, the radar's background) */
void power_render_end(void);
void power_keep_awake(bool on);        /* extra NO_LIGHT_SLEEP holder: USB drive mode (counted) */

/* Screen off: arm the wake sources and drop the screen's lock. Screen on: the reverse.
 * App task only. */
void power_screen_off(void);
void power_screen_on(void);
/* Screen stays off after a wake edge (e.g. battery critical): arm the wake sources again. */
void power_rearm(void);
/* Screen off and the CST816's INT line armed as a wake source. If not (switch off, or INT
 * stuck low), the app task polls the touch controller instead. */
bool power_touch_wake_armed(void);

/* Deep sleep until the knob is turned (settings deep_h). Returns only if it can't arm the
 * knob lines. The wake is a reset: the app boots again and reconnects to Home Assistant. */
void power_deep_sleep(void);

/* Co-processor (BOARD_COPRO_EN_DRIVE): true = let it run, false = hold it in reset. */
void power_copro_run(bool run);
