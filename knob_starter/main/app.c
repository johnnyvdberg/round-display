/*
 * app.c — home, the dial, energy, the car, the menu, and the traffic with Home Assistant. The curtains
 * and lights screens are in group.c (app_int.h).
 */
#include "app.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_int.h"
#include "link.h"

#define RESYNC_MS (30u * 60u * 1000u)   /* on waking, a list older than this is fetched again */

int app_room;
int app_sel;
int app_cmd;
bool app_at_limit;
uint32_t app_last_turn_ms;

static int16_t *s_last;          /* last device opened in each room, -1 = none */
static int s_last_n;
static uint32_t s_next_send_ms, s_demo_ms;
static bool s_send_pending, s_was_connected;
static int s_en_page;            /* energy page (ui_en_page_t) */
static uint32_t s_energy_ms;     /* last "energy" request */
static bool s_energy_ask;        /* ask Home Assistant for the energy at the next tick */
#define ENERGY_EVERY_MS 10000    /* while an energy page is up */
#define ENERGY_STALE_MS 60000    /* on waking, if older than this */
static int s_car_page;           /* car page (ui_car_page_t) */
static uint32_t s_car_ms;        /* last "car" request */
static bool s_car_ask;           /* ask Home Assistant for the car at the next tick */
static bool s_wish_due;          /* "wish <s_wish>" waits to go out */
static int s_wish;
#define CAR_EVERY_MS 10000       /* while a car page is up */
#define CAR_STALE_MS 60000       /* on waking, if older than this */
/* For the Home Assistant integration (blueprints ignore these): "hello <version> <protocol>"
 * when the link comes up, "sleep" and "wake" with the screen (it holds its news while the
 * screen is off and sends it all at the wake), "bat <soc> <ext> <charging>" when it changes. */
static bool s_hello_due;
static bool s_screen_on = true;
static int s_screen_sent = -1;   /* what Home Assistant was told, -1 = nothing yet */
static int s_bat_sent[3] = { -1, -1, -1 };
#define BAT_ASLEEP_STEP 5        /* screen off: the battery goes out every 5 %, not every 1 % */
static uint32_t s_sync_ms;       /* last "sync" */
static bool s_sync_ask;          /* ask for the whole list at the next tick */
static bool s_version_ok;        /* this sync started with our TARGETS_PROTOCOL */
static bool s_mismatch;          /* the blueprint doesn't go with this firmware */
static bool s_demo;              /* Debug > Demo mode (app_set_demo) */
static int s_demo_want = -1;     /* from another task: applied in app_tick */
/* Home Assistant runs the blueprint in parallel, so two "set"s to one device close together
 * may be carried out in either order. Per slot: the value last sent, and whether another went
 * to it just before; once the slot rests, that value goes out once more. */
typedef struct { char val[12]; uint32_t ms; bool due; } repeat_t;
static repeat_t *s_rep;          /* s_rep_n entries, grown with the list */
static int s_rep_n;
static void repeat_forget(void) { if (s_rep) memset(s_rep, 0, (size_t)s_rep_n * sizeof *s_rep); }
static uint32_t s_stale_seq;     /* requests before this one name slots of an older list */

/* ------------------------------------------------------------- requests ----
 * The ui callbacks run in the LVGL task; they hand their requests to the app task through this
 * ring (one writer, one reader), so nothing of the app's state is touched from two tasks. */
#define REQ_TAP   1000           /* else: a slot or an APP_MENU_* id */
#define REQ_RING  2000           /* + k: a tap on ring k */
#define REQ_BACK  3000           /* a long press away from home */
#define REQ_MENU  (-6)           /* a long press: build the menu */
#define REQ_HOME  (-7)           /* the serial console: back to the room */
#define REQ_WISH  (-10)          /* the bell: switch the charge wish */
#define REQ_SWIPE_L (-11)        /* a swipe to the left: the next room */
#define REQ_SWIPE_R (-12)
#define REQ_Q     8

static volatile int s_req_q[REQ_Q];
static uint32_t s_req_in, s_req_out;     /* written by the LVGL task / the app task */

static void req_post(int r)
{
    uint32_t in = __atomic_load_n(&s_req_in, __ATOMIC_RELAXED);
    if (in - __atomic_load_n(&s_req_out, __ATOMIC_ACQUIRE) >= REQ_Q) return;   /* full: dropped */
    s_req_q[in % REQ_Q] = r;
    __atomic_store_n(&s_req_in, in + 1, __ATOMIC_RELEASE);
    plat_poke();
}

static bool req_take(int *r, uint32_t *seq)
{
    uint32_t out = __atomic_load_n(&s_req_out, __ATOMIC_RELAXED);
    if (out == __atomic_load_n(&s_req_in, __ATOMIC_ACQUIRE)) return false;
    *r = s_req_q[out % REQ_Q];
    *seq = out;
    __atomic_store_n(&s_req_out, out + 1, __ATOMIC_RELEASE);
    return true;
}

/* ------------------------------------------------------------- helpers ---- */
/* ---------------------------------------------------------- acceleration ----
 * Slow turns move one step per detent, so a value can be set exactly. Faster, each detent moves
 * more, growing smoothly with the speed, up to a gain at which a fast spin of FEEL_ACC_SPAN
 * detents crosses the whole range, however fine it is. The speed is the average over the last
 * few detents in one direction: one gap alone jitters. A reversal or a pause starts afresh, so
 * correcting an overshoot is precise again. Lists (scenes, presets, pages, menus) don't use it:
 * one item per detent. */
static uint16_t s_acc_dt[ACCEL_WINDOW];      /* the last gaps between detents, newest first */
static int s_acc_n, s_acc_dir;

static float accel_rate(int delta, uint32_t dt_ms)   /* detents per second */
{
    int dir = delta > 0 ? 1 : -1;
    if (dir != s_acc_dir || dt_ms >= feel_get(FEEL_ACC_PAUSE)) {   /* reversed or paused: this one is slow */
        s_acc_dir = dir;
        s_acc_n = 0;
        return 0;
    }
    for (int i = MIN2(s_acc_n, ACCEL_WINDOW - 1); i > 0; i--) s_acc_dt[i] = s_acc_dt[i - 1];
    s_acc_dt[0] = (uint16_t)MAX2(dt_ms, 1u);
    if (s_acc_n < ACCEL_WINDOW) s_acc_n++;
    if (s_acc_n < 2) return 0;               /* one gap is no speed yet: a flick stays exact */
    uint32_t sum = 0;
    for (int i = 0; i < s_acc_n; i++) sum += s_acc_dt[i];
    return 1000.0f * (float)s_acc_n / (float)sum;
}

static float s_acc_rate;

float app_accel_rate(void) { return s_acc_rate; }

/* the tunables: Settings > Knob feel (feel.h) */
int app_accel(int delta, uint32_t dt_ms, int steps)
{
    float rate = s_acc_rate = accel_rate(delta, dt_ms);
    int span = feel_get(FEEL_ACC_SPAN);
    float slow = feel_get(FEEL_ACC_FROM), fast = MAX2((float)feel_get(FEEL_ACC_FULL), slow + 1.0f);
    float top = span ? MAX2(1.0f, (float)steps / (float)span) : 1.0f;   /* span 0: off */
    if (rate <= slow || top <= 1.0f) return 1;
    float f = MIN2(1.0f, (rate - slow) / (fast - slow));
    return (int)(1.0f + (top - 1.0f) * f * f + 0.5f);   /* gentle at first, steeper towards fast */
}

/* the first turn into an end: the end-stop; every turn after it: a soft bump, so the knob
 * doesn't feel dead */
void app_hit_limit(void)
{
    plat_haptic(app_at_limit ? PLAT_LIMIT_AGAIN : PLAT_LIMIT);
    app_at_limit = true;
}

plat_haptic_t app_tick_feel(uint32_t dt_ms)
{
    return dt_ms < 30 ? PLAT_TICK_FAST : dt_ms < 60 ? PLAT_TICK_MED : PLAT_TICK;
}

bool app_passes(int from, int to, int mark)
{
    return from < to ? from < mark && mark <= to : to <= mark && mark < from;
}

