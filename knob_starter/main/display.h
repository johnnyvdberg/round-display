/* display.h — backlight, ST77916 QSPI panel, LVGL 9.6 port with touch input. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

esp_err_t display_start(void);              /* panel + LVGL + LVGL task */
bool      display_lock(int timeout_ms);     /* -1 = wait forever. Wrap every lv_* call. */
void      display_unlock(void);
const char *display_lock_holder(void);      /* task name, or "free" (console: tasks) */
void      display_set_backlight(uint8_t duty); /* 0..255 */
/* Call once after building the first screen: backlight turns on when it has been drawn.
 * The duty given here is also the level restored by display_wake(). */
void      display_show(uint8_t duty);
/* Idle dim step before sleep: dim = true sets the backlight to duty, false restores the level
 * given to display_show(). Ignored while asleep. */
void      display_dim(bool dim, uint8_t duty);
/* The user's brightness: applied now (undims) and kept for wake. */
void      display_set_level(uint8_t duty);
/* Screen turned clockwise by quarter_turns (0-3): panel scan order and touch. Redraws. */
void      display_set_rotation(int quarter_turns);
int       display_rotation(void);

/* Panel sleep (~0.03 mA) + backlight off. LVGL stops rendering; panel RAM keeps the image.
 * Do not call with the LVGL lock held. */
void      display_sleep(void);
void      display_wake(void);
bool      display_is_asleep(void);
/* Read n bytes of panel register cmd (e.g. 0x0A power mode, 0x0C pixel format). Diagnostics. */
esp_err_t display_panel_reinit(bool hw);  /* hw: reset pin pulse first; then init table */
/* Times the panel was found in its power-on state and re-initialised; boot_colmod gets the
 * pixel format register as read right after start-up. */
void      display_panel_swreset(void);     /* test: panel back to power-on defaults */
uint32_t  display_panel_heals(uint8_t boot_colmod[2]);
esp_err_t display_read_reg(uint8_t cmd, uint8_t *out, size_t n);

/* Running totals since boot: refresh cycles flushed, pixels sent, TE sync active. */
void      display_stats(uint32_t *frames, uint32_t *pixels, bool *te_synced);
/* Running totals since boot, microseconds (they wrap after 71 minutes: take differences).
 * Times are lv_timer_handler() passes less the wait for the panel's V-blank, which only paces:
 *   frame_us  passes that sent a frame: the cost of drawing and sending frames
 *   busy_us   every pass: how much of the time LVGL was working. Near 100% of the wall time,
 *             the frame rate is capped by drawing; well below it, by the refresh period or
 *             by nothing having changed.
 *   te_us     the V-blank waits left out of both */
void      display_times(uint32_t *frame_us, uint32_t *busy_us, uint32_t *te_us);
uint32_t  display_frame_max_take(void);   /* the longest frame_us since the last call, then 0 */
unsigned  display_stack_left(void);
/* The serial console's touch: pressed for ms, moving from (x1, y1) to (x2, y2) in screen
 * coordinates, then released. Replaces a touch still being injected. */
extern bool display_touch_log;                /* console: log every touch reading */
void      display_touch_inject(int x1, int y1, int x2, int y2, uint32_t ms);          /* least free stack the LVGL task has had, bytes */

/* Profiler (BOARD_PROFILE 1): one sample per refresh cycle. Times in microseconds.
 *   cpu_us    lv_timer_handler() time that was not waiting: layout, timers, rendering
 *   wait_us   LVGL waiting for a DMA transfer to free a draw buffer
 *   te_us     waiting for the panel's V-blank (TE sync)
 *   bus_us    total QSPI DMA time of the cycle's chunks
 *   frame_us  handler start to the last pixel on the panel: the real cycle length */
typedef struct {
    uint32_t t_ms, px, flushes, cpu_us, wait_us, te_us, bus_us, frame_us;
} display_prof_t;
/* Copy out finished samples, oldest first (app task). Returns how many. */
size_t    display_profile_take(display_prof_t *out, size_t max);
