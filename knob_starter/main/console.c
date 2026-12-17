/*
 * console.c — a command line on the USB serial port, for tests and profiling on the knob.
 *
 * One command per line; every command ends with one line a script can wait for:
 *   @ok <command> <ms>          it worked; <ms> is how long it took
 *   @err <command>: <reason>    it didn't
 * Log lines from the rest of the firmware can come in between. "help" lists the commands;
 * flasher/ has "knob-flash run" (scripts) and "knob-flash console" (typing).
 *
 * Commands that act like a person (knob, tap, press, swipe) go through the same paths as the
 * real knob and touch screen, and wait until the gesture is over, so a script runs in order.
 * The console's task waits on the port and costs nothing while nobody types.
 */
#include "console.h"
#include "radar/radar.h"
#include "ota.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_sleep.h"
#include "esp_app_desc.h"
#include "lwip/tcpip.h"
#include "lwip/priv/tcp_priv.h"
#include "board_config.h"
#include "display.h"
#include "knob.h"
#include "ui.h"
#include "app.h"
#include "app_int.h"
#include "haptic.h"
#include "netcfg.h"
#include "battery.h"
#include "lvgl.h"
#include "settings.h"
#include "sdcard.h"
#include "driver/gpio.h"
#include "usbdisk.h"
#include "sdmmc_cmd.h"
#include "driver/sdmmc_host.h"

#define LINE_MAX_LEN  160
#define ARGS_MAX      12
#define TASKS_MAX     40

static const console_hooks_t *s_hooks;

/* ------------------------------------------------------------- helpers ---- */
static int arg_int(int argc, char **argv, int i, int def)
{
    return i < argc ? (int)strtol(argv[i], NULL, 0) : def;
}

static const char *view_name(void)
{
    const char *n = "?";
    if (radar_active()) return "radar";          /* the knob's own screens aren't there */
    if (ota_active()) return "update";
    if (display_lock(200)) { n = ui_screen_name(); display_unlock(); }
    return n;
}

/* ------------------------------------------------------------ memory ---- */
static void print_heap(const char *name, uint32_t caps)
{
    printf("%-9s free %7u  min %7u  largest %7u\n", name, (unsigned)heap_caps_get_free_size(caps),
           (unsigned)heap_caps_get_minimum_free_size(caps), (unsigned)heap_caps_get_largest_free_block(caps));
}

static const char *cmd_mem(int argc, char **argv)
{
    print_heap("internal", MALLOC_CAP_INTERNAL);
    print_heap("dma", MALLOC_CAP_DMA);
    print_heap("psram", MALLOC_CAP_SPIRAM);
    printf("lvgl stack left %u\n", display_stack_left());
    if (s_hooks && s_hooks->app_stack_left) printf("app stack left %u\n", s_hooks->app_stack_left());
    return NULL;
}

/* -------------------------------------------------------------- tasks ---- */
#if CONFIG_FREERTOS_USE_TRACE_FACILITY && CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
typedef struct { TaskStatus_t t[TASKS_MAX]; UBaseType_t n; configRUN_TIME_COUNTER_TYPE total; } snap_t;

static void snap_take(snap_t *s)
{
    s->n = uxTaskGetSystemState(s->t, TASKS_MAX, &s->total);
}

static const TaskStatus_t *snap_find(const snap_t *s, TaskHandle_t h)
{
    for (UBaseType_t i = 0; i < s->n; i++) if (s->t[i].xHandle == h) return &s->t[i];
    return NULL;
}

static char state_char(eTaskState st)
{
    switch (st) {
    case eRunning:   return 'X';
    case eReady:     return 'R';
    case eBlocked:   return 'B';
    case eSuspended: return 'S';
    default:         return 'D';
    }
}

/* CPU % of one core per task between two snapshots; -1 if the task is new */
static float snap_cpu(const snap_t *a, const snap_t *b, const TaskStatus_t *t)
{
    const TaskStatus_t *was = snap_find(a, t->xHandle);
    configRUN_TIME_COUNTER_TYPE dt = b->total - a->total;
    if (!was || !dt) return -1;
    return 100.0f * (float)(t->ulRunTimeCounter - was->ulRunTimeCounter) / (float)dt;
}

static void print_tasks(const snap_t *a, const snap_t *b)
{
    printf("%-16s st pri core stack_free%s\n", "task", a ? "   cpu%" : "");
    for (UBaseType_t i = 0; i < b->n; i++) {
        const TaskStatus_t *t = &b->t[i];
        int core = t->xCoreID == tskNO_AFFINITY ? -1 : (int)t->xCoreID;
        printf("%-16s %c %4u %4d %10u", t->pcTaskName, state_char(t->eCurrentState),
               (unsigned)t->uxCurrentPriority, core, (unsigned)t->usStackHighWaterMark);
        if (a) {
            float c = snap_cpu(a, b, t);
            if (c >= 0) printf("  %6.1f", c);
            else printf("     new");
        }
        printf("\n");
    }
}

static const char *cmd_tasks(int argc, char **argv)
{
    snap_t *b = malloc(sizeof *b);
    if (!b) return "out of memory";
    snap_take(b);
    print_tasks(NULL, b);
    free(b);
    printf("display lock: %s\n", display_lock_holder());
    return NULL;
}

static const char *cmd_top(int argc, char **argv)
{
    int ms = arg_int(argc, argv, 1, 2000);
    snap_t *a = malloc(sizeof *a), *b = malloc(sizeof *b);
    if (!a || !b) { free(a); free(b); return "out of memory"; }
    snap_take(a);
    vTaskDelay(pdMS_TO_TICKS(ms));
    snap_take(b);
    print_tasks(a, b);
    free(a);
    free(b);
    return NULL;
}

/* CPU % of a task by name over the window, -1 if not found */
static float task_cpu(const snap_t *a, const snap_t *b, const char *name)
{
    for (UBaseType_t i = 0; i < b->n; i++)
        if (!strcmp(b->t[i].pcTaskName, name)) return snap_cpu(a, b, &b->t[i]);
    return -1;
}
#else
static const char *cmd_tasks(int argc, char **argv) { return "needs CONFIG_FREERTOS_USE_TRACE_FACILITY and _GENERATE_RUN_TIME_STATS"; }
static const char *cmd_top(int argc, char **argv) { return cmd_tasks(argc, argv); }
#endif