static int floor_div(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

/* landmarks on a device's range, where the knob clicks harder: a whole degree on a climate
 * device with half steps, a cover's presets, half way on other percentages. Ends don't count:
 * they have the end-stop. */
static bool crosses_mark(const target_t *t, int from_idx, int to_idx)
{
    int a = target_value(t, from_idx), b = target_value(t, to_idx);
    if (t->max <= t->min || target_steps(t) < 4) return false;   /* every step is a landmark */
    if (to_idx <= 0 || to_idx >= target_steps(t)) return false;  /* the ends have the end-stop */
    if (t->dom == DOM_CLIMATE)
        return t->step < 10 && (a < b ? floor_div(b, 10) > floor_div(a, 10)
                                      : floor_div(-a, 10) < floor_div(-b, 10));
    if (t->dom == DOM_COVER && targets_preset_count() > 0) {
        for (int k = 0; k < targets_preset_count(); k++) {
            int p = target_preset_pos(t, k);
            if (p > 0 && p < 100 && app_passes(a, b, t->min + (t->max - t->min) * p / 100)) return true;
        }
        return false;
    }
    if (strcmp(t->unit, "%") && t->dom != DOM_LIGHT && t->dom != DOM_COVER) return false;
    return app_passes(a, b, (t->min + t->max) / 2);
}

ui_view_t app_view(void)
{
    ui_view_t v = UI_VIEW_OTHER;
    if (plat_lock()) { v = ui_view(); plat_unlock(); }
    return v;
}

/* scenes belong to their room's lights: not devices of their own on any screen or list */
static bool is_device(const target_t *t) { return t->dom != DOM_SCENE; }

void app_remember(int slot)
{
    const target_t *t = targets_get(slot);
    if (t && t->room >= 0 && t->room < s_last_n) s_last[t->room] = (int16_t)slot;
}

/* a new device list: per-room and per-slot state sized for it */
static void list_changed(void)
{
    int n = MAX2(targets_count(), 1);
    if (n > s_last_n) {
        int16_t *l = realloc(s_last, (size_t)n * sizeof *l);
        if (l) { s_last = l; s_last_n = n; }
    }
    for (int i = 0; i < s_last_n; i++) s_last[i] = -1;
    if (n > s_rep_n) {
        repeat_t *r = realloc(s_rep, (size_t)n * sizeof *r);
        if (r) { s_rep = r; s_rep_n = n; }
    }
    repeat_forget();
    group_list(targets_count());
}

/* ------------------------------------------------------------ sending ---- */
bool app_may_send(uint32_t now) { return (int32_t)(now - s_next_send_ms) >= 0; }

bool app_settled(int dom, uint32_t now, uint32_t last_turn_ms)
{
    return now - last_turn_ms >= feel_get(dom == DOM_COVER ? FEEL_COVER_SETTLE : FEEL_SETTLE);
}

/* one message to Home Assistant; the next waits SEND_EVERY_MS, longer after several lights */
static uint32_t send_gap(int lights) { return (uint32_t)MAX2(SEND_EVERY_MS, lights * LIGHT_GAP_MS); }

/* "set 0,1,2 40": each slot's value and time; due if it had another a moment ago */
static void repeat_note(const char *msg, uint32_t now)
{
    const char *v = strrchr(msg, ' ');
    if (!v) return;
    for (const char *p = msg + 4; p < v;) {
        int slot = 0;
        bool digits = false;
        while (*p >= '0' && *p <= '9') { slot = slot * 10 + (*p++ - '0'); digits = true; }
        if (digits && slot < s_rep_n) {
            repeat_t *r = &s_rep[slot];
            r->due = r->val[0] && now - r->ms < REPEAT_AFTER_MS;
            copy_utf8(r->val, v + 1, sizeof r->val);
            r->ms = now;
        }
        if (*p == ',') p++; else break;
    }
}

/* Due slots that rested REPEAT_AFTER_MS, the same value and kind in one message, paced like
 * the first time. True if one went out. */
static bool repeat_send(uint32_t now)
{
    int first = -1;
    for (int i = 0; i < s_rep_n && i < targets_count(); i++) {
        repeat_t *r = &s_rep[i];
        if (!r->val[0] || now - r->ms < REPEAT_AFTER_MS) continue;
        if (r->due) { if (first < 0) first = i; }
        else r->val[0] = 0;                      /* a single set: nothing to repair */
    }
    if (first < 0) return false;
    const target_t *t = targets_get(first);
    char msg[LINK_LINE_MAX];
    size_t len = (size_t)snprintf(msg, sizeof msg, "set %d", first);
    int lights = t->dom == DOM_LIGHT;
    int n = MIN2(s_rep_n, targets_count()), end = first + 1;
    for (; end < n && len + 24 < sizeof msg; end++) {
        repeat_t *r = &s_rep[end];
        int i = end;
        if (!r->due || now - r->ms < REPEAT_AFTER_MS || strcmp(r->val, s_rep[first].val)
            || targets_get(i)->dom != t->dom) continue;
        len += (size_t)snprintf(msg + len, sizeof msg - len, ",%d", i);
        lights += t->dom == DOM_LIGHT;
    }
    snprintf(msg + len, sizeof msg - len, " %s", s_rep[first].val);
    if (!link_send(msg)) return false;
    s_next_send_ms = now + send_gap(lights);
    for (int i = first + 1; i < end; i++)        /* the ones in msg */
        if (s_rep[i].due && now - s_rep[i].ms >= REPEAT_AFTER_MS && !strcmp(s_rep[i].val, s_rep[first].val)
            && targets_get(i)->dom == t->dom) s_rep[i] = (repeat_t){ 0 };
    s_rep[first] = (repeat_t){ 0 };
    return true;
}


/* demo mode: what would change a device or ask for the list (sync, set, energy, car, wish) */
static bool demo_kept(const char *msg)
{
    static const char *const WORDS[] = { "set ", "sync", "energy", "car", "wish " };
    for (size_t i = 0; i < sizeof WORDS / sizeof WORDS[0]; i++)
        if (!strncmp(msg, WORDS[i], strlen(WORDS[i]))) return true;
    return false;
}

/* one message that doesn't wait for the pace, nor delays what comes after it */
static bool send_unpaced(const char *msg)
{
    uint32_t next = s_next_send_ms;
    if (!app_send(msg, 0)) return false;
    s_next_send_ms = next;
    return true;
}

bool app_send(const char *msg, int lights)
{
    if (s_demo && demo_kept(msg)) return true;   /* as if sent: the demo answers itself */
    if (!link_send(msg)) return false;
    uint32_t now = plat_ms();
    s_next_send_ms = now + send_gap(lights);
    if (strncmp(msg, "set ", 4) == 0) repeat_note(msg, now);
    return true;
}

/* ------------------------------------------------------------ wording ---- */
const app_kind_t APP_KIND[DOM_COUNT] = {
    [DOM_OTHER]   = { UI_ICON_OTHER,   NULL,       NULL },      /* no group: a row each */
    [DOM_LIGHT]   = { UI_ICON_LIGHT,   "Lights",   "on" },
    [DOM_COVER]   = { UI_ICON_COVER,   "Curtains", "open" },
    [DOM_FAN]     = { UI_ICON_FAN,     "Fans",     "on" },
    [DOM_MEDIA]   = { UI_ICON_MEDIA,   "Speakers", "playing" },
    [DOM_CLIMATE] = { UI_ICON_CLIMATE, "Heating",  "on" },
    [DOM_NUMBER]  = { UI_ICON_NUMBER,  NULL,       NULL },
};

static int shown_index(int slot, const target_t *t) { return slot == app_sel ? app_cmd : t->actual; }

const char *app_cover_word(const target_t *t)
{
    if (t->state[0] && strcmp(t->state, "open") && strcmp(t->state, "closed")) return t->state;  /* opening */
    return target_is_on(t) ? "open" : "closed";
}

static void climate_sub(const target_t *t, int index, char *buf, size_t n)
{
    char v[16];
    target_format_tenths(target_value(t, index), t->unit, v, sizeof v);
    if (!strcmp(t->state, "heating") || !strcmp(t->state, "cooling") || !strcmp(t->state, "drying"))
        snprintf(buf, n, "%s to %s", t->state, v);
    else if (!strcmp(t->state, "off"))
        snprintf(buf, n, "off");
    else
        snprintf(buf, n, "set to %s", v);
}

/* The line under a device's number when nothing is moving. brief: for the menu's middle,
 * without the room temperature. */
static void state_word(const target_t *t, bool brief, char *buf, size_t n)
{
    char v[16];
    switch (t->dom) {
    case DOM_LIGHT:
    case DOM_FAN:   snprintf(buf, n, "%s", target_is_on(t) ? "" : "off"); break;
    case DOM_COVER: snprintf(buf, n, "%s", app_cover_word(t)); break;
    case DOM_CLIMATE:
        if (!brief && t->has_current) {
            target_format_tenths(t->current, t->unit, v, sizeof v);
            if (t->state[0] && strcmp(t->state, "idle")) snprintf(buf, n, "%s \xC2\xB7 room %s", t->state, v);
            else snprintf(buf, n, "room %s", v);
            break;
        }
        /* fall through */
    default:        snprintf(buf, n, "%s", t->state); break;
    }
}

/* "1 of 3 on", "2 of 3 open": home's rows and the menu's group items */
void app_count_text(int on, int n, int dom, char *buf, size_t size)
{
    char t[40];
    snprintf(t, sizeof t, "%d of %d %s", on, n, APP_KIND[dom].on);
    copy_utf8(buf, t, size);
}

/* ------------------------------------------------------------ home ---- */
/* The covers (ui.h): the room's lights, thermostat, curtains and each of its other devices,
 * then Energy, the car, the radar and the settings. The knob turns through them, round and
 * round; a tap opens the category, and coming back from it lands on its cover again. A swipe
 * sideways changes the room, on the same kind of cover if the new room has one. */
typedef enum { COV_LIGHTS, COV_CLIMATE, COV_CURTAINS, COV_DEVICE, COV_ENERGY, COV_CAR, COV_RADAR,
               COV_KNOB } cov_kind_t;
typedef struct { uint8_t kind; int16_t slot; } cov_t;   /* slot: the device, COV_CLIMATE and COV_DEVICE */
#define COVERS_MAX 32
static cov_t s_cov[COVERS_MAX];
static int s_cov_n;
static cov_t s_cov_cur = { COV_LIGHTS, -1 };   /* the one home shows: kept by kind */

static void energy_item(ui_menu_item_t *it);
static void energy_get(ui_energy_t *e);
static void car_item(ui_menu_item_t *it);
static void car_get(ui_car_t *c);
static void car_flag(const ui_car_t *k, char *buf, size_t n);
static void car_quiet(const ui_car_t *k, char *buf, size_t n);
static void open_energy(void);
static void open_car(void);
static void car_refresh(void);

/* the room's thermostat: its first climate device with a room temperature */
static int room_thermostat(int room)
{
    for (int i = 0; i < targets_count(); i++) {
        const target_t *t = targets_get(i);
        if (t->room == room && t->dom == DOM_CLIMATE && t->has_current) return i;
    }
    return -1;
}

static void covers_build(void)
{
    int n = targets_count(), therm = room_thermostat(app_room);
    bool lights = false, curtains = false;
    for (int i = 0; i < n; i++) {
        const target_t *t = targets_get(i);
        if (t->room != app_room) continue;
        lights |= t->dom == DOM_LIGHT;
        curtains |= t->dom == DOM_COVER;
    }
    s_cov_n = 0;
    if (lights) s_cov[s_cov_n++] = (cov_t){ COV_LIGHTS, -1 };
    if (therm >= 0) s_cov[s_cov_n++] = (cov_t){ COV_CLIMATE, (int16_t)therm };
    if (curtains) s_cov[s_cov_n++] = (cov_t){ COV_CURTAINS, -1 };
    for (int i = 0; i < n && s_cov_n < COVERS_MAX - 4; i++) {    /* room for the house's four */
        const target_t *t = targets_get(i);
        if (t->room != app_room || !is_device(t) || i == therm || t->dom == DOM_LIGHT || t->dom == DOM_COVER)
            continue;
        s_cov[s_cov_n++] = (cov_t){ COV_DEVICE, (int16_t)i };
    }
    if (targets_has_energy()) s_cov[s_cov_n++] = (cov_t){ COV_ENERGY, -1 };
    if (targets_has_car()) s_cov[s_cov_n++] = (cov_t){ COV_CAR, -1 };
    s_cov[s_cov_n++] = (cov_t){ COV_RADAR, -1 };
    s_cov[s_cov_n++] = (cov_t){ COV_KNOB, -1 };
}

/* where s_cov_cur is now: the same device, else the same kind, else the first */
static int cover_at(void)
{
    for (int i = 0; i < s_cov_n; i++)
        if (s_cov[i].kind == s_cov_cur.kind && (s_cov_cur.kind != COV_DEVICE || s_cov[i].slot == s_cov_cur.slot))
            return i;
    for (int i = 0; i < s_cov_n; i++) if (s_cov[i].kind == s_cov_cur.kind) return i;
    return 0;
}

/* coming back from a category lands on its cover */
static void cover_follow(int kind, int slot) { s_cov_cur = (cov_t){ (uint8_t)kind, (int16_t)slot }; }

static void cover_follow_device(int slot)
{
    const target_t *t = targets_get(slot);
    if (!t) return;
    if (t->dom == DOM_LIGHT || t->dom == DOM_SCENE) cover_follow(COV_LIGHTS, -1);
    else if (t->dom == DOM_COVER) cover_follow(COV_CURTAINS, -1);
    else if (slot == room_thermostat(t->room)) cover_follow(COV_CLIMATE, slot);
    else cover_follow(COV_DEVICE, slot);
}

static const char *room_name(int room)
{
    for (int i = 0; i < targets_count(); i++) {
        const target_t *t = targets_get(i);
        if (t->room == room && t->area[0]) return t->area;
    }
    return "";
}

static void cover_title(ui_cover_t *c, const char *what)
{
    char buf[80];
    const char *room = targets_rooms_shown() ? room_name(app_room) : "";
    if (room[0]) snprintf(buf, sizeof buf, "%s \xC2\xB7 %s", room, what);
    else snprintf(buf, sizeof buf, "%s", what);
    copy_utf8(c->title, buf, sizeof c->title);
}

static int permille(int v, int lo, int hi)
{
    if (hi <= lo) return 0;
    return MAX2(0, MIN2(1000, (v - lo) * 1000 / (hi - lo)));
}

static void cover_fill(const cov_t *cv, ui_cover_t *c)
{
    memset(c, 0, sizeof *c);
    c->look = UI_COVER_RING;
    c->mark = -1;
    ui_menu_item_t it;
    switch (cv->kind) {
    case COV_LIGHTS:
    case COV_CURTAINS: {
        int dom = cv->kind == COV_LIGHTS ? DOM_LIGHT : DOM_COVER;
        group_menu_item(dom, &it);           /* "60" "%" "3 of 4 on", or "Off" / "Closed" */
        cover_title(c, it.label);
        copy_utf8(c->value, it.value, sizeof c->value);
        copy_utf8(c->unit, it.unit, sizeof c->unit);
        copy_utf8(c->line, it.state, sizeof c->line);
        if (!c->line[0] && !it.unit[0] && !strcmp(it.label, APP_KIND[dom].group))   /* all of them */
            copy_utf8(c->line, dom == DOM_LIGHT ? "all off" : "all closed", sizeof c->line);
        if (it.unit[0] == '%') c->on = (int16_t)MIN2(1000, atoi(it.value) * 10);
        c->line_color = c->on > 0 ? UI_LINE_ACCENT : UI_LINE_MUTED;
        break;
    }
    case COV_CLIMATE: {
        const target_t *t = targets_get(cv->slot);
        cover_title(c, "Climate");
        target_format_tenths(t->current, "", c->value, sizeof c->value);
        copy_utf8(c->unit, t->unit, sizeof c->unit);
        int idx = shown_index(cv->slot, t);
        if (idx >= 0) {
            climate_sub(t, idx, c->line, sizeof c->line);
            c->mark = (int16_t)permille(target_value(t, idx), t->min, t->max);
        }
        bool heating = !strcmp(t->state, "heating");
        c->on = (int16_t)permille(t->current, t->min, t->max);
        c->limit = heating;
        c->line_color = heating ? UI_LINE_LIMIT : !strcmp(t->state, "off") ? UI_LINE_MUTED : UI_LINE_ACCENT;
        break;
    }
    case COV_DEVICE: {
        const target_t *t = targets_get(cv->slot);
        cover_title(c, target_short_name(t));
        int idx = shown_index(cv->slot, t);
        if (idx >= 0) {
            target_format(t, idx, false, c->value, sizeof c->value);
            copy_utf8(c->unit, t->unit, sizeof c->unit);
            c->on = (int16_t)(target_steps(t) > 0 ? idx * 1000 / target_steps(t) : 0);
        } else {
            copy_utf8(c->value, "-", sizeof c->value);
        }
        state_word(t, false, c->line, sizeof c->line);
        c->line_color = target_is_on(t) ? UI_LINE_ACCENT : UI_LINE_MUTED;
        break;
    }
    case COV_ENERGY: {
        ui_energy_t e;
        energy_item(&it);                    /* what the house uses now, "from the grid" */
        energy_get(&e);
        copy_utf8(c->title, "Energy", sizeof c->title);
        copy_utf8(c->value, it.value, sizeof c->value);
        copy_utf8(c->unit, it.unit[0] == ' ' ? it.unit + 1 : it.unit, sizeof c->unit);
        copy_utf8(c->line, it.state, sizeof c->line);
        if (e.has_power && e.has_solar && e.home > 0) c->on = (int16_t)MIN2(1000, e.solar * 1000 / e.home);
        c->line_color = c->on > 0 ? UI_LINE_ACCENT : UI_LINE_MUTED;
        break;
    }
    case COV_CAR: {
        ui_car_t k;
        car_item(&it);                       /* "Car" 64 %, or "Chargers" 2 free */
        car_get(&k);
        copy_utf8(c->title, it.label, sizeof c->title);
        copy_utf8(c->value, it.value[0] ? it.value : "-", sizeof c->value);
        copy_utf8(c->unit, it.unit[0] == ' ' ? it.unit + 1 : it.unit, sizeof c->unit);
        copy_utf8(c->line, k.has_battery && k.line[0] ? k.line : it.state, sizeof c->line);
        c->line_color = k.charging ? UI_LINE_ACCENT : UI_LINE_MUTED;
        if (k.has_battery) {                 /* bright to the charge, dim to the limit, as inside */
            c->on = (int16_t)(k.battery * 10);
            c->dim = (int16_t)(k.has_limit ? k.limit * 10 : 0);
            if (k.has_range) {               /* the range leads; the charge goes under it */
                snprintf(c->value, sizeof c->value, "%d", k.range);
                copy_utf8(c->unit, "km", sizeof c->unit);
                if (!k.charging)
                    snprintf(c->line, sizeof c->line, "%d %%%s%s", k.battery, k.state[0] ? " \xC2\xB7 " : "", k.state);
            }
            if (k.charging) {                /* the stretch to the limit pulses, the limit white */
                c->pulse = k.has_limit && k.limit > k.battery;
                c->mark = (int16_t)(k.has_limit ? k.limit * 10 : -1);
                if (k.has_range && k.has_limit) snprintf(c->sub, sizeof c->sub, "%d %% \xE2\x86\x92 %d %%", k.battery, k.limit);
                else if (k.has_range) snprintf(c->sub, sizeof c->sub, "%d %%", k.battery);
            }
        }
        if (!k.charging) car_quiet(&k, c->sub, sizeof c->sub);   /* "Locked · 18° inside" */
        car_flag(&k, c->flag, sizeof c->flag);                    /* "Unlocked · trunk open" */
        break;
    }
    case COV_RADAR:
        c->look = UI_COVER_RADAR;
        copy_utf8(c->title, "Radar", sizeof c->title);
        copy_utf8(c->sub, "\xC2\xA9 OpenStreetMap", sizeof c->sub);   /* the picture is its map */
        break;
    default: {                               /* COV_KNOB: ui.c adds the battery and Debug */
        char buf[40];
        c->look = UI_COVER_KNOB;
        copy_utf8(c->title, "Settings", sizeof c->title);
        snprintf(buf, sizeof buf, "Firmware %s", plat_version());
        copy_utf8(c->line, buf, sizeof c->line);
        break;
    }
    }
}

/* The cover's data; ui.c keeps it while a category, the dial or the menu is up. */
/* ------------------------------------------------------- cold boot, demo ----
 * The last list from Home Assistant is kept (plat_list_save) once it is complete, and only
 * when its layout changed: a cold boot shows the same rooms and covers at once, the devices'
 * states unknown until the link is up and the sync fills them in. Demo mode shows the demo
 * rooms instead and keeps Home Assistant out of it: its lines are ignored, and nothing that
 * would change a device, or ask for one, goes out. */
static uint32_t s_list_hash;                 /* of the list kept, 0 = none */

void app_set_demo(bool on) { __atomic_store_n(&s_demo_want, on ? 1 : 0, __ATOMIC_RELEASE); plat_poke(); }
bool app_demo(void) { int w = __atomic_load_n(&s_demo_want, __ATOMIC_ACQUIRE); return w >= 0 ? w : s_demo; }

static bool list_restore(void)               /* the kept list, if any: true if shown */
{
    char *buf = malloc(PLAT_LIST_MAX);
    if (!buf) return false;
    size_t n = plat_list_load(buf, PLAT_LIST_MAX);
    bool ok = n && targets_restore(buf, n);
    if (ok) targets_snapshot(buf, PLAT_LIST_MAX, &s_list_hash);
    free(buf);
    return ok;
}

static void list_keep(void)                  /* a list from Home Assistant is complete */
{
    if (s_demo || !targets_from_ha()) return;
    char *buf = malloc(PLAT_LIST_MAX);
    if (!buf) return;
    uint32_t h = 0;
    size_t n = targets_snapshot(buf, PLAT_LIST_MAX, &h);
    if (h != s_list_hash || !n) {
        if (plat_list_save(buf, n)) s_list_hash = n ? h : 0;   /* too big: none kept, demo next boot */
    }
    free(buf);
}

/* A new list arrives a few lines at a time: rooms, then their devices, energy and the car last.
 * Home keeps what it showed until the list is complete (no line for LIST_QUIET_MS), then
 * changes once, rather than counting its covers up as they come in. */
static bool s_list_loading, s_home_held;
static uint32_t s_list_start_ms, s_list_line_ms;

void app_refresh_home(void)
{
    static ui_cover_t c;
    if (s_list_loading) { s_home_held = true; return; }
    if (app_room >= targets_room_count()) app_room = 0;
    covers_build();
    int at = cover_at();
    s_cov_cur = s_cov[at];
    cover_fill(&s_cov_cur, &c);
    c.dots = (uint8_t)s_cov_n;
    c.dot = (uint8_t)at;
    if (plat_lock()) { ui_set_cover(&c); plat_unlock(); }
}

static void show_home(void)
{
    app_refresh_home();
    car_refresh();
    if (plat_lock()) { ui_show_home(); plat_unlock(); }
}

/* the knob on home: the next cover, round and round; Energy and the car are asked for afresh */
static void cover_turn(int delta)
{
    covers_build();
    if (s_cov_n < 2) {
        plat_haptic(PLAT_LIMIT_AGAIN);
        return;
    }
    app_at_limit = false;
    s_cov_cur = s_cov[(cover_at() + (delta > 0 ? 1 : s_cov_n - 1)) % s_cov_n];
    uint32_t now = plat_ms();
    if (s_cov_cur.kind == COV_ENERGY && now - s_energy_ms > ENERGY_EVERY_MS) s_energy_ask = true;
    if (s_cov_cur.kind == COV_CAR && now - s_car_ms > CAR_EVERY_MS) s_car_ask = true;
    plat_haptic(PLAT_NAV);
    app_refresh_home();
}

/* a tap on home: into the cover's category */
static void open_device(int slot);
static void cover_open(void)
{
    covers_build();
    cov_t cv = s_cov[cover_at()];
    switch (cv.kind) {
    case COV_LIGHTS:   plat_haptic(PLAT_SELECT); group_open(DOM_LIGHT, app_room, -1); break;
    case COV_CURTAINS: plat_haptic(PLAT_SELECT); group_open(DOM_COVER, app_room, -1); break;
    case COV_CLIMATE:
    case COV_DEVICE:   plat_haptic(PLAT_SELECT); open_device(cv.slot); break;
    case COV_ENERGY:   open_energy(); break;
    case COV_CAR:      open_car(); break;
    case COV_RADAR:    plat_haptic(PLAT_SELECT); plat_radar(); break;
    default:                                 /* COV_KNOB */
        plat_haptic(PLAT_SELECT);
        if (plat_lock()) { ui_open_settings(); plat_unlock(); }
        break;
    }
}

/* a swipe on home: the next room (+1) or the one before */
static void room_swipe(int dir)
{
    int n = targets_room_count();
    if (n < 2) {
        plat_haptic(PLAT_LIMIT_AGAIN);
        return;
    }
    app_room = (app_room + (dir > 0 ? 1 : n - 1)) % n;
    if (s_cov_cur.kind >= COV_ENERGY) cover_follow(COV_LIGHTS, -1);   /* not a room's: show the room */
    plat_haptic(PLAT_NAV);
    app_refresh_home();
}

void app_home_radar(void)
{
    cover_follow(COV_RADAR, -1);
    app_refresh_home();
}

/* --------------------------------------------------------------- dial ---- */
static void show_value(const target_t *t)
{
    char txt[24];
    target_format(t, app_cmd, false, txt, sizeof txt);
    ui_set_value(app_cmd, txt);
}

static void show_actual(const target_t *t)
{
    char txt[24] = "", st[40];
    if (t->actual >= 0) target_format(t, t->actual, false, txt, sizeof txt);
    ui_set_actual(t->actual, txt);
    state_word(t, false, st, sizeof st);
    ui_set_state(st);
}

static void show_target(void)
{
    target_t *t = targets_get(app_sel);
    if (!t) return;
    if (t->actual >= 0) app_cmd = t->actual;
    if (app_cmd > target_steps(t)) app_cmd = target_steps(t);
    if (plat_lock()) {
        ui_set_target(target_short_name(t), t->unit, target_steps(t));
        show_value(t);
        show_actual(t);
        plat_unlock();
    }
}

static void show_link(void)
{
    if (plat_lock()) {
        ui_set_link(!targets_from_ha() && !link_paired() ? UI_LINK_NONE
                    : link_connected() && !s_mismatch ? UI_LINK_UP : UI_LINK_DOWN);
        plat_unlock();
    }
}

static void show_mismatch(void)
{
    if (s_mismatch && plat_lock()) { ui_set_status("Update the blueprint"); plat_unlock(); }
}

/* "set <slot> <value>" for the knob's value; false if the link can't take it now */
static bool send_cmd(void)
{
    target_t *t = targets_get(app_sel);
    if (!t) return false;
    char msg[32], v[16];
    target_format(t, app_cmd, false, v, sizeof v);
    snprintf(msg, sizeof msg, "set %d %s", app_sel, v);
    return app_send(msg, t->dom == DOM_LIGHT);
}

void app_flush_send(void)
{
    if (s_send_pending) send_cmd();
    s_send_pending = false;
}

/* one detent on the knob's value; false (and a bump) at an end */
bool app_dial_step(int delta, uint32_t dt_ms)
{
    target_t *t = targets_get(app_sel);
    if (!t) return false;
    int n = target_steps(t);
    int next = MAX2(0, MIN2(n, app_cmd + delta * app_accel(delta, dt_ms, n)));
    if (next == app_cmd) {
        if (!app_at_limit && app_view() == UI_VIEW_DIAL && plat_lock()) { ui_flash_limit(); plat_unlock(); }
        app_hit_limit();
        return false;
    }
    app_at_limit = false;
    plat_haptic(crosses_mark(t, app_cmd, next) ? PLAT_MARK : app_tick_feel(dt_ms));
    app_cmd = next;
    app_last_turn_ms = plat_ms();
    s_send_pending = targets_from_ha();
    return true;
}

static void open_device(int slot)
{
    target_t *t = targets_get(slot);
    if (!t) return;
    app_remember(slot);
    cover_follow_device(slot);
    if (t->dom == DOM_SCENE) { group_open(DOM_LIGHT, t->room, -1); return; }
    if (group_has(t->dom)) { group_open(t->dom, t->room, slot); return; }
    app_flush_send();
    app_sel = slot;
    app_room = t->room;
    app_at_limit = false;
    show_target();
    if (plat_lock()) { ui_show_dial(); plat_unlock(); }
}

void app_init(void)
{
    s_screen_on = true;
    s_list_loading = s_home_held = false;
    s_list_hash = 0;
    int w = __atomic_exchange_n(&s_demo_want, -1, __ATOMIC_ACQ_REL);
    if (w >= 0) s_demo = w;
    cover_follow(COV_LIGHTS, -1);
    if (s_demo || !list_restore()) targets_demo();
    list_changed();
    app_sel = 0;
    app_cmd = 0;
    app_room = 0;
    show_target();
    show_home();
    show_link();
}

static void energy_refresh(void);
static void car_refresh(void);

void app_sleep(void) { s_screen_on = false; }

static volatile bool s_wake_home;
void app_set_wake_home(bool home) { s_wake_home = home; }

/* back to the screen it showed (the menu closed), drawn again from what is known now */
void app_wake(void)
{
    s_screen_on = true;
    int r;
    uint32_t seq;
    while (req_take(&r, &seq)) {}            /* taps before the screen woke */
    uint32_t now = plat_ms();
    if (now - s_energy_ms > ENERGY_STALE_MS) s_energy_ask = true;   /* for the menu and the page */
    if (now - s_car_ms > CAR_STALE_MS) s_car_ask = true;
    if (targets_from_ha() && now - s_sync_ms > RESYNC_MS) s_sync_ask = true;
    app_flush_send();
    if (plat_lock()) { ui_wake(); plat_unlock(); }
    app_refresh_home();
    if (s_wake_home && app_view() != UI_VIEW_HOME) {   /* the setting: home, not where it was */
        show_home();
        show_mismatch();
        return;
    }
    switch (app_view()) {
    case UI_VIEW_DIAL:   if (targets_get(app_sel)) show_target(); else show_home(); break;
    case UI_VIEW_COVERS: group_update(); break;
    case UI_VIEW_ENERGY: energy_refresh(); break;
    case UI_VIEW_CAR:    car_refresh(); break;
    default: break;
    }
    show_mismatch();
}

/* -------------------------------------------------------------- energy ---- */
static void energy_get(ui_energy_t *e)
{
    int v[EN_COUNT];
    bool has[EN_COUNT];
    for (int k = 0; k < EN_COUNT; k++) { v[k] = 0; has[k] = targets_energy((energy_key_t)k, &v[k]); }
    memset(e, 0, sizeof *e);
    e->has_power = has[EN_GRID];
    e->has_gas = has[EN_GAS_DAY];
    e->has_gas_rate = has[EN_GAS_RATE];
    e->has_gas_avg = has[EN_GAS_AVG];
    e->gas_day = v[EN_GAS_DAY] / 10;             /* tenths of litres -> litres */
    e->gas_rate = v[EN_GAS_RATE] / 10;
    e->gas_avg = v[EN_GAS_AVG] / 10;
    e->has_solar = has[EN_SOLAR] || has[EN_DAY_SOLAR];
    e->has_battery = has[EN_BATTERY];
    e->has_day = has[EN_DAY_IN] || has[EN_DAY_HOME];
    e->grid = v[EN_GRID] / 10;
    e->solar = MAX2(v[EN_SOLAR], 0) / 10;
    e->battery = v[EN_BATTERY] / 10;
    e->home = has[EN_HOME] ? v[EN_HOME] / 10 : MAX2(0, e->grid + e->solar + e->battery);
    e->day_in = v[EN_DAY_IN] * 100;              /* tenths of kWh -> Wh */
    e->day_out = v[EN_DAY_OUT] * 100;
    e->day_solar = v[EN_DAY_SOLAR] * 100;
    e->day_home = v[EN_DAY_HOME] * 100;
}

/* the pages there is data for, in order */
static int energy_pages(int page[UI_EN_PAGES])
{
    int n = 0;
    int v;
    if (targets_energy(EN_GRID, &v)) { page[n++] = UI_EN_FLOW; page[n++] = UI_EN_NOW; page[n++] = UI_EN_TODAY; }
    if (targets_energy(EN_GAS_DAY, &v)) page[n++] = UI_EN_GAS;
    return n;
}

/* s_en_page if it has data, else the first page that does */
static int energy_page(void)
{
    int page[UI_EN_PAGES], n = energy_pages(page);
    for (int i = 0; i < n; i++) if (page[i] == s_en_page) return s_en_page;
    return n ? page[0] : UI_EN_FLOW;
}

static void energy_refresh(void)
{
    ui_energy_t e;
    energy_get(&e);
    if (plat_lock()) { ui_set_energy(&e); plat_unlock(); }
}

static void open_energy(void)
{
    cover_follow(COV_ENERGY, -1);
    app_flush_send();
    app_at_limit = false;
    s_energy_ask = true;
    energy_refresh();
    s_en_page = energy_page();
    if (plat_lock()) { ui_show_energy(s_en_page); plat_unlock(); }
}

/* ----------------------------------------------------------------- car ---- */
/* "Charging · 11 kW", "Plugged in", "Driving", "Parked"; menu: lower case, no power */
static void car_line(bool brief, char *buf, size_t n)
{
    int v;
    const char *st = targets_car_state();
    buf[0] = 0;
    if (targets_car(CAR_CHARGING, &v) && v > 0) {
        int kw;
        if (!brief && targets_car(CAR_POWER, &kw) && kw > 0) {
            if (kw % 10) snprintf(buf, n, "Charging \xC2\xB7 %d.%d kW", kw / 10, kw % 10);
            else snprintf(buf, n, "Charging \xC2\xB7 %d kW", kw / 10);
        } else snprintf(buf, n, "Charging");
    } else if (targets_car(CAR_PLUGGED, &v) && v > 0) snprintf(buf, n, "Plugged in");
    else if (!strcmp(st, "driving")) snprintf(buf, n, "Driving");
    else if (!strcmp(st, "asleep") || !strcmp(st, "suspended")) snprintf(buf, n, "Asleep");
    else if (!strcmp(st, "offline")) snprintf(buf, n, "Offline");
    else if (!strcmp(st, "updating")) snprintf(buf, n, "Updating");
    else if (st[0]) snprintf(buf, n, "Parked");
    if (brief && buf[0] >= 'A' && buf[0] <= 'Z') buf[0] = (char)(buf[0] + 32);
}

static void car_get(ui_car_t *c)
{
    int v;
    memset(c, 0, sizeof *c);
    if ((c->has_battery = targets_car(CAR_BATTERY, &v))) c->battery = MAX2(0, MIN2(100, v / 10));
    if ((c->has_limit = targets_car(CAR_LIMIT, &v))) c->limit = MAX2(0, MIN2(100, v / 10));
    if ((c->has_range = targets_car(CAR_RANGE, &v))) c->range = MAX2(0, (v + 5) / 10);
    if ((c->has_wish = targets_car(CAR_WISH, &v))) c->wish = v > 0;
    car_line(false, c->line, sizeof c->line);
    car_line(true, c->state, sizeof c->state);
    if (c->state[0] >= 'a' && c->state[0] <= 'z') c->state[0] = (char)(c->state[0] - 32);
    c->charging = targets_car(CAR_CHARGING, &v) && v > 0;
    c->plugged = c->charging || (targets_car(CAR_PLUGGED, &v) && v > 0);
    if (targets_car(CAR_POWER, &v) && v > 0) {
        if (v % 10) snprintf(c->power, sizeof c->power, "%d.%d kW", v / 10, v % 10);
        else snprintf(c->power, sizeof c->power, "%d kW", v / 10);
    }
    if ((c->has_inside = targets_car(CAR_INSIDE, &v))) c->inside = v;
    if ((c->has_outside = targets_car(CAR_OUTSIDE, &v))) c->outside = v;
    if ((c->has_climate = targets_car(CAR_CLIMATE, &v))) c->climate = v > 0;
    if ((c->has_locked = targets_car(CAR_LOCKED, &v))) c->locked = v > 0;
    if ((c->has_sentry = targets_car(CAR_SENTRY, &v))) c->sentry = v > 0;
    static const car_key_t OPEN[4] = { CAR_DOORS, CAR_WINDOWS, CAR_TRUNK, CAR_FRUNK };
    for (int b = 0; b < 4; b++) if (targets_car(OPEN[b], &v) && v > 0) c->open |= 1 << b;
    c->has_windows = targets_car(CAR_WINDOWS, &v);
    /* each door; without its own, the doors' one (all four alike) */
    int all = targets_car(CAR_DOORS, &v) ? v > 0 : -1;
    for (int d = 0; d < 4; d++)
        c->door[d] = (int8_t)(targets_car((car_key_t)(CAR_DOOR_FL + d), &v) ? v > 0 : all);
    c->door[4] = (int8_t)(targets_car(CAR_FRUNK, &v) ? v > 0 : -1);
    c->door[5] = (int8_t)(targets_car(CAR_TRUNK, &v) ? v > 0 : -1);
    for (int d = 0; d < 4; d++) if (c->door[d] > 0) c->open |= UI_OPEN_DOORS;
    /* a tyre is low under 2.4 bar, or 0.3 bar under the fullest */
    int top = -1;
    for (int t = 0; t < 4; t++) {
        c->tyre[t] = targets_car((car_key_t)(CAR_TYRE_FL + t), &v) && v >= 0 ? v : -1;
        top = MAX2(top, c->tyre[t]);
    }
    for (int t = 0; t < 4; t++) c->tyre_low[t] = c->tyre[t] >= 0 && (c->tyre[t] < 24 || c->tyre[t] <= top - 3);
    for (int k = 0; k < CHARGERS_MAX && c->chargers < UI_CHARGERS; k++) {
        const charger_t *ch = targets_charger(k);
        if (!ch) continue;
        if (!c->chargers) copy_utf8(c->name, ch->name, sizeof c->name);
        c->charger[c->chargers].free = ch->free;
        c->charger[c->chargers].total = ch->total;
        c->chargers++;
    }
}

/* the pages there is data for, in order */
static int car_pages(int page[UI_CAR_PAGES])
{
    int n = 0, v;
    if (targets_car(CAR_BATTERY, &v)) page[n++] = UI_CAR_CAR;
    if (targets_car(CAR_INSIDE, &v) || targets_car(CAR_OUTSIDE, &v)) page[n++] = UI_CAR_CLIMATE;
    static const car_key_t SEC[] = { CAR_LOCKED, CAR_DOORS, CAR_DOOR_FL, CAR_DOOR_FR, CAR_DOOR_RL, CAR_DOOR_RR,
                                     CAR_TRUNK, CAR_FRUNK };
    for (size_t i = 0; i < sizeof SEC / sizeof SEC[0]; i++)
        if (targets_car(SEC[i], &v)) { page[n++] = UI_CAR_SECURITY; break; }
    for (int t = 0; t < 4; t++)
        if (targets_car((car_key_t)(CAR_TYRE_FL + t), &v)) { page[n++] = UI_CAR_TYRES; break; }
    if (targets_charger(0) || targets_charger(1) || targets_car(CAR_WISH, &v)) page[n++] = UI_CAR_CHARGERS;
    return n;
}

static int car_page(void)
{
    int page[UI_CAR_PAGES], n = car_pages(page);
    for (int i = 0; i < n; i++) if (page[i] == s_car_page) return s_car_page;
    return n ? page[0] : UI_CAR_CAR;
}

static void car_refresh(void)
{
    ui_car_t c;
    car_get(&c);
    if (plat_lock()) { ui_set_car(&c); plat_unlock(); }
}

static void open_car(void)
{
    cover_follow(COV_CAR, -1);
    app_flush_send();
    app_at_limit = false;
    s_car_ask = true;
    car_refresh();
    s_car_page = car_page();
    if (plat_lock()) { ui_show_car(s_car_page); plat_unlock(); }
}

/* the bell: the knob shows the new wish at once, Home Assistant answers with the car's lines */
static void toggle_wish(void)
{
    int v;
    if (app_view() != UI_VIEW_CAR || !targets_car(CAR_WISH, &v)) return;
    s_wish = v > 0 ? 0 : 1;
    targets_car_set(CAR_WISH, s_wish * 10);
    s_wish_due = targets_from_ha();
    plat_haptic(PLAT_SELECT);
    car_refresh();
}

/* ------------------------------------------------------------ playground ----
 * Knob feel > Try it: a dial like a real one, that sends nothing. It shows each detent's step
 * and speed, and the value that would go out once the knob rests, after how many detents. */
static ui_play_t s_play;
static int s_play_gen = -1;
static bool s_play_cover;
static uint32_t s_play_first_ms, s_play_turn_ms;

static ui_knob_t play_turn(const ui_play_mode_t *m, int delta, uint32_t dt_ms)   /* lock held */
{
    uint32_t now = plat_ms();
    if (m->gen != s_play_gen) {              /* opened, or another kind: afresh, in the middle */
        s_play_gen = m->gen;
        s_play_cover = m->cover;
        memset(&s_play, 0, sizeof s_play);
        s_play.value = m->steps / 2;
        s_play.sent = -1;
    }
    int step = app_accel(delta, dt_ms, m->steps);
    int next = MAX2(0, MIN2(m->steps, s_play.value + (delta > 0 ? step : -step)));
    if (next == s_play.value) return UI_KNOB_LIMIT;
    if (!s_play.waiting) { s_play.clicks = 0; s_play_first_ms = now; }
    s_play.value = next;
    s_play.step = step;
    s_play.rate = (int)(app_accel_rate() + 0.5f);
    s_play.waiting = true;
    s_play.clicks++;
    s_play_turn_ms = now;
    ui_play_show(&s_play);
    return UI_KNOB_MOVED;
}

static void play_tick(uint32_t now)
{
    if (!s_play.waiting || !app_settled(s_play_cover ? DOM_COVER : DOM_LIGHT, now, s_play_turn_ms)) return;
    if (!plat_lock()) return;                /* next tick */
    ui_play_mode_t m;
    if (ui_play_active(&m) && m.gen == s_play_gen) {
        s_play.waiting = false;
        s_play.sent = s_play.value;
        s_play.wait_ms = (int)(now - s_play_turn_ms);
        s_play.turn_ms = (int)(s_play_turn_ms - s_play_first_ms);
        ui_play_show(&s_play);
    } else {
        s_play.waiting = false;              /* closed meanwhile */
    }
    plat_unlock();
}

/* ------------------------------------------------------------------ knob ---- */
void app_knob(int delta, uint32_t dt_ms)
{
    ui_view_t v = app_view();
    if (v == UI_VIEW_HOME) {                              /* through the covers, round and round */
        cover_turn(delta);
        return;
    }
    if (v == UI_VIEW_ENERGY) {                            /* through the pages, round and round */
        int page[UI_EN_PAGES], n = energy_pages(page), at = 0;
        if (n < 2) {                          /* nothing to turn through: no end-stop either */
            plat_haptic(PLAT_LIMIT_AGAIN);
            return;
        }
        while (at < n && page[at] != s_en_page) at++;
        if (at == n) at = 0;
        app_at_limit = false;
        s_en_page = page[(at + (delta > 0 ? 1 : n - 1)) % n];
        plat_haptic(PLAT_NAV);
        if (plat_lock()) { ui_show_energy(s_en_page); plat_unlock(); }
        return;
    }
    if (v == UI_VIEW_CAR) {                               /* through the car's pages, round and round */
        int page[UI_CAR_PAGES], n = car_pages(page), at = 0;
        if (n < 2) {
            plat_haptic(PLAT_LIMIT_AGAIN);
            return;
        }
        while (at < n && page[at] != s_car_page) at++;
        if (at == n) at = 0;
        app_at_limit = false;
        s_car_page = page[(at + (delta > 0 ? 1 : n - 1)) % n];
        plat_haptic(PLAT_NAV);
        if (plat_lock()) { ui_show_car(s_car_page); plat_unlock(); }
        return;
    }
    if (v == UI_VIEW_COVERS) { group_knob(delta, dt_ms); return; }
    if (v == UI_VIEW_OTHER) {                /* a full screen: the Display screen takes turns */
        ui_knob_t r = UI_KNOB_NONE;
        if (plat_lock()) {
            ui_play_mode_t m;
            r = ui_play_active(&m) ? play_turn(&m, delta, dt_ms) : ui_knob(delta);
            plat_unlock();
        }
        if (r == UI_KNOB_LIMIT) app_hit_limit();
        if (r == UI_KNOB_MOVED) { app_at_limit = false; plat_haptic(PLAT_TICK); }
        return;
    }
    if (v != UI_VIEW_DIAL) return;           /* menu */
    if (app_dial_step(delta, dt_ms) && plat_lock()) {
        show_value(targets_get(app_sel));
        plat_unlock();
    }
}

/* ------------------------------------------------------ ui callbacks ---- */
void app_on_tap(void) { req_post(REQ_TAP); }
void app_on_back(void) { req_post(REQ_BACK); }
void app_on_ring(int k) { req_post(REQ_RING + k); }
void app_on_wish(void) { req_post(REQ_WISH); }
void app_on_swipe(int dir) { req_post(dir > 0 ? REQ_SWIPE_L : REQ_SWIPE_R); }
static bool menu_view(ui_view_t v)
{
    return v == UI_VIEW_HOME || v == UI_VIEW_DIAL || v == UI_VIEW_COVERS || v == UI_VIEW_ENERGY || v == UI_VIEW_CAR;
}

/* felt at the long press, not when the app task gets to it; only where a menu opens */
void app_on_menu(void)
{
    if (menu_view(app_view())) plat_haptic(PLAT_MENU);
    req_post(REQ_MENU);
}
void app_on_menu_pick(int id) { req_post(id); }
void app_go_home(void) { req_post(REQ_HOME); }
void app_on_menu_hover(int id) { (void)id; plat_haptic(PLAT_NAV); }

static void energy_item(ui_menu_item_t *it)
{
    ui_energy_t e;
    const char *unit;
    energy_get(&e);
    memset(it, 0, sizeof *it);
    it->id = APP_MENU_ENERGY;
    it->icon = UI_ICON_ENERGY;
    copy_utf8(it->label, "Energy", sizeof it->label);
    if (e.has_power) {
        ui_format_power(e.home, it->value, sizeof it->value, &unit);
        snprintf(it->unit, sizeof it->unit, " %s", unit);
        copy_utf8(it->state, e.grid < 0 ? "to the grid" : "from the grid", sizeof it->state);
    } else {                                         /* gas only */
        snprintf(it->value, sizeof it->value, "%d.%d", e.gas_day / 1000, e.gas_day % 1000 / 100);
        copy_utf8(it->unit, " m\xC2\xB3", sizeof it->unit);
        copy_utf8(it->state, "gas today", sizeof it->state);
    }
}

/* what needs a look, for the home cover's coral line: "Unlocked · trunk open · tyre low" */
static void car_flag(const ui_car_t *k, char *buf, size_t n)
{
    const char *what[6];
    int w = 0, doors = 0;
    for (int d = 0; d < 4; d++) doors += k->door[d] > 0;
    if (k->has_locked && !k->locked) what[w++] = "unlocked";
    if (doors == 1) what[w++] = "door open";
    else if (doors > 1) what[w++] = "doors open";
    if (k->open & UI_OPEN_WINDOWS) what[w++] = "windows open";
    if (k->open & UI_OPEN_TRUNK) what[w++] = "trunk open";
    if (k->open & UI_OPEN_FRUNK) what[w++] = "frunk open";
    bool low = false;
    for (int t = 0; t < 4; t++) low |= k->tyre_low[t];
    if (low && w < 6) what[w++] = "tyre low";
    size_t len = 0;
    buf[0] = 0;
    for (int i = 0; i < w && i < 2 && len < n; i++)       /* two fit the cover; the rest counted */
        len += (size_t)snprintf(buf + len, n - len, "%s%s", i ? " \xC2\xB7 " : "", what[i]);
    if (w > 2 && len < n) snprintf(buf + len, n - len, " +%d", w - 2);
    if (buf[0] >= 'a' && buf[0] <= 'z') buf[0] = (char)(buf[0] - 32);
}

/* all well: "Locked · 18° inside" (the lock only when locked: unlocked is the flag's) */
static void car_quiet(const ui_car_t *k, char *buf, size_t n)
{
    size_t len = 0;
    buf[0] = 0;
    if (k->has_locked && k->locked) len += (size_t)snprintf(buf, n, "Locked");
    if (k->has_inside && len < n) {
        int t = k->inside < 0 ? -((-k->inside + 5) / 10) : (k->inside + 5) / 10;   /* whole degrees */
        len += (size_t)snprintf(buf + len, n - len, "%s%d\xC2\xB0 inside", len ? " \xC2\xB7 " : "", t);
    }
}

/* the car's battery and what it does; without a car, the first charger's free spots */
static void car_item(ui_menu_item_t *it)
{
    int v;
    memset(it, 0, sizeof *it);
    it->id = APP_MENU_CAR;
    it->icon = UI_ICON_CAR;
    if (targets_car(CAR_BATTERY, &v)) {
        copy_utf8(it->label, "Car", sizeof it->label);
        snprintf(it->value, sizeof it->value, "%d", MAX2(0, MIN2(100, v / 10)));
        copy_utf8(it->unit, "%", sizeof it->unit);
        char st[32];
        car_line(true, st, sizeof st);
        copy_utf8(it->state, st, sizeof it->state);
        return;
    }
    copy_utf8(it->label, "Chargers", sizeof it->label);
    const charger_t *ch = targets_charger(0) ? targets_charger(0) : targets_charger(1);
    if (ch && ch->free >= 0) {
        snprintf(it->value, sizeof it->value, "%d", ch->free);
        copy_utf8(it->unit, " free", sizeof it->unit);
    }
    if (ch) copy_utf8(it->state, ch->name, sizeof it->state);
}

static void radar_item(ui_menu_item_t *it)
{
    memset(it, 0, sizeof *it);
    it->id = APP_MENU_RADAR;
    it->icon = UI_ICON_RADAR;
    copy_utf8(it->label, "Radar", sizeof it->label);
    copy_utf8(it->state, "air traffic", sizeof it->state);
}

/* The room's devices (lights and curtains one item each), Energy, Car, then Radar, next to Settings. */
static void open_menu(void)
{
    static ui_menu_item_t items[UI_MENU_LIMIT];
    int count = 0;
    int room_for = UI_MENU_LIMIT - 2 - targets_has_energy() - targets_has_car();   /* Energy, Car and Radar keep their places */
    uint32_t grouped = 0;
    for (int i = 0; i < targets_count() && count < room_for; i++) {
        target_t *t = targets_get(i);
        if (t->room != app_room || !is_device(t)) continue;
        if (group_has(t->dom)) {             /* one item for all of them */
            if (!(grouped & (1u << t->dom))) group_menu_item(t->dom, &items[count++]);
            grouped |= 1u << t->dom;
            continue;
        }
        ui_menu_item_t *it = &items[count++];
        memset(it, 0, sizeof *it);
        it->id = (int16_t)i;
        it->icon = APP_KIND[t->dom].icon;
        copy_utf8(it->label, target_short_name(t), sizeof it->label);
        int idx = shown_index(i, t);
        if (idx >= 0) {
            target_format(t, idx, false, it->value, sizeof it->value);
            copy_utf8(it->unit, t->unit, sizeof it->unit);
        }
        char st[40];
        state_word(t, true, st, sizeof st);
        copy_utf8(it->state, st, sizeof it->state);
    }
    if (targets_has_energy() && count < UI_MENU_LIMIT - 1) energy_item(&items[count++]);
    if (targets_has_car() && count < UI_MENU_LIMIT - 1) car_item(&items[count++]);
    if (count < UI_MENU_LIMIT - 1) radar_item(&items[count++]);
    if (plat_lock()) {
        ui_menu_show(items, count);          /* felt already: app_on_menu */
        plat_unlock();
    }
}

/* ------------------------------------------------------------------ tick ---- */
void app_demo_state(target_t *t)
{
    switch (t->dom) {
    case DOM_LIGHT:
    case DOM_FAN:     strcpy(t->state, t->actual > 0 ? "on" : "off"); break;
    case DOM_COVER:   strcpy(t->state, t->actual > 0 ? "open" : "closed"); break;
    case DOM_CLIMATE: strcpy(t->state, target_value(t, t->actual) > t->current ? "heating" : "idle"); break;
    default:          break;
    }
}

static void demo_follow(uint32_t now)
{
    target_t *t = targets_get(app_sel);
    if (!t || t->actual == app_cmd) { s_demo_ms = now; return; }
    if (now - s_demo_ms < DEMO_MS_PER_STEP) return;
    s_demo_ms = now;
    t->actual += app_cmd > t->actual ? 1 : -1;
    app_demo_state(t);
    if (app_view() == UI_VIEW_COVERS) group_update();
    else if (plat_lock()) { show_actual(t); plat_unlock(); }
}

static void handle_request(int req)
{
    ui_view_t v = app_view();
    if (req == REQ_MENU) { if (menu_view(v)) open_menu(); return; }
    if (req == REQ_HOME) {
        if (v == UI_VIEW_OTHER) return;               /* a full screen: ui_close_screens() */
        if (v == UI_VIEW_MENU && plat_lock()) { ui_menu_cancel(); plat_unlock(); }
        app_flush_send();
        show_home();
        return;
    }
    if (req == APP_MENU_ENERGY) { open_energy(); return; }
    if (req == APP_MENU_CAR) { open_car(); return; }
    if (req == REQ_WISH) { toggle_wish(); return; }
    if (req == APP_MENU_COVERS) { cover_follow(COV_CURTAINS, -1); group_open(DOM_COVER, app_room, -1); return; }
    if (req == APP_MENU_LIGHTS) { cover_follow(COV_LIGHTS, -1); group_open(DOM_LIGHT, app_room, -1); return; }
    if (req == APP_MENU_RADAR) { plat_radar(); return; }
    if (req == REQ_SWIPE_L || req == REQ_SWIPE_R) {
        if (v == UI_VIEW_HOME) room_swipe(req == REQ_SWIPE_L ? 1 : -1);
        return;
    }
    if (req == REQ_BACK) {
        if (v == UI_VIEW_DIAL || v == UI_VIEW_COVERS || v == UI_VIEW_ENERGY || v == UI_VIEW_CAR) {
            app_flush_send();
            plat_haptic(PLAT_SELECT);        /* a long press brought it home; not a boot or a new list */
            show_home();
        }
        return;
    }
    if (req >= REQ_RING && req < REQ_BACK) {
        if (v == UI_VIEW_COVERS) group_ring(req - REQ_RING);
        return;
    }
    if (req == REQ_TAP) {
        if (v == UI_VIEW_COVERS) group_tap();   /* the ring's action, wherever the finger is */
        else if (v == UI_VIEW_HOME) cover_open();
        return;                              /* the dial, energy, car: home is a long press */
    }
    if (req >= 0 && req < targets_count()) open_device(req);
}

/* Home Assistant's requests to the knob itself:
 *   M <text>   show the text a few seconds (the screen comes on) and buzz
 *   F          find my knob: the screen comes on, a buzz
 *   U          restart into the update screen and install the newest release */
static void ha_request(const char *line)
{
    const char *text = line[1] ? line + 2 : "";
    switch (line[0]) {
    case 'M':
    case 'F':
        plat_wake_screen();
        plat_haptic(PLAT_ALERT);
        if (plat_lock()) { ui_set_status(line[0] == 'F' ? "Here I am" : text); plat_unlock(); }
        break;
    case 'U':
        plat_update();
        break;
    }
}

/* the battery changed enough to say so */
static bool battery_due(int *soc, bool *ext, bool *chg)
{
    *soc = plat_battery(ext, chg);
    if (*soc < 0) return false;
    int step = s_screen_on ? 1 : BAT_ASLEEP_STEP;
    return s_bat_sent[0] < 0 || ABS(*soc - s_bat_sent[0]) >= step
        || s_bat_sent[1] != (int)*ext || s_bat_sent[2] != (int)*chg;
}

/* "bat ..." if the battery changed enough to say so; true if it went out */
static bool battery_send(void)
{
    bool ext, chg;
    int soc;
    if (!battery_due(&soc, &ext, &chg)) return false;
    char msg[32];
    snprintf(msg, sizeof msg, "bat %d %d %d", soc, ext, chg);
    if (!app_send(msg, 0)) return false;
    s_bat_sent[0] = soc; s_bat_sent[1] = ext; s_bat_sent[2] = chg;
    return true;
}

/* A sync goes out at the link's fastest pace: from asking for it until the list is complete
 * (or SYNC_HURRY_MS without one), whatever the screen; then the usual awake or asleep pace. */
static bool s_hurry;
static uint32_t s_hurry_ms;

static void hurry(bool on, uint32_t now)
{
    if (on) s_hurry_ms = now;
    if (on == s_hurry) return;
    s_hurry = on;
    link_hurry(on);
}

/* the lines Home Assistant sent since the last tick */
static void receive(uint32_t now)
{
    char line[LINK_LINE_MAX];
    bool refresh = false, home_dirty = false, group_dirty = false, energy_dirty = false, dial_dirty = false;
    bool car_dirty = false;
    bool list_new = false, list_end = false;
    bool locked = plat_lock();               /* the device list doesn't change mid-frame */
    while (link_recv(line, sizeof line)) {
        int slot;
        s_list_line_ms = now;
        if ((line[0] == 'M' || line[0] == 'F' || line[0] == 'U') && (line[1] == ' ' || !line[1])) {
            ha_request(line);
            continue;
        }
        if (s_demo) continue;                /* demo mode: the demo rooms, not these */
        switch (targets_apply(line, &slot)) {
        case TGT_HOME: {
            double lat, lon;
            if (targets_home(&lat, &lon)) plat_home(lat, lon);
            break;
        }
        case TGT_VERSION:
            s_version_ok = targets_version() == TARGETS_PROTOCOL;
            break;
        case TGT_LIST:
            if (!s_list_loading) s_list_start_ms = now;
            s_list_loading = true;           /* home waits for the rest (app_refresh_home) */
            s_mismatch = !s_version_ok;      /* "V" comes first, else an older blueprint */
            s_version_ok = false;
            list_new = true;
            repeat_forget();
            if (app_sel >= targets_count()) app_sel = 0;
            list_changed();
            s_send_pending = false;           /* meant for the old list */
            if (app_view() == UI_VIEW_COVERS) show_home();   /* its covers may be gone */
            refresh = home_dirty = true;
            show_link();
            show_mismatch();
            break;
        case TGT_DEF:                         /* D, R, N or P */
            if (slot == app_sel) refresh = true;
            home_dirty = group_dirty = true;
            break;
        case TGT_STATE: {
            target_t *t = targets_get(slot);
            if (t->room == app_room) home_dirty = true;
            group_dirty |= group_state(slot);
            if (slot != app_sel || refresh) break;
            if (!s_send_pending && now - app_last_turn_ms > ADOPT_AFTER_MS && t->actual >= 0)
                app_cmd = t->actual;          /* changed elsewhere (app, switch, automation) */
            if (!locked) { dial_dirty = true; break; }   /* drawn below, under the lock */
            show_value(t);
            show_actual(t);
            break;
        }
        case TGT_ENERGY:
            energy_dirty = true;
            break;
        case TGT_CAR:
            car_dirty = true;
            break;
        case TGT_END:                         /* "Z": the sync is all here, no need to wait */
            list_end = s_list_loading;
            break;
        default:
            break;
        }
    }
    if (locked) plat_unlock();
    if (list_new) {
        /* a menu up, or a pick or tap waiting, names slots of the old list: close it first,
         * then drop what it may have sent */
        if (plat_lock()) {
            if (ui_view() == UI_VIEW_MENU) ui_menu_cancel();
            plat_unlock();
        }
        s_stale_seq = __atomic_load_n(&s_req_in, __ATOMIC_ACQUIRE);   /* picks before now */
    }
    if (energy_dirty && app_view() == UI_VIEW_ENERGY) {
        energy_refresh();
        if (energy_page() != s_en_page) {                /* its data went away */
            s_en_page = energy_page();
            if (plat_lock()) { ui_show_energy(s_en_page); plat_unlock(); }
        }
    }
    if (car_dirty && app_view() == UI_VIEW_CAR) {
        car_refresh();
        if (car_page() != s_car_page) {                  /* its data went away */
            s_car_page = car_page();
            if (plat_lock()) { ui_show_car(s_car_page); plat_unlock(); }
        }
    }
    if (refresh) show_target();
    else if (dial_dirty && plat_lock()) {
        show_value(targets_get(app_sel));
        show_actual(targets_get(app_sel));
        plat_unlock();
    }
    if (s_list_loading && (list_end || now - s_list_line_ms >= LIST_QUIET_MS
                           || now - s_list_start_ms >= LIST_HOLD_MAX_MS)) {
        s_list_loading = false;              /* complete: home shows it, in one go */
        hurry(false, now);                   /* the link can slow down again */
        home_dirty |= s_home_held;
        s_home_held = false;
        list_keep();
    }
    if (home_dirty || energy_dirty || car_dirty) app_refresh_home();
    if (group_dirty && app_view() == UI_VIEW_COVERS) group_update();
}

/* Debug > Demo mode on or off: the demo rooms, or the list kept (the sync brings it up to date) */
static void demo_switch(bool on)
{
    s_demo = on;
    s_send_pending = false;
    repeat_forget();
    s_list_loading = s_home_held = false;
    if (plat_lock()) {
        if (ui_view() == UI_VIEW_MENU) ui_menu_cancel();
        plat_unlock();
    }
    s_stale_seq = __atomic_load_n(&s_req_in, __ATOMIC_ACQUIRE);   /* picks of the other list */
    if (on || !list_restore()) targets_demo();
    s_sync_ask = !on && link_connected();
    s_mismatch = false;
    app_sel = 0;
    app_room = 0;
    list_changed();
    bool full = app_view() == UI_VIEW_OTHER;   /* Debug, where it was switched: home is under it */
    if (full) app_refresh_home(); else show_home();
    show_link();
    show_mismatch();
}

void app_tick(void)
{
    uint32_t now = plat_ms();
    int req;
    uint32_t seq;
    while (req_take(&req, &seq)) {
        /* made before a new list came: a pick or a ring tap names a slot or a ring index of
         * the old list, which may mean another device now. A tap (back, or open this room) and
         * a long press (the menu, built from the new list) mean the same either way. */
        bool numbered = (req >= 0 && req < REQ_TAP) || (req >= REQ_RING && req < REQ_BACK);
        if (numbered && (int32_t)(seq - s_stale_seq) < 0) continue;
        handle_request(req);
    }
    if (s_play.waiting) play_tick(now);
    int w = __atomic_exchange_n(&s_demo_want, -1, __ATOMIC_ACQ_REL);
    if (w >= 0 && w != s_demo) demo_switch(w);

    bool up = link_connected();
    if (up != s_was_connected) {
        s_was_connected = up;
        /* a turn made while offline is dropped: by the time the link is back it is stale,
         * and the device list may have changed */
        s_send_pending = false;
        s_wish_due = false;                   /* stale too: the bell shows HA's answer to the sync */
        repeat_forget();
        s_sync_ask = up;                      /* HA answers with the list, all states, the energy */
        s_hello_due = up;
        s_screen_sent = 1;                    /* a new connection takes the screen as on */
        s_bat_sent[0] = -1;
        show_link();
    }
    if (link_lost()) s_sync_ask = true;       /* lines were dropped: start again from a full list */
    receive(now);
    if (targets_from_ha() && group_expire(now) && app_view() == UI_VIEW_COVERS) group_update();

    const target_t *sel = targets_get(app_sel);
    bool settled = !sel || app_settled(sel->dom, now, app_last_turn_ms);
    /* "sync" and "hello" don't wait their turn: the pace is for the devices' commands (a Hue
     * bridge), and the sooner Home Assistant hears "sync", the sooner the knob shows the house.
     * "sync" first: the answer starts while "hello" goes out. */
    if (up && s_sync_ask && send_unpaced("sync")) {
        repeat_forget();                      /* its slots may mean other devices soon */
        s_sync_ask = s_energy_ask = s_car_ask = false;
        s_sync_ms = s_energy_ms = s_car_ms = now;
        hurry(true, now);
    }
    if (up && s_hello_due) {
        char msg[48];
        snprintf(msg, sizeof msg, "hello %s %d", plat_version(), TARGETS_PROTOCOL);
        if (send_unpaced(msg)) s_hello_due = false;
    }
    if (s_hurry && !s_list_loading && now - s_hurry_ms >= SYNC_HURRY_MS) hurry(false, now);   /* no answer */
    if (!up || !app_may_send(now) || s_sync_ask || s_hello_due) {
        /* nothing goes out (or "sync" and "hello" couldn't, just now: they go first) */
    } else if (s_send_pending && settled) {
        if (send_cmd()) s_send_pending = false;
    } else if (s_screen_sent != (int)s_screen_on) {
        /* after a turn that woke the screen: the turn mustn't wait for the notice */
        if (app_send(s_screen_on ? "wake" : "sleep", 0)) s_screen_sent = s_screen_on;
    } else if (group_busy(true)) {
        group_send(now);
    } else if (s_wish_due) {
        if (app_send(s_wish ? "wish 1" : "wish 0", 0)) { s_wish_due = false; s_car_ask = false; s_car_ms = now; }
    } else if (s_energy_ask && targets_has_energy()) {
        if (app_send("energy", 0)) { s_energy_ask = false; s_energy_ms = now; }
    } else if (s_car_ask && targets_has_car()) {
        if (app_send("car", 0)) { s_car_ask = false; s_car_ms = now; }
    } else if (!s_send_pending && !repeat_send(now)) {   /* not while a newer turn waits to settle */
        battery_send();
    }
    /* The house's energy only when someone may look: Home Assistant doesn't push it. */
    if (up && now - s_energy_ms >= ENERGY_EVERY_MS && targets_has_energy()) {
        if (app_view() == UI_VIEW_ENERGY || (app_view() == UI_VIEW_HOME && s_cov_cur.kind == COV_ENERGY))
            s_energy_ask = true;
        else s_energy_ms = now;              /* look again in 10 s, not every tick */
    }
    if (s_energy_ask && !targets_has_energy()) s_energy_ask = false;   /* none configured */
    if (up && now - s_car_ms >= CAR_EVERY_MS && targets_has_car()) {
        if (app_view() == UI_VIEW_CAR || (app_view() == UI_VIEW_HOME && s_cov_cur.kind == COV_CAR))
            s_car_ask = true;
        else s_car_ms = now;
    }
    if (s_car_ask && !targets_has_car()) s_car_ask = false;

    if (!targets_from_ha()) { demo_follow(now); group_demo(now); }
}

bool app_sending(void)
{
    if (!link_connected()) return false;
    bool rep = false;
    for (int i = 0; i < s_rep_n && !rep; i++) rep = s_rep[i].val[0] && s_rep[i].due;
    int soc;
    bool ext, chg;
    return s_hello_due || s_screen_sent != (int)s_screen_on || s_sync_ask || s_send_pending
        || group_busy(true) || s_wish_due || rep || battery_due(&soc, &ext, &chg);
}

bool app_busy(void)
{
    target_t *t = targets_get(app_sel);
    return ((s_send_pending || group_busy(true) || s_sync_ask || s_wish_due) && link_connected())
        || (!targets_from_ha() && ((t && t->actual != app_cmd) || group_busy(false)));
}
