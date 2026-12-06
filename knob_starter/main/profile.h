/* profile.h — BOARD_PROFILE logger: drains display_profile_take() once a second, prints a
 * summary line and appends the samples to /sdcard/profile/pNNNN.csv (one file per boot).
 *
 *   t_ms,px,flushes,cpu_us,wait_us,te_us,bus_us,frame_us,scene
 *
 * cpu_us   LVGL render time (lv_timer_handler minus the waits below)
 * wait_us  waiting for a free draw buffer (QSPI still busy with the other one)
 * te_us    waiting for the panel's tearing-effect line
 * bus_us   QSPI transfer time of all chunks in the cycle
 * frame_us handler start -> last chunk on the panel
 * scene    "stress" while the full-screen stress test runs, else "ui"
 *
 * Nothing is written while the card is missing or lent out as a USB drive. */
#pragma once

void profile_service(void);     /* app task, as often as you like; works once a second */