/* --------------------------------------------------------------- perf ---- */
/* Frames and drawing cost over a window: run it while something moves (stress on, a knob
 * script in another session, the energy flow page). */
static const char *cmd_perf(int argc, char **argv)
{
    int ms = arg_int(argc, argv, 1, 3000);
    uint32_t f0, p0, f1, p1;
    bool te;
#if CONFIG_FREERTOS_USE_TRACE_FACILITY && CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    snap_t *a = malloc(sizeof *a), *b = malloc(sizeof *b);
    if (!a || !b) { free(a); free(b); return "out of memory"; }
    snap_take(a);
#endif
    uint32_t fu0, bu0, tu0, fu1, bu1, tu1;
    int64_t t0 = esp_timer_get_time();
    display_stats(&f0, &p0, &te);
    display_times(&fu0, &bu0, &tu0);
    vTaskDelay(pdMS_TO_TICKS(ms));
    display_stats(&f1, &p1, &te);
    display_times(&fu1, &bu1, &tu1);
    float secs = (float)(esp_timer_get_time() - t0) / 1e6f;
    printf("window %.2f s  screen %s\n", secs, view_name());
    printf("fps %.1f  screens/s %.2f  px/frame %u  te %s\n", (f1 - f0) / secs,
           (float)(p1 - p0) / (BOARD_LCD_H_RES * BOARD_LCD_V_RES) / secs,
           f1 != f0 ? (unsigned)((p1 - p0) / (f1 - f0)) : 0, te ? "on" : "off");
    /* load near 100%: the frame rate is capped by drawing (display.h, display_times) */
    printf("frame %.2f ms  lvgl load %.1f%%  v-blank wait %.1f%%\n",
           f1 != f0 ? (fu1 - fu0) / 1000.0f / (f1 - f0) : 0.0f, (bu1 - bu0) / (secs * 1e4f),
           (tu1 - tu0) / (secs * 1e4f));
#if CONFIG_FREERTOS_USE_TRACE_FACILITY && CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    snap_take(b);
    printf("cpu%%  lvgl %.1f  app %.1f  idle0 %.1f  idle1 %.1f\n", task_cpu(a, b, "lvgl"),
           task_cpu(a, b, "app"), task_cpu(a, b, "IDLE0"), task_cpu(a, b, "IDLE1"));
    free(a);
    free(b);
#endif
    printf("lvgl stack left %u  internal free %u (min %u)\n", display_stack_left(),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    return NULL;
}

/* -------------------------------------------------------------- input ---- */
static const char *cmd_knob(int argc, char **argv)
{
    int n = arg_int(argc, argv, 1, 1), gap = arg_int(argc, argv, 2, 80);
    if (!n) return "knob <detents, - for counter-clockwise> [ms between]";
    QueueHandle_t q = knob_queue();
    for (int i = 0; i < abs(n); i++) {
        knob_event_t ev = { .delta = n > 0 ? 1 : -1, .src = KNOB_SRC_TURN, .dt_ms = (uint32_t)gap };
        if (xQueueSend(q, &ev, pdMS_TO_TICKS(500)) != pdTRUE) return "the knob queue is full";
        vTaskDelay(pdMS_TO_TICKS(gap));
    }
    return NULL;
}

static void touch_wait(int x1, int y1, int x2, int y2, int ms)
{
    if (display_is_asleep()) {                      /* like a finger: the first touch only wakes */
        if (s_hooks && s_hooks->wake) s_hooks->wake();
        printf("the screen was off: this touch woke it\n");
        return;
    }
    display_touch_inject(x1, y1, x2, y2, (uint32_t)ms);
    vTaskDelay(pdMS_TO_TICKS(ms + 60));             /* released and read by LVGL */
}

static const char *cmd_tap(int argc, char **argv)
{
    touch_wait(arg_int(argc, argv, 1, 180), arg_int(argc, argv, 2, 180),
               arg_int(argc, argv, 1, 180), arg_int(argc, argv, 2, 180), 80);
    return NULL;
}

static const char *cmd_press(int argc, char **argv)
{
    int x = arg_int(argc, argv, 1, 180), y = arg_int(argc, argv, 2, 180);
    touch_wait(x, y, x, y, arg_int(argc, argv, 3, 800));
    return NULL;
}

/* Like press, but returns at once: look at the screen while the finger is still down. */
static const char *cmd_hold(int argc, char **argv)
{
    if (display_is_asleep()) return "the screen is off: wake first";
    int x = arg_int(argc, argv, 1, 180), y = arg_int(argc, argv, 2, 180);
    display_touch_inject(x, y, x, y, (uint32_t)arg_int(argc, argv, 3, 1500));
    return NULL;
}

static const char *cmd_swipe(int argc, char **argv)
{
    if (argc < 5) return "swipe x1 y1 x2 y2 [ms]";
    touch_wait(arg_int(argc, argv, 1, 0), arg_int(argc, argv, 2, 0), arg_int(argc, argv, 3, 0),
               arg_int(argc, argv, 4, 0), arg_int(argc, argv, 5, 300));
    return NULL;
}

static void hover_trace(int k, const char *label)
{
    ESP_LOGI("console", "menu hover %d %s", k, label);
}

bool console_touchlog(int on)
{
    if (on >= 0) {
        display_touch_log = on;
        ui_hover_trace = on ? hover_trace : NULL;
    }
    return display_touch_log;
}

static const char *cmd_touchlog(int argc, char **argv)
{
    bool on = console_touchlog(argc > 1 && !strcmp(argv[1], "on"));
    printf("touchlog %s\n", on ? "on" : "off");
    return NULL;
}

static const char *cmd_wake(int argc, char **argv)
{
    if (display_is_asleep() && s_hooks && s_hooks->wake) s_hooks->wake();
    return NULL;
}

static const char *cmd_sleep(int argc, char **argv)
{
    if (!display_is_asleep() && s_hooks && s_hooks->sleep) s_hooks->sleep();
    return NULL;
}

/* ---------------------------------------------------------------- lcd ---- */
/* regs: the panel's read-back registers. After init: 0x0A has sleep out + display on
 * (0x9C-ish), 0x0C pixel format 0x55 (RGB565); power-on defaults are 0x08 and 0x66.
 * lightsleep: put the chip in light sleep for ms with the screen off, as auto light sleep
 * does on battery (USB on a computer keeps it awake). The console drops for that time. */
static const char *cmd_lcd(int argc, char **argv)
{
    const char *sub = argc > 1 ? argv[1] : "regs";
    if (!strcmp(sub, "regs")) {
        static const struct { uint8_t cmd; uint8_t n; const char *name; } R[] = {
            { 0x04, 4, "RDDID" }, { 0x09, 5, "RDDST" }, { 0x0A, 2, "RDDPM power mode" },
            { 0x0B, 2, "RDDMADCTL" }, { 0x0C, 2, "RDDCOLMOD pixel format" },
            { 0x0D, 2, "RDDIM image mode" }, { 0x0E, 2, "RDDSM signal mode" }, { 0x0F, 2, "RDDSDR self-diag" },
        };
        display_lock(-1);
        for (size_t i = 0; i < sizeof R / sizeof R[0]; i++) {
            uint8_t b[8] = {0};
            esp_err_t e = display_read_reg(R[i].cmd, b, R[i].n);
            printf("  %02X %-24s", R[i].cmd, R[i].name);
            if (e != ESP_OK) printf(" %s\n", esp_err_to_name(e));
            else { for (int k = 0; k < R[i].n; k++) printf(" %02X", b[k]); printf("\n"); }
        }
        display_unlock();
        uint8_t bc[2];
        uint32_t heals = display_panel_heals(bc);
        printf("  pixel format at start %02X %02X (33 33 = power-on defaults), re-initialised %lu times\n",
               bc[0], bc[1], (unsigned long)heals);
        return NULL;
    }
    if (!strcmp(sub, "lightsleep")) {
        if (!display_is_asleep()) return "sleep the screen first";
        int ms = argc > 2 ? atoi(argv[2]) : 3000;
        if (ms < 10 || ms > 60000) return "ms: 10..60000";
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(50));
        esp_sleep_enable_timer_wakeup((uint64_t)ms * 1000);
        esp_err_t e = esp_light_sleep_start();
        esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
        vTaskDelay(pdMS_TO_TICKS(1500));              /* let the USB serial come back */
        printf("  light sleep %d ms: %s, cause %d\n", ms, esp_err_to_name(e), (int)esp_sleep_get_wakeup_cause());
        return NULL;
    }
    if (!strcmp(sub, "swreset")) { display_panel_swreset(); return NULL; }
    if (!strcmp(sub, "reset") || !strcmp(sub, "init")) {
        esp_err_t e = display_panel_reinit(!strcmp(sub, "reset"));
        return e == ESP_OK ? NULL : esp_err_to_name(e);
    }
    return "usage: lcd [regs|reset|init|swreset|lightsleep ms]";
}

