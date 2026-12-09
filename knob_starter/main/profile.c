#include "profile.h"
#include "board_config.h"

#if BOARD_PROFILE
#include <stdio.h>
#include <sys/stat.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "display.h"
#include "sdcard.h"
#include "usbdisk.h"
#include "ui.h"

#define PROFILE_DIR SDCARD_MOUNT "/profile"
static const char *TAG = "profile";
static char s_path[40];
static bool s_file_tried;
static int64_t s_last_us;
static display_prof_t s_buf[256];

static void open_file(void)
{
    s_file_tried = true;
    struct stat st;
    if (stat(PROFILE_DIR, &st) != 0) mkdir(PROFILE_DIR, 0775);
    for (unsigned n = 0; n < 10000; n++) {      /* first free pNNNN.csv */
        snprintf(s_path, sizeof s_path, PROFILE_DIR "/p%04u.csv", n);
        if (stat(s_path, &st) != 0) break;
    }
    FILE *f = fopen(s_path, "w");
    if (!f) { s_path[0] = 0; ESP_LOGW(TAG, "cannot create %s", PROFILE_DIR); return; }
    fputs("t_ms,px,flushes,cpu_us,wait_us,te_us,bus_us,frame_us,scene\n", f);
    fclose(f);
    ESP_LOGI(TAG, "logging to %s", s_path);
}

void profile_service(void)
{
    int64_t now = esp_timer_get_time();
    if (now - s_last_us < 1000000) return;
    s_last_us = now;

    size_t n = display_profile_take(s_buf, sizeof s_buf / sizeof s_buf[0]);
    if (n == 0) return;
    bool stress = false;
    if (display_lock(20)) { stress = ui_stress_running(); display_unlock(); }

    uint64_t cpu = 0, bus = 0, frame = 0, px = 0, fl = 0;
    uint32_t cpu_max = 0;
    for (size_t i = 0; i < n; i++) {
        cpu += s_buf[i].cpu_us; bus += s_buf[i].bus_us; frame += s_buf[i].frame_us; px += s_buf[i].px;
        fl += s_buf[i].flushes;
        if (s_buf[i].cpu_us > cpu_max) cpu_max = s_buf[i].cpu_us;
    }
    ESP_LOGI(TAG, "%u cycles  avg px %u  flushes %.1f  cpu %u us (max %u)  bus %u us  frame %u us",
             (unsigned)n, (unsigned)(px / n), (double)fl / n, (unsigned)(cpu / n), (unsigned)cpu_max,
             (unsigned)(bus / n), (unsigned)(frame / n));

    if (!sdcard_ok() || usbdisk_active()) return;
    if (!s_file_tried) open_file();
    if (!s_path[0]) return;
    FILE *f = fopen(s_path, "a");               /* open/append/close: survives power loss */
    if (!f) return;
    for (size_t i = 0; i < n; i++) {
        const display_prof_t *d = &s_buf[i];
        fprintf(f, "%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%s\n",
                (unsigned long)d->t_ms, (unsigned long)d->px, (unsigned long)d->flushes,
                (unsigned long)d->cpu_us, (unsigned long)d->wait_us, (unsigned long)d->te_us,
                (unsigned long)d->bus_us, (unsigned long)d->frame_us, stress ? "stress" : "ui");
    }
    fclose(f);
}
#else
void profile_service(void) {}
#endif
