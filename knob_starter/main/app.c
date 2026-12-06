#include "app.h"
#include <stdio.h>
#include <string.h>
#include "ui.h"
#include "targets.h"
#include "link.h"

#define SEND_EVERY_MS      150   /* at most ~7 "set" messages per second while turning */
#define ADOPT_AFTER_MS    2000   /* a state from HA replaces the knob's value once it rests */
#define DEMO_MS_PER_STEP    60   /* demo device: "actual" follows at ~17 steps/s */

static int s_sel;                /* selected device */
static int s_cmd;                /* its commanded step index (the knob's value) */
static bool s_at_limit;
static uint32_t s_last_turn_ms, s_last_send_ms, s_demo_ms;
static bool s_send_pending, s_was_connected;
static volatile int s_select_req = -1;

static int accel(uint32_t dt_ms, int steps)
{
    int k = dt_ms < 12 ? 4 : dt_ms < 30 ? 2 : 1;
    if (steps > 200) k *= steps / 100;       /* fine ranges: a fast spin still crosses them */
    return k;
}

/* --------------------------------------------------------------- screen ---- */
static void show_value(const target_t *t)
{
    char txt[24];
    target_format(t, s_cmd, true, txt, sizeof txt);
    ui_set_value(s_cmd, txt);
}

static void show_actual(const target_t *t)
{
    char txt[24] = "";
    if (t->actual >= 0) target_format(t, t->actual, true, txt, sizeof txt);
    ui_set_actual(t->actual, txt);
}

static void show_target(void)
{
    target_t *t = targets_get(s_sel);
    if (!t) return;
    if (t->actual >= 0) s_cmd = t->actual;
    if (s_cmd > target_steps(t)) s_cmd = target_steps(t);
    if (plat_lock()) {
        ui_set_target(t->name, target_steps(t));
        show_value(t);
        show_actual(t);
        plat_unlock();
    }
}

static void show_link(void)
{
    if (plat_lock()) {
        ui_set_link(!targets_from_ha() && !link_paired() ? UI_LINK_NONE
                    : link_connected() ? UI_LINK_UP : UI_LINK_DOWN);
        plat_unlock();
    }
}

void app_init(void)
{
    targets_demo();
    s_sel = 0;
    s_cmd = 0;
    show_target();
    show_link();
}

/* ------------------------------------------------------------------ knob ---- */
void app_knob(int delta, uint32_t dt_ms)
{
    bool picker = false, main = true;
    if (plat_lock()) { picker = ui_picker_open(); main = ui_main_active(); plat_unlock(); }
    if (picker) {
        plat_haptic(PLAT_TICK);
        if (plat_lock()) { ui_picker_step(delta); plat_unlock(); }
        return;
    }
    if (!main) return;                       /* settings, Wi-Fi or USB screen */

    target_t *t = targets_get(s_sel);
    if (!t) return;
    int n = target_steps(t);
    int next = s_cmd + delta * accel(dt_ms, n);
    if (next < 0) next = 0;
    if (next > n) next = n;
    if (next == s_cmd) {
        if (!s_at_limit) {                   /* pushing against an end stop: one bump */
            s_at_limit = true;
            plat_haptic(PLAT_LIMIT);
            if (plat_lock()) { ui_flash_limit(); plat_unlock(); }
        }
        return;
    }
    s_at_limit = false;
    s_cmd = next;
    s_last_turn_ms = plat_ms();
    s_send_pending = targets_from_ha();
    plat_haptic(dt_ms < 30 ? PLAT_TICK_FAST : PLAT_TICK);
    if (plat_lock()) { show_value(t); plat_unlock(); }
}

/* ---------------------------------------------------------------- picker ---- */
void app_open_picker(void)
{
    static const char *names[TARGETS_MAX];
    int n = targets_count();
    for (int i = 0; i < n; i++) names[i] = targets_get(i)->name;
    if (plat_lock()) {
        ui_open_picker(names, n, s_sel,
                       !targets_from_ha() ? (link_paired() ? "Waiting for\nHome Assistant" : "Not set up:\nhold, then Wi-Fi & setup")
                                          : NULL);
        plat_unlock();
    }
}

void app_select(int slot) { s_select_req = slot; }

/* ------------------------------------------------------------------ tick ---- */
static void demo_follow(uint32_t now)
{
    target_t *t = targets_get(0);
    if (t->actual == s_cmd) { s_demo_ms = now; return; }
    if (now - s_demo_ms < DEMO_MS_PER_STEP) return;
    s_demo_ms = now;
    t->actual += s_cmd > t->actual ? 1 : -1;
    if (plat_lock()) { show_actual(t); plat_unlock(); }
}

void app_tick(void)
{
    uint32_t now = plat_ms();

    int req = s_select_req;
    if (req >= 0) {
        s_select_req = -1;
        if (req < targets_count()) {
            s_sel = req;
            s_send_pending = false;
            s_at_limit = false;
            plat_haptic(PLAT_SELECT);
            show_target();
        }
    }

    bool up = link_connected();
    if (up != s_was_connected) {
        s_was_connected = up;
        /* a turn made while offline is dropped: by the time the link is back it is stale,
         * and the device list may have changed */
        s_send_pending = false;
        if (up) link_send("sync");           /* HA answers with the list and all states */
        show_link();
    }

    /* Under the display lock: the picker (LVGL task) reads the device names. */
    char line[LINK_LINE_MAX];
    bool refresh = false;
    bool locked = plat_lock();
    while (link_recv(line, sizeof line)) {
        int slot;
        switch (targets_apply(line, &slot)) {
        case TGT_LIST:
            if (s_sel >= targets_count()) s_sel = 0;
            s_send_pending = false;           /* meant for the old list */
            refresh = true;
            show_link();
            break;
        case TGT_DEF:
            if (slot == s_sel) refresh = true;
            break;
        case TGT_STATE:
            if (slot != s_sel || refresh) break;
            target_t *t = targets_get(slot);
            if (plat_lock()) {
                if (!s_send_pending && now - s_last_turn_ms > ADOPT_AFTER_MS && t->actual >= 0) {
                    s_cmd = t->actual;       /* changed elsewhere (app, switch, automation) */
                    show_value(t);
                }
                show_actual(t);
                plat_unlock();
            }
            break;
        default:
            break;
        }
    }
    if (locked) plat_unlock();
    if (refresh) show_target();

    if (s_send_pending && up && now - s_last_send_ms >= SEND_EVERY_MS) {
        target_t *t = targets_get(s_sel);
        char msg[32], v[16];
        target_format(t, s_cmd, false, v, sizeof v);
        snprintf(msg, sizeof msg, "set %d %s", s_sel, v);
        if (link_send(msg)) { s_send_pending = false; s_last_send_ms = now; }
    }

    if (!targets_from_ha()) demo_follow(now);
}

bool app_busy(void)
{
    target_t *t = targets_get(s_sel);
    return (s_send_pending && link_connected()) || (!targets_from_ha() && t && t->actual != s_cmd);
}