/* --------------------------------------------------------------- open ---- */
static const char *cmd_open(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "";
    if (display_is_asleep()) return "the screen is off: wake first";
    if (radar_active()) return "the radar is open: Exit in its layer menu (long press)";
    if (ota_active()) return "in update mode: Exit on its screen, or reboot";
    if (!strcmp(what, "radar")) app_on_menu_pick(APP_MENU_RADAR);   /* restarts */
    else if (!strcmp(what, "menu")) {
        if (display_lock(500)) { ui_menu_request(); display_unlock(); }
        app_on_menu();
    }
    else if (!strcmp(what, "energy")) app_on_menu_pick(APP_MENU_ENERGY);
    else if (!strcmp(what, "car")) app_on_menu_pick(APP_MENU_CAR);
    else if (!strcmp(what, "covers")) app_on_menu_pick(APP_MENU_COVERS);
    else if (!strcmp(what, "lights")) app_on_menu_pick(APP_MENU_LIGHTS);
    else if (!strcmp(what, "device")) app_on_menu_pick(arg_int(argc, argv, 2, 0));
    else if (!strcmp(what, "home")) {
        if (display_lock(500)) { ui_close_screens(); display_unlock(); }
        app_go_home();
    } else if (!strcmp(what, "settings") || !strcmp(what, "wifi") || !strcmp(what, "display") ||
               !strcmp(what, "debug")) {
        if (!display_lock(500)) return "display busy";
        ui_close_screens();
        if (!strcmp(what, "debug")) ui_open_debug();
        else if (what[0] == 's') ui_open_settings();
        else if (what[0] == 'd') ui_open_display();
        else ui_open_network(false);
        display_unlock();
    } else {
        return "open <home|menu|energy|car|covers|lights|device N|settings|debug|display|wifi|radar>";
    }
    vTaskDelay(pdMS_TO_TICKS(150));                 /* the app task has drawn it */
    printf("screen %s\n", view_name());
    return NULL;
}

/* Time LVGL drawing the screen once: what is dirty now, or (full) all of it, including sending
 * it to the panel as a real frame does. It runs in the LVGL task (lv_async_call): rendering
 * needs that task's stack, not the console's. */
typedef struct { bool full; int64_t us; SemaphoreHandle_t done; } refr_job_t;

static void refr_async(void *arg)
{
    refr_job_t *j = arg;
    if (j->full) lv_obj_invalidate(lv_screen_active());
    int64_t t = esp_timer_get_time();
    lv_refr_now(NULL);
    j->us = esp_timer_get_time() - t;
    xSemaphoreGive(j->done);
}

#if LV_USE_PROFILER_BUILTIN
#include "src/debugging/profiler/lv_profiler_builtin_private.h"
static uint64_t lvprof_tick(void) { return (uint64_t)esp_timer_get_time(); }
static void lvprof_out(const char *buf) { fputs(buf, stdout); }

/* LVGL's built-in profiler (docs: debugging/profiler): start, run the scene, stop to print the
 * trace in systrace form for the host to sum up or for Perfetto. */
static const char *cmd_lvprof(int argc, char **argv)
{
    static bool inited;
    if (argc < 2) return "usage: lvprof start|stop";
    if (!display_lock(500)) return "display busy";
    if (!inited) {
        lv_profiler_builtin_config_t c;
        lv_profiler_builtin_config_init(&c);
        c.tick_per_sec = 1000000;
        c.tick_get_cb = lvprof_tick;
        c.flush_cb = lvprof_out;
        lv_profiler_builtin_init(&c);
        inited = true;
    }
    if (!strcmp(argv[1], "start")) lv_profiler_builtin_set_enable(true);
    else { lv_profiler_builtin_set_enable(false); lv_profiler_builtin_flush(); }
    display_unlock();
    return NULL;
}
#endif

static const char *cmd_refr(int argc, char **argv)
{
    bool full = argc > 1 && !strcmp(argv[1], "full");
    int n = arg_int(argc, argv, full ? 2 : 1, 1);
    if (display_is_asleep()) return "the screen is off: wake first";
    static refr_job_t j;
    if (!j.done) j.done = xSemaphoreCreateBinary();
    j.full = full;
    int64_t total = 0, worst = 0;
    for (int i = 0; i < n; i++) {
        if (!display_lock(500)) return "display busy";
        lv_async_call(refr_async, &j);
        display_unlock();
        if (xSemaphoreTake(j.done, pdMS_TO_TICKS(2000)) != pdTRUE) return "LVGL did not run it";
        total += j.us;
        if (j.us > worst) worst = j.us;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    printf("refr%s %d x  avg %.2f ms  max %.2f ms  screen %s\n", full ? " full" : "", n, total / 1e3 / n,
           worst / 1e3, view_name());
    return NULL;
}

static const char *cmd_view(int argc, char **argv)
{
    char lit[40] = "";
    if (!radar_active() && !ota_active() && display_lock(200)) {
        const char *t = ui_list_lit();          /* Settings, Debug: the lit row */
        if (t) snprintf(lit, sizeof lit, "  lit \"%s\"", t);
        display_unlock();
    }
    printf("screen %s%s%s\n", view_name(), display_is_asleep() ? " (asleep)" : "", lit);
    return NULL;
}

/* --------------------------------------------------------------- wifi ---- */
typedef struct { char buf[768]; size_t len; SemaphoreHandle_t done; } tcp_dump_t;

static const char *tcp_state(enum tcp_state st)
{
    static const char *const names[] = { "CLOSED", "LISTEN", "SYN_SENT", "SYN_RCVD", "ESTABLISHED",
        "FIN_WAIT_1", "FIN_WAIT_2", "CLOSE_WAIT", "CLOSING", "LAST_ACK", "TIME_WAIT" };
    return (unsigned)st < sizeof names / sizeof names[0] ? names[st] : "?";
}

static void tcp_line(tcp_dump_t *d, const char *kind, const struct tcp_pcb *p)
{
    if (d->len >= sizeof d->buf - 64) return;
    d->len += snprintf(d->buf + d->len, sizeof d->buf - d->len, "%-8s local %5u  remote %s:%u  %s\n", kind,
                       p->local_port, ipaddr_ntoa(&p->remote_ip), p->remote_port, tcp_state(p->state));
}

static void tcp_dump_cb(void *arg)                 /* in lwIP's thread: the lists are its own */
{
    tcp_dump_t *d = arg;
    for (struct tcp_pcb_listen *l = tcp_listen_pcbs.listen_pcbs; l; l = l->next)
        if (d->len < sizeof d->buf - 64)
            d->len += snprintf(d->buf + d->len, sizeof d->buf - d->len, "listen   local %5u\n", l->local_port);
    for (struct tcp_pcb *p = tcp_active_pcbs; p; p = p->next) tcp_line(d, "active", p);
    for (struct tcp_pcb *p = tcp_tw_pcbs; p; p = p->next) tcp_line(d, "timewait", p);
    for (struct tcp_pcb *p = tcp_bound_pcbs; p; p = p->next) tcp_line(d, "bound", p);
    xSemaphoreGive(d->done);
}

static const char *cmd_wifi(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "status";
    if (!strcmp(what, "setup") || !strcmp(what, "on")) {
        esp_err_t e = netcfg_start(what[0] == 's');
        if (e != ESP_OK) return esp_err_to_name(e);
    } else if (!strcmp(what, "off")) {
        netcfg_stop();
    } else if (!strcmp(what, "tcp")) {
        if (!netcfg_started()) { printf("network stack not started yet\n"); return NULL; }
        tcp_dump_t *d = calloc(1, sizeof *d);
        if (!d) return "out of memory";
        d->done = xSemaphoreCreateBinary();
        bool ok = d->done && tcpip_callback(tcp_dump_cb, d) == ERR_OK &&
                  xSemaphoreTake(d->done, pdMS_TO_TICKS(1000)) == pdTRUE;
        if (ok) fputs(d->len ? d->buf : "no TCP sockets\n", stdout);
        if (d->done && ok) vSemaphoreDelete(d->done);   /* not ok: the callback may still give it */
        if (ok) free(d);
        return ok ? NULL : "lwIP did not answer";
    } else if (!strcmp(what, "selftest")) {
        return netcfg_selftest();
    } else if (strcmp(what, "status")) {
        return "wifi <status|setup|on|off|tcp|selftest>";
    }
    static const char *const st[] = { "off", "starting", "setup", "setup-joined", "connecting", "ready", "failed" };   /* net_state_t */
    net_info_t ni;
    netcfg_get(&ni);
    printf("wifi %s  ssid \"%s\"  url %s\n", (unsigned)ni.state < sizeof st / sizeof st[0] ? st[ni.state] : "?",
           ni.ssid, ni.url);
    return NULL;
}

/* -------------------------------------------------------------- other ---- */
static const char *cmd_info(int argc, char **argv)
{
    const esp_app_desc_t *d = esp_app_get_description();
    printf("%s %s  built %s %s  IDF %s\n", d->project_name, d->version, d->date, d->time, d->idf_ver);
    printf("up %.1f s  reset reason %d  screen %s%s\n", esp_timer_get_time() / 1e6, (int)esp_reset_reason(),
           view_name(), display_is_asleep() ? " (asleep)" : "");
    battery_print();
    return NULL;
}

static const char *cmd_settings(int argc, char **argv)
{
    settings_t st = settings_get();
    printf("name \"%s\"  haptics %d  sleep_s %u  deep_h %u  onboarded %d  radar_centre \"%s\"  brightness %u  rotation %u\n",
           st.name, st.haptics, (unsigned)st.sleep_s, (unsigned)st.deep_h, st.onboarded, st.radar_centre,
           (unsigned)st.brightness, (unsigned)st.rotation * 90);
    return NULL;
}

static const char *cmd_haptic(int argc, char **argv)
{
    if (!haptic_ready()) return "no haptic driver";
    haptic_play((haptic_effect_t)arg_int(argc, argv, 1, HAPTIC_STRONG_CLICK));
    return NULL;
}

static const char *cmd_stress(int argc, char **argv)
{
    if (radar_active()) return "not in the radar";
    bool on = argc > 1 && !strcmp(argv[1], "on");
    if (argc > 1 && !on && strcmp(argv[1], "off")) return "stress <on|off>";
    if (!display_lock(500)) return "display busy";
    if (argc > 1) ui_stress_set(on);
    printf("stress %s\n", ui_stress_running() ? "on" : "off");
    display_unlock();
    return NULL;
}

static const char *cmd_log(int argc, char **argv)
{
    static const char *const lv[] = { "none", "error", "warn", "info", "debug", "verbose" };
    if (argc < 3) return "log <tag|*> <none|error|warn|info|debug|verbose>";
    for (int i = 0; i < 6; i++) {
        if (!strcmp(argv[2], lv[i])) { esp_log_level_set(argv[1], (esp_log_level_t)i); return NULL; }
    }
    return "unknown level";
}

static const char *cmd_wait(int argc, char **argv)
{
    vTaskDelay(pdMS_TO_TICKS(arg_int(argc, argv, 1, 1000)));
    return NULL;
}

static const char *cmd_echo(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) printf(i > 1 ? " %s" : "%s", argv[i]);
    printf("\n");
    return NULL;
}

static const char *cmd_reboot(int argc, char **argv)
{
    printf("@ok reboot 0\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
    return NULL;
}

/* ---- sd: card info, raw read speed, and a write/read-back check through the file system.
 * Runs in its own task: FATFS and stdio need more stack than the console has. */
typedef struct { int what, kb, mb; const char *err; SemaphoreHandle_t done; } sd_job_t;
static void sd_probe(void);

static void sd_job(void *arg)
{
    sd_job_t *j = arg;
    sdmmc_card_t *c = sdcard_card();
    if (j->what == 4) { sd_probe(); goto out; }          /* no card mounted: c is NULL */
    const uint32_t ss = c->csd.sector_size;
    if (j->what == 0) {
        printf("%s  %llu MB  %u-bit  %d kHz (max %d)  ddr %d  sector %u\n", c->cid.name,
               ((unsigned long long)c->csd.capacity * ss) >> 20, 1u << c->log_bus_width,
               (int)c->real_freq_khz, (int)c->max_freq_khz, (int)c->is_ddr, (unsigned)ss);
    } else if (j->what == 3) {                          /* the last 64 sectors, 8 at a time */
        uint8_t *b = heap_caps_malloc(8 * ss, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (!b) { j->err = "no DMA RAM"; goto out; }
        uint32_t end = (uint32_t)c->csd.capacity;
        for (uint32_t lba = end - 64; lba < end; lba += 8) {
            int64_t t = esp_timer_get_time();
            esp_err_t e = sdmmc_read_sectors(c, b, lba, 8);
            printf("sectors %u-%u: %s  %.1f ms\n", (unsigned)lba, (unsigned)lba + 7, esp_err_to_name(e),
                   (esp_timer_get_time() - t) / 1e3);
        }
        free(b);
    } else if (j->what == 1) {                          /* raw reads, j->kb per command */
        size_t n = (size_t)j->kb * 1024;
        uint8_t *b = heap_caps_malloc(n, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (!b) { j->err = "no DMA RAM for that size"; goto out; }
        uint32_t total = (uint32_t)j->mb << 20, errs = 0, lba = 0;
        int64_t t = esp_timer_get_time();
        for (uint32_t done = 0; done < total; done += n, lba += n / ss)
            if (sdmmc_read_sectors(c, b, lba, n / ss) != ESP_OK) errs++;
        t = esp_timer_get_time() - t;
        printf("read %d MB in %d KB commands: %.0f KB/s  errors %u\n", j->mb, j->kb,
               (double)total / 1024 / (t / 1e6), (unsigned)errs);
        free(b);
    } else {                                            /* file write, read back, compare */
        const char *path = SDCARD_MOUNT "/_sdtest.bin";
        const size_t n = 4096;
        uint32_t *b = malloc(n);
        if (!b) { j->err = "out of memory"; goto out; }
        uint32_t words = ((uint32_t)j->mb << 20) / 4, bad = 0;
        FILE *f = fopen(path, "wb");
        if (!f) { free(b); j->err = "can't create the test file"; goto out; }
        int64_t t = esp_timer_get_time();
        for (uint32_t w = 0; w < words; w += n / 4) {
            for (uint32_t i = 0; i < n / 4; i++) b[i] = (w + i) * 2654435761u;
            if (fwrite(b, 1, n, f) != n) { bad++; break; }
        }
        fflush(f); fsync(fileno(f)); fclose(f);
        int64_t tw = esp_timer_get_time() - t;
        f = fopen(path, "rb");
        t = esp_timer_get_time();
        for (uint32_t w = 0; f && w < words; w += n / 4) {
            if (fread(b, 1, n, f) != n) { bad++; break; }
            for (uint32_t i = 0; i < n / 4; i++) if (b[i] != (w + i) * 2654435761u) bad++;
        }
        int64_t tr = esp_timer_get_time() - t;
        if (f) fclose(f);
        remove(path);
        printf("file %d MB: write %.0f KB/s  read %.0f KB/s  bad words %u\n", j->mb,
               (j->mb * 1024.0) / (tw / 1e6), (j->mb * 1024.0) / (tr / 1e6), (unsigned)bad);
        free(b);
    }
out:
    xSemaphoreGive(j->done);
    vTaskDelete(NULL);
}

/* sd probe: start the card by hand (1-bit, 400 kHz) and print its status at each step, then try
 * the SCR read and a plain one-sector read. Shows a locked card, an error bit or a dead data line. */
static esp_err_t sd_cmd(int op, uint32_t arg, int flags, void *data, size_t len, uint32_t *resp)
{
    sdmmc_command_t c = { .opcode = op, .arg = arg, .flags = flags, .data = data, .datalen = len,
                          .buflen = len, .blklen = len, .timeout_ms = 1000 };
    esp_err_t e = sdmmc_host_do_transaction(SDMMC_HOST_SLOT_1, &c);
    if (resp) memcpy(resp, c.response, sizeof c.response);
    return e != ESP_OK ? e : c.error;              /* the command's own result is in .error */
}

static void sd_status(const char *when, uint32_t rca)
{
    uint32_t r[4] = { 0 };
    esp_err_t e = sd_cmd(13, rca << 16, SCF_CMD_AC | SCF_RSP_R1, NULL, 0, r);
    static const char *const st[] = { "idle", "ready", "ident", "stby", "tran", "data", "rcv", "prg", "dis" };
    uint32_t s = r[0], cs = (s >> 9) & 15;
    printf("  status %-12s %s  %08lx  state %s%s%s%s%s%s%s%s\n", when, esp_err_to_name(e), (unsigned long)s,
           cs < 9 ? st[cs] : "?", s & (1u << 25) ? "  LOCKED" : "", s & (1u << 24) ? "  lock-failed" : "",
           s & (1u << 21) ? "  GENERAL-ERROR" : "", s & (1u << 20) ? "  CC-ERROR" : "",
           s & (1u << 19) ? "  ECC-FAILED" : "", s & (1u << 23) ? "  CRC-ERROR(last cmd)" : "",
           s & (1u << 8) ? "  ready-for-data" : "");
}

static void sd_probe(void)
{
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = BOARD_SD_PIN_CLK; slot.cmd = BOARD_SD_PIN_CMD; slot.d0 = BOARD_SD_PIN_D0;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    if (sdmmc_host_init() != ESP_OK || sdmmc_host_init_slot(SDMMC_HOST_SLOT_1, &slot) != ESP_OK) {
        printf("SD host init failed\n");
        return;
    }
    sdmmc_host_set_card_clk(SDMMC_HOST_SLOT_1, 400);
    uint32_t r[4];
    uint8_t *buf = heap_caps_calloc(1, 512, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    sd_cmd(0, 0, SCF_CMD_BC | SCF_RSP_R0, NULL, 0, NULL);
    vTaskDelay(pdMS_TO_TICKS(10));
    esp_err_t e = sd_cmd(8, 0x1AA, SCF_CMD_BCR | SCF_RSP_R7, NULL, 0, r);
    printf("CMD8  %s  %08lx (1aa = SD v2)\n", esp_err_to_name(e), (unsigned long)r[0]);
    uint32_t ocr = 0;
    for (int i = 0; i < 100 && !(ocr & (1u << 31)); i++) {
        sd_cmd(55, 0, SCF_CMD_AC | SCF_RSP_R1, NULL, 0, NULL);
        if (sd_cmd(41, (1u << 30) | 0xFF8000, SCF_CMD_BCR | SCF_RSP_R3, NULL, 0, r) == ESP_OK) ocr = r[0];
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    printf("ACMD41 OCR %08lx  %s  %s\n", (unsigned long)ocr, ocr & (1u << 31) ? "powered up" : "NOT READY",
           ocr & (1u << 30) ? "SDHC/SDXC" : "SDSC");
    e = sd_cmd(2, 0, SCF_CMD_BCR | SCF_RSP_R2, NULL, 0, r);
    printf("CMD2  %s  CID %08lx %08lx %08lx %08lx\n", esp_err_to_name(e), (unsigned long)r[3],
           (unsigned long)r[2], (unsigned long)r[1], (unsigned long)r[0]);
    e = sd_cmd(3, 0, SCF_CMD_BCR | SCF_RSP_R6, NULL, 0, r);
    uint32_t rca = r[0] >> 16;
    printf("CMD3  %s  RCA %04lx\n", esp_err_to_name(e), (unsigned long)rca);
    sd_status("standby", rca);
    e = sd_cmd(7, rca << 16, SCF_CMD_AC | SCF_RSP_R1B | SCF_WAIT_BUSY, NULL, 0, r);
    printf("CMD7  %s (select)\n", esp_err_to_name(e));
    sd_status("selected", rca);
    sd_cmd(55, rca << 16, SCF_CMD_AC | SCF_RSP_R1, NULL, 0, NULL);
    e = sd_cmd(51, 0, SCF_CMD_ADTC | SCF_CMD_READ | SCF_RSP_R1, buf, 8, r);
    printf("ACMD51 (SCR, 8 bytes on D0)  %s  %02x %02x %02x %02x\n", esp_err_to_name(e), buf[0], buf[1], buf[2], buf[3]);
    sd_status("after SCR", rca);
    e = sd_cmd(16, 512, SCF_CMD_AC | SCF_RSP_R1, NULL, 0, r);
    memset(buf, 0, 512);
    e = sd_cmd(17, 0, SCF_CMD_ADTC | SCF_CMD_READ | SCF_RSP_R1, buf, 512, r);
    printf("CMD17 (sector 0)  %s  signature %02x%02x (55aa = partition table)\n", esp_err_to_name(e), buf[510], buf[511]);
    sd_status("after read", rca);
    free(buf);
    sdmmc_host_deinit();
}

static const char *cmd_sd(int argc, char **argv)
{
    const char *what = argc > 1 ? argv[1] : "info";
    if (!strcmp(what, "mount")) {                       /* retry: after a card swap or a failed boot */
        if (sdcard_card()) return "already mounted";
        sdcard_set_width(arg_int(argc, argv, 2, 4));
        esp_err_t e = sdcard_mount();
        return e == ESP_OK ? NULL : esp_err_to_name(e);
    }
    if (!strcmp(what, "pins")) {                        /* each SD line: pulled up, then down */
        if (sdcard_card()) return "unmounted only: the SD driver owns the pins";
        static const struct { const char *n; int pin; } L[] = {
            { "CLK", BOARD_SD_PIN_CLK }, { "CMD", BOARD_SD_PIN_CMD }, { "D0", BOARD_SD_PIN_D0 },
            { "D1", BOARD_SD_PIN_D1 }, { "D2", BOARD_SD_PIN_D2 }, { "D3", BOARD_SD_PIN_D3 } };
        for (size_t i = 0; i < sizeof L / sizeof L[0]; i++) {
            gpio_reset_pin(L[i].pin);
            gpio_set_direction(L[i].pin, GPIO_MODE_INPUT);
            gpio_set_pull_mode(L[i].pin, GPIO_PULLUP_ONLY);
            vTaskDelay(pdMS_TO_TICKS(5));
            int up = gpio_get_level(L[i].pin);
            gpio_set_pull_mode(L[i].pin, GPIO_PULLDOWN_ONLY);
            vTaskDelay(pdMS_TO_TICKS(5));
            int down = gpio_get_level(L[i].pin);
            gpio_set_pull_mode(L[i].pin, GPIO_PULLUP_ONLY);
            printf("%-3s GPIO%-2d  pull-up reads %d  pull-down reads %d  -> %s\n", L[i].n, L[i].pin, up, down,
                   up && !down ? "floating (nothing drives it)" : up && down ? "held high (external pull-up or the card)"
                   : !up && !down ? "held LOW" : "odd");
        }
        return NULL;
    }
    if (!strcmp(what, "probe")) {
        if (sdcard_card()) return "unmounted only";
        static sd_job_t pj;
        pj = (sd_job_t){ .what = 4 };
        pj.done = xSemaphoreCreateBinary();
        if (!pj.done || xTaskCreate(sd_job, "sdtest", 6144, &pj, 3, NULL) != pdPASS) return "out of memory";
        xSemaphoreTake(pj.done, portMAX_DELAY);
        vSemaphoreDelete(pj.done);
        return NULL;
    }
    if (!strcmp(what, "last")) {                        /* the last USB drive session */
        usbdisk_stats_t u = usbdisk_last_stats();
        if (!u.valid) return "no USB drive session since power-on";
        printf("card %u kHz %u-bit  computer mounts %u  not-ready answers %u\n",
               (unsigned)u.card_khz, (unsigned)u.card_width, (unsigned)u.mounts, (unsigned)u.unready);
        printf("reads  %u (%u sectors)  errors %u  avg %.1f ms  max %.1f ms  %.0f KB/s while reading\n",
               (unsigned)u.reads, (unsigned)u.read_sectors, (unsigned)u.read_errs,
               u.reads ? u.read_us / 1e3 / u.reads : 0.0, u.read_max_us / 1e3,
               u.read_us ? u.read_sectors * 512.0 / 1024 / (u.read_us / 1e6) : 0.0);
        printf("writes %u (%u sectors)  errors %u  avg %.1f ms  max %.1f ms  %.0f KB/s while writing\n",
               (unsigned)u.writes, (unsigned)u.write_sectors, (unsigned)u.write_errs,
               u.writes ? u.write_us / 1e3 / u.writes : 0.0, u.write_max_us / 1e3,
               u.write_us ? u.write_sectors * 512.0 / 1024 / (u.write_us / 1e6) : 0.0);
        if (u.read_errs || u.write_errs)
            printf("last error %s at sector %u\n", esp_err_to_name(u.last_err_code), (unsigned)u.last_err_lba);
        return NULL;
    }
    if (!sdcard_card()) return "no SD card mounted (try sd mount)";
    static sd_job_t j;
    j = (sd_job_t){ .err = NULL };
    if (!strcmp(what, "info")) j.what = 0;
    else if (!strcmp(what, "read")) { j.what = 1; j.kb = arg_int(argc, argv, 2, 4); j.mb = arg_int(argc, argv, 3, 4); }
    else if (!strcmp(what, "tail")) j.what = 3;
    else if (!strcmp(what, "write")) { j.what = 2; j.mb = arg_int(argc, argv, 2, 2); }
    else return "sd <info|mount|last|tail|read [KB per command] [MB]|write [MB]>";
    if ((j.what == 1 || j.what == 2) && (j.mb < 1 || j.mb > 64 || (j.what == 1 && (j.kb < 1 || j.kb > 64)))) return "KB 1..64, MB 1..64";
    j.done = xSemaphoreCreateBinary();
    if (!j.done) return "out of memory";
    if (xTaskCreate(sd_job, "sdtest", 6144, &j, 3, NULL) != pdPASS) { vSemaphoreDelete(j.done); return "out of memory"; }
    xSemaphoreTake(j.done, portMAX_DELAY);
    vSemaphoreDelete(j.done);
    return j.err;
}

static const char *cmd_help(int argc, char **argv);
static const char *cmd_bench(int argc, char **argv);

typedef struct { const char *name, *args, *help; const char *(*fn)(int argc, char **argv); } cmd_t;
static const cmd_t CMDS[] = {
    { "help",   "",                    "this list",                                         cmd_help },
    { "info",   "",                    "firmware, uptime, screen, battery",                 cmd_info },
    { "settings", "",                  "the saved settings",                                cmd_settings },
    { "mem",    "",                    "heap: internal, DMA, PSRAM; LVGL stack left",       cmd_mem },
    { "tasks",  "",                    "tasks: state, priority, core, least free stack",    cmd_tasks },
    { "top",    "[ms]",                "tasks with CPU % over a window (2000)",             cmd_top },
    { "perf",   "[ms]",                "fps, pixels, CPU of lvgl/app/idle over a window",   cmd_perf },
#if LV_USE_PROFILER_BUILTIN
    { "lvprof", "start|stop",          "LVGL's built-in profiler: stop prints the trace", cmd_lvprof },
#endif
    { "refr",   "[full] [n]",          "time drawing the screen now (full: all of it), n times", cmd_refr },
    { "view",   "",                    "what is on screen",                                 cmd_view },
    { "radar",  "[ac|apt|prof|zoom|set|bg|help]", "in the radar: its state, what is on it, profiling (radar help)", radar_console },
    { "knob",   "<n> [ms]",            "turn n detents (- = counter-clockwise), 80 ms apart", cmd_knob },
    { "tap",    "[x y]",               "tap (centre: 180 180)",                             cmd_tap },
    { "press",  "[x y] [ms]",          "press and hold (800 ms: opens the menu)",           cmd_press },
    { "hold",   "[x y] [ms]",          "press without waiting (1500 ms): check the screen meanwhile", cmd_hold },
    { "swipe",  "x1 y1 x2 y2 [ms]",    "drag from one point to another",                    cmd_swipe },
    { "touchlog", "<on|off>",          "log every touch reading and menu hover change",     cmd_touchlog },
    { "wake",   "",                    "screen on, as a knob turn would",                   cmd_wake },
    { "sleep",  "",                    "screen off now",                                    cmd_sleep },
    { "open",   "<screen>",            "home, menu, energy, car, covers, lights, device N, settings, debug, display, wifi, radar", cmd_open },
    { "wifi",   "<status|setup|on|off|tcp|selftest>", "Wi-Fi: state, start (setup = access point), stop, TCP sockets, setup page check", cmd_wifi },
    { "ota",    "[status|check|install]", "firmware slots and versions; restart into update mode (install: without asking)", ota_console },
    { "haptic", "[effect]",            "play a DRV2605 effect (1 = strong click)",          cmd_haptic },
    { "stress", "[on|off]",            "the full-screen redraw test",                       cmd_stress },
    { "log",    "<tag|*> <level>",     "log level for a tag (app: the stats line)",         cmd_log },
    { "wait",   "[ms]",                "do nothing for a while (1000)",                     cmd_wait },
    { "lcd",    "[regs|reset|init|swreset|lightsleep ms]", "panel registers; re-init; panel to defaults; light sleep", cmd_lcd },
    { "sd",     "<info|mount [1|4]|pins|probe|last|tail|read [KB] [MB]|write [MB]>", "SD card: info, raw read speed, file write check", cmd_sd },
    { "bench",  "<n> <command...>",    "run a command n times: min/avg/max ms",             cmd_bench },
    { "echo",   "<text>",              "print the text (marks a place in a log)",           cmd_echo },
    { "reboot", "",                    "restart the knob",                                  cmd_reboot },
};
#define N_CMDS (sizeof CMDS / sizeof CMDS[0])

static const char *cmd_help(int argc, char **argv)
{
    for (size_t i = 0; i < N_CMDS; i++) {
        char head[48];
        snprintf(head, sizeof head, "%s %s", CMDS[i].name, CMDS[i].args);
        printf("  %-30s %s\n", head, CMDS[i].help);
    }
    return NULL;
}

static const cmd_t *find(const char *name)
{
    for (size_t i = 0; i < N_CMDS; i++) if (!strcmp(CMDS[i].name, name)) return &CMDS[i];
    return NULL;
}

static const char *cmd_bench(int argc, char **argv)
{
    int n = arg_int(argc, argv, 1, 0);
    const cmd_t *c = argc > 2 ? find(argv[2]) : NULL;
    if (n < 1 || !c) return "bench <n> <command...>";
    if (c->fn == cmd_bench || c->fn == cmd_reboot) return "not that one";
    int64_t min = INT64_MAX, max = 0, sum = 0;
    for (int i = 0; i < n; i++) {
        int64_t t = esp_timer_get_time();
        const char *err = c->fn(argc - 2, argv + 2);
        t = esp_timer_get_time() - t;
        if (err) return err;
        if (t < min) min = t;
        if (t > max) max = t;
        sum += t;
    }
    printf("%d runs  min %.2f  avg %.2f  max %.2f ms\n", n, min / 1e3, sum / 1e3 / n, max / 1e3);
    return NULL;
}

/* -------------------------------------------------------------- the loop ---- */
static void run_line(char *line)
{
    char *argv[ARGS_MAX];
    int argc = 0;
    for (char *t = strtok(line, " \t"); t && argc < ARGS_MAX; t = strtok(NULL, " \t")) argv[argc++] = t;
    if (!argc || argv[0][0] == '#') return;
    const cmd_t *c = find(argv[0]);
    if (!c) { printf("@err %s: unknown command (try help)\n", argv[0]); return; }
    int64_t t = esp_timer_get_time();
    const char *err = c->fn(argc, argv);
    if (err) printf("@err %s: %s\n", c->name, err);
    else printf("@ok %s %lld\n", c->name, (long long)((esp_timer_get_time() - t) / 1000));
    fflush(stdout);
}

static void console_task(void *arg)
{
    char line[LINE_MAX_LEN];
    size_t n = 0;
    printf("@console ready (type help)\n");
    for (;;) {
        uint8_t ch;
        if (usb_serial_jtag_read_bytes(&ch, 1, portMAX_DELAY) <= 0) continue;
        if (ch == '\r' || ch == '\n') {
            line[n] = 0;
            n = 0;
            run_line(line);
        } else if (ch == 0x08 || ch == 0x7f) {
            if (n) n--;
        } else if (n < sizeof line - 1 && ch >= ' ') {
            line[n++] = (char)ch;
        }
    }
}

esp_err_t console_start(const console_hooks_t *hooks)
{
    s_hooks = hooks;
    usb_serial_jtag_driver_config_t cfg = { .rx_buffer_size = 256, .tx_buffer_size = 1024 };
    esp_err_t e = usb_serial_jtag_driver_install(&cfg);
    if (e != ESP_OK) return e;
    if (xTaskCreate(console_task, "console", CONSOLE_STACK_BYTES, NULL, 3, NULL) != pdPASS) {
        usb_serial_jtag_driver_uninstall();
        return ESP_ERR_NO_MEM;
    }
    /* Output through the driver too, or the two would fight over the port. With nobody
     * reading, a write waits at most 50 ms once and then drops: logging never hangs. */
    usb_serial_jtag_vfs_use_driver();
    return ESP_OK;
}
