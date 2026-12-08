#include "app.h"
#include <stdio.h>
#include <string.h>
#include "ui.h"
#include "targets.h"
#include "link.h"

#define SEND_EVERY_MS      150   /* at most ~7 "set" messages per second while turning */
#define COVER_SETTLE_MS    400   /* curtains: sent once the knob rests this long, so a motor
                                    isn't started and reversed for every detent on the way */
#define ADOPT_AFTER_MS    2000   /* a state from HA replaces the knob's value once it rests */
#define DEMO_MS_PER_STEP    60   /* demo devices: "actual" follows at ~17 steps/s */

#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define ABS(a)     ((a) < 0 ? -(a) : (a))

/* requests from the LVGL task (ui callbacks) to the app task */
#define REQ_NONE  (-1)
#define REQ_TAP   1000           /* else: a slot to open */
#define REQ_RING  2000           /* + k: a tap on curtain ring k */
#define REQ_ENERGY (-3)          /* also the Energy menu item's id */
#define REQ_COVERS (-4)          /* the Curtains menu item */
#define REQ_LIGHTS (-5)          /* the Lights menu item */

static int s_room;               /* room on the home screen */
static int s_sel;                /* device on the dial */
static int s_cmd;                /* its commanded step index (the knob's value) */
static int8_t s_last[ROOMS_MAX]; /* last device opened in each room, -1 = none */
static bool s_at_limit;
static uint32_t s_last_turn_ms, s_last_send_ms, s_demo_ms;
static bool s_send_pending, s_was_connected;
static volatile int s_req = REQ_NONE;

/* Curtains: the covers of s_room, ring k shows s_cov[k] (the first UI_RINGS of them) */
static int s_cov[TARGETS_MAX], s_cov_n;
static int s_ring = -1;                  /* ring the knob drives, -1 = all of them */
static int s_order[PRESETS_MAX], s_order_n;  /* presets, most open first */
static int s_preset = -1;                /* index in s_order last chosen by turning */
static int8_t s_goal[TARGETS_MAX];       /* where a cover or light was sent (0-100), -1 = none */
static uint32_t s_goal_pending;          /* slots whose goal is still to be sent */
static uint32_t s_goal_ms, s_demo_goal_ms;
static int s_en_page;                    /* energy page (ui_en_page_t) */
static uint32_t s_energy_ms;             /* last "energy" request */
static bool s_energy_ask;                /* ask Home Assistant for the energy at the next tick */
#define ENERGY_EVERY_MS 10000            /* while an energy page is up */
#define ENERGY_STALE_MS 60000            /* on waking, if older than this */
static uint8_t s_gdom = DOM_COVER;       /* what the group screen shows: DOM_COVER or DOM_LIGHT */

/* Lights: the lights and scenes of s_room. The knob dims them all together, or (s_scenes_on,
 * after a tap on the ring) steps through Off and the scenes. */
static int s_lit[TARGETS_MAX], s_lit_n;
static int s_scn[TARGETS_MAX], s_scn_n;
static bool s_scenes_on;
static int s_lcmd;                       /* brightness the knob asked for, 0-100 */
#define SCENE_NONE (-2)
static int s_scene = SCENE_NONE;         /* last chosen: index in s_scn, -1 = Off */

static void open_covers(int room, int ring);
static void open_lights(int room);
static void covers_collect(void);

static int accel(uint32_t dt_ms, int steps)
{
    int k = dt_ms < 12 ? 4 : dt_ms < 30 ? 2 : 1;
    if (steps > 200) k *= steps / 100;       /* fine ranges: a fast spin still crosses them */
    return k;
}

/* pushing against an end: one bump, not one per detent */
static void hit_limit(void)
{
    if (!s_at_limit) { s_at_limit = true; plat_haptic(PLAT_LIMIT); }
}

/* scenes belong to their room's lights: not devices of their own on any screen or list */
static bool is_device(const target_t *t) { return t->dom != DOM_SCENE; }

/* ------------------------------------------------------------ wording ---- */
static const struct { uint8_t icon; const char *group, *on; } KIND[DOM_COUNT] = {
    [DOM_OTHER]   = { UI_ICON_OTHER,   NULL,       NULL },      /* no group: a row each */
    [DOM_LIGHT]   = { UI_ICON_LIGHT,   "Lights",   "on" },
    [DOM_COVER]   = { UI_ICON_COVER,   "Curtains", "open" },
    [DOM_FAN]     = { UI_ICON_FAN,     "Fans",     "on" },
    [DOM_MEDIA]   = { UI_ICON_MEDIA,   "Speakers", "playing" },
    [DOM_CLIMATE] = { UI_ICON_CLIMATE, "Heating",  "on" },
    [DOM_NUMBER]  = { UI_ICON_NUMBER,  NULL,       NULL },
};

static int shown_index(int slot, const target_t *t) { return slot == s_sel ? s_cmd : t->actual; }

static const char *cover_word(const target_t *t)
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

/* the value column of a home row: "60%", "off", "70% open", "paused" */
static void row_value(int slot, const target_t *t, char *buf, size_t n)
{
    int idx = shown_index(slot, t);
    char v[16];
    if (idx < 0) { snprintf(buf, n, "%s", t->state[0] ? t->state : "unavailable"); return; }
    target_format(t, idx, true, v, sizeof v);
    switch (t->dom) {
    case DOM_LIGHT:
    case DOM_FAN:     snprintf(buf, n, "%s", target_is_on(t) ? v : "off"); break;
    case DOM_COVER:   if (target_is_on(t)) snprintf(buf, n, "%s %s", v, cover_word(t));
                      else snprintf(buf, n, "%s", cover_word(t));
                      break;
    case DOM_MEDIA:   snprintf(buf, n, "%s", t->state); break;
    case DOM_CLIMATE: climate_sub(t, idx, buf, n); break;
    default:          snprintf(buf, n, "%s", v); break;
    }
}

/* The line under a device's number when nothing is moving. brief: for the menu's middle,
 * without the room temperature. */
static void state_word(const target_t *t, bool brief, char *buf, size_t n)
{
    char v[16];
    switch (t->dom) {
    case DOM_LIGHT:
    case DOM_FAN:   snprintf(buf, n, "%s", target_is_on(t) ? "" : "off"); break;
    case DOM_COVER: snprintf(buf, n, "%s", cover_word(t)); break;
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
static void count_text(int on, int n, int dom, char *buf, size_t size)
{
    char t[40];
    snprintf(t, sizeof t, "%d of %d %s", on, n, KIND[dom].on);
    copy_utf8(buf, t, size);
}

/* ------------------------------------------------------------ home ---- */
static void build_room(int room, ui_room_t *r)
{
    memset(r, 0, sizeof *r);
    int n = targets_count(), on = 0, total = 0, climate = -1;
    int count[DOM_COUNT] = { 0 }, count_on[DOM_COUNT] = { 0 };
    for (int i = 0; i < n; i++) {
        target_t *t = targets_get(i);
        if (t->room != room || !is_device(t)) continue;
        if (t->dom == DOM_CLIMATE && climate < 0 && t->has_current) { climate = i; continue; }
        total += t->dom != DOM_CLIMATE;
        on += t->dom != DOM_CLIMATE && target_is_on(t);
        count[t->dom]++;
        count_on[t->dom] += target_is_on(t);
    }

    /* the big number: the room's temperature, else how many devices are on */
    if (climate >= 0) {
        target_t *t = targets_get(climate);
        target_format_tenths(t->current, "", r->value, sizeof r->value);
        copy_utf8(r->unit, t->unit, sizeof r->unit);
        if (shown_index(climate, t) >= 0) climate_sub(t, shown_index(climate, t), r->sub, sizeof r->sub);
    } else if (on == 0) {
        snprintf(r->value, sizeof r->value, "Off");
    } else {
        snprintf(r->value, sizeof r->value, "%d", on);
        snprintf(r->sub, sizeof r->sub, on == total ? (total == 1 ? "on" : "all on") : "of %d on", total);
    }

    /* rows in list order: a kind with several devices gets one row ("Lights  1 of 2 on"),
     * a single device (or one without a kind) shows its own name */
    uint8_t grouped = 0;
    for (int i = 0; i < n && r->rows < UI_ROWS; i++) {
        target_t *t = targets_get(i);
        if (t->room != room || i == climate || !is_device(t)) continue;
        if (count[t->dom] > 1 && KIND[t->dom].group) {
            if (grouped & (1u << t->dom)) continue;
            grouped |= (uint8_t)(1u << t->dom);
            copy_utf8(r->row[r->rows].key, KIND[t->dom].group, sizeof r->row[0].key);
            count_text(count_on[t->dom], count[t->dom], t->dom, r->row[r->rows].val, sizeof r->row[0].val);
        } else {
            copy_utf8(r->row[r->rows].key, target_short_name(t), sizeof r->row[0].key);
            row_value(i, t, r->row[r->rows].val, sizeof r->row[0].val);
        }
        r->rows++;
    }
}

/* The room's data; ui.c keeps it while the dial or the menu is up. */
static void refresh_home(void)
{
    static ui_room_t r;                      /* app task only */
    if (s_room >= targets_room_count()) s_room = 0;
    build_room(s_room, &r);
    if (plat_lock()) { ui_set_room(&r); plat_unlock(); }
}

static void show_home(void)
{
    refresh_home();
    if (plat_lock()) { ui_show_home(); plat_unlock(); }
}

static ui_view_t view(void)
{
    ui_view_t v = UI_VIEW_OTHER;
    if (plat_lock()) { v = ui_view(); plat_unlock(); }
    return v;
}

/* --------------------------------------------------------------- dial ---- */
static void show_value(const target_t *t)
{
    char txt[24];
    target_format(t, s_cmd, false, txt, sizeof txt);
    ui_set_value(s_cmd, txt);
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
    target_t *t = targets_get(s_sel);
    if (!t) return;
    if (t->actual >= 0) s_cmd = t->actual;
    if (s_cmd > target_steps(t)) s_cmd = target_steps(t);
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
                    : link_connected() ? UI_LINK_UP : UI_LINK_DOWN);
        plat_unlock();
    }
}

/* "set <slot> <value>" for the knob's value; false if the link can't take it now */
static bool send_cmd(void)
{
    target_t *t = targets_get(s_sel);
    if (!t || !link_connected()) return false;
    char msg[32], v[16];
    target_format(t, s_cmd, false, v, sizeof v);
    snprintf(msg, sizeof msg, "set %d %s", s_sel, v);
    if (!link_send(msg)) return false;
    s_last_send_ms = plat_ms();
    return true;
}

/* a turn not sent yet goes out now, before the knob moves on to another device */
static void flush_send(void)
{
    if (s_send_pending) send_cmd();
    s_send_pending = false;
}

static void open_device(int slot)
{
    target_t *t = targets_get(slot);
    if (!t) return;
    if (t->room >= 0 && t->room < ROOMS_MAX) s_last[t->room] = (int8_t)slot;
    if (t->dom == DOM_LIGHT || t->dom == DOM_SCENE) { open_lights(t->room); return; }
    if (t->dom == DOM_COVER) {               /* its ring, or the plain dial past the rings */
        s_room = t->room;
        covers_collect();
        for (int k = 0; k < MIN2(s_cov_n, UI_RINGS); k++)
            if (s_cov[k] == slot) { open_covers(t->room, k); return; }
    }
    flush_send();
    s_sel = slot;
    s_room = t->room;
    if (t->room >= 0 && t->room < ROOMS_MAX) s_last[t->room] = (int8_t)slot;
    s_at_limit = false;
    show_target();
    if (plat_lock()) { ui_show_dial(); plat_unlock(); }
}

/* ------------------------------------------------------------ curtains ----
 * Turning left opens. With no ring selected the knob steps the whole room through the
 * presets: one detent to the next more open (left) or more closed (right) preset. A tap on a
 * ring hands the knob to that cover alone, a tap in the middle goes back to all of them. */
#define PRESET_SLACK 2                   /* % a cover may be off and still be at a preset */

static int pct_of(const target_t *t, int index)
{
    if (index < 0) return -1;
    int range = t->max - t->min;
    return range > 0 ? ((target_value(t, index) - t->min) * 100 + range / 2) / range : 0;
}

static int pct_index(const target_t *t, int pct) { return target_index(t, t->min + pct * (t->max - t->min) / 100); }

static bool is_moving(const target_t *t) { return !strcmp(t->state, "opening") || !strcmp(t->state, "closing"); }

/* where preset k would put the room on average; covers it leaves alone count as they are */
static int preset_avg(int k)
{
    int sum = 0;
    for (int c = 0; c < s_cov_n; c++) {
        const target_t *t = targets_get(s_cov[c]);
        int pos = target_preset_pos(t, k);
        sum += pos >= 0 ? pos : MAX2(pct_of(t, t->actual), 0);
    }
    return s_cov_n ? sum / s_cov_n : 0;
}

/* how far open / bright a group is on average, 0-100 (off counts as 0) */
static int avg_pct(const int *slots, int n)
{
    int sum = 0;
    for (int c = 0; c < n; c++) {
        const target_t *t = targets_get(slots[c]);
        sum += target_is_on(t) ? MAX2(pct_of(t, t->actual), 0) : 0;
    }
    return n ? (sum + n / 2) / n : 0;
}

static bool goals_active(const int *slots, int n)
{
    for (int c = 0; c < n; c++) if (s_goal[slots[c]] >= 0) return true;
    return false;
}

/* send a device to pct (0-100) without the dial: as the link takes it (send_goals) */
static void goal_set(int slot, int pct)
{
    s_goal[slot] = (int8_t)pct;
    s_goal_ms = plat_ms();
    if (targets_from_ha()) s_goal_pending |= 1u << slot;
}

static void goal_clear(int slot)
{
    s_goal[slot] = -1;
    s_goal_pending &= ~(1u << slot);
}

static void covers_collect(void)
{
    s_cov_n = 0;
    for (int i = 0; i < targets_count(); i++)
        if (targets_get(i)->room == s_room && targets_get(i)->dom == DOM_COVER) s_cov[s_cov_n++] = i;
    if (s_ring >= MIN2(s_cov_n, UI_RINGS)) s_ring = -1;
    /* presets by how open they leave the room, most open first (insertion sort, stable) */
    s_order_n = targets_preset_count();
    int avg[PRESETS_MAX];
    for (int k = 0; k < s_order_n; k++) {
        int a = preset_avg(k), j = k;
        for (; j > 0 && avg[j - 1] < a; j--) { avg[j] = avg[j - 1]; s_order[j] = s_order[j - 1]; }
        avg[j] = a;
        s_order[j] = k;
    }
    if (s_preset >= s_order_n) s_preset = -1;
}

/* the preset (index in s_order) every cover is at, or -1 */
static int preset_at(void)
{
    for (int o = 0; o < s_order_n; o++) {
        bool any = false, all = true;
        for (int c = 0; c < s_cov_n && all; c++) {
            const target_t *t = targets_get(s_cov[c]);
            int pos = target_preset_pos(t, s_order[o]);
            if (pos < 0) continue;
            any = true;
            all = ABS(pct_of(t, t->actual) - pos) <= PRESET_SLACK;
        }
        if (any && all) return o;
    }
    return -1;
}


/* A ring's name under the number, where there is little room: a first word the room's
 * other covers share is left off ("Window left", "Window right" -> "Left", "Right"). */
static void ring_name(int k, char *buf, size_t n)
{
    const char *name = target_short_name(targets_get(s_cov[k]));
    const char *sp = strchr(name, ' ');
    copy_utf8(buf, name, n);
    if (!sp || !sp[1]) return;
    size_t w = (size_t)(sp - name);
    for (int c = 0; c < s_cov_n; c++) {
        const char *o = target_short_name(targets_get(s_cov[c]));
        if (c != k && strncmp(o, name, w) == 0 && o[w] == ' ') {
            copy_utf8(buf, sp + 1, n);
            if (buf[0] >= 'a' && buf[0] <= 'z') buf[0] = (char)(buf[0] - 32);
            return;
        }
    }
}

/* Everything on the curtains screen. Display lock held. */
static void covers_show(void)
{
    static char legend[UI_RINGS][TARGET_NAME_MAX + 1];
    const char *names[UI_RINGS] = { "", "", "" };
    const char *pnames[PRESETS_MAX];
    int rings = MIN2(s_cov_n, UI_RINGS);
    for (int k = 0; k < rings; k++) {
        const target_t *t = targets_get(s_cov[k]);
        ring_name(k, legend[k], sizeof legend[k]);
        names[k] = legend[k];
        int goal = s_goal[s_cov[k]];
        if (k == s_ring && s_cmd != t->actual) goal = pct_of(t, s_cmd);
        ui_covers_ring(k, pct_of(t, t->actual), goal);
    }
    ui_covers_set(names, rings, s_ring);
    for (int o = 0; o < s_order_n; o++) pnames[o] = targets_preset_name(s_order[o]);

    char value[12] = "", state[40] = "";
    if (s_ring < 0) {
        int cur = goals_active(s_cov, s_cov_n) && s_preset >= 0 ? s_preset : preset_at();
        for (int c = 0; c < s_cov_n && !state[0]; c++) {
            const target_t *t = targets_get(s_cov[c]);
            if (is_moving(t)) copy_utf8(state, t->state, sizeof state);
        }
        if (cur < 0) snprintf(value, sizeof value, "%d", avg_pct(s_cov, s_cov_n));
        ui_covers_text(KIND[DOM_COVER].group, cur >= 0 ? pnames[cur] : "", value, state);
        ui_covers_presets(pnames, s_order_n, cur);
        return;
    }
    const target_t *t = targets_get(s_sel);
    int pct = pct_of(t, s_cmd), cur = -1;
    for (int o = 0; o < s_order_n && cur < 0; o++)
        if (target_preset_pos(t, s_order[o]) == pct) cur = o;
    target_format(t, s_cmd, false, value, sizeof value);
    if (t->actual >= 0 && t->actual != s_cmd) snprintf(state, sizeof state, "now %d%%", pct_of(t, t->actual));
    else if (cur >= 0) copy_utf8(state, pnames[cur], sizeof state);
    else copy_utf8(state, cover_word(t), sizeof state);
    ui_covers_text(target_short_name(t), "", value, state);
    ui_covers_presets(pnames, s_order_n, cur);
}

static void group_refresh(void);

/* ring -1: all the room's covers */
static void select_ring(int ring)
{
    flush_send();
    s_ring = ring < MIN2(s_cov_n, UI_RINGS) ? ring : -1;
    s_at_limit = false;
    if (s_ring < 0) {
        s_sel = -1;                          /* the knob drives the group, no one device */
    } else {
        s_sel = s_cov[s_ring];
        target_t *t = targets_get(s_sel);
        s_cmd = t->actual >= 0 ? t->actual : 0;
        goal_clear(s_sel);                   /* the knob drives it now */
    }
    group_refresh();
}

static void open_covers(int room, int ring)
{
    flush_send();
    s_gdom = DOM_COVER;
    s_room = room;
    s_ring = -1;
    s_preset = -1;
    covers_collect();
    select_ring(ring);
    if (plat_lock()) { ui_covers_fill(false); ui_show_covers(); plat_unlock(); }
}

/* one detent with no ring selected: the next preset that way */
static void covers_step(int delta)
{
    uint32_t now = plat_ms();
    int next = -1;
    if (s_preset >= 0 && (goals_active(s_cov, s_cov_n) || now - s_goal_ms < ADOPT_AFTER_MS)) {
        next = s_preset + (delta < 0 ? -1 : 1);
        if (next >= s_order_n) next = -1;
    } else {
        int cur = avg_pct(s_cov, s_cov_n);
        if (delta < 0) {
            for (int o = s_order_n - 1; o >= 0 && next < 0; o--)
                if (preset_avg(s_order[o]) > cur + PRESET_SLACK) next = o;
        } else {
            for (int o = 0; o < s_order_n && next < 0; o++)
                if (preset_avg(s_order[o]) < cur - PRESET_SLACK) next = o;
        }
    }
    if (next < 0) {
        hit_limit();
        return;
    }
    s_at_limit = false;
    s_preset = next;
    for (int c = 0; c < s_cov_n; c++) {
        int pos = target_preset_pos(targets_get(s_cov[c]), s_order[next]);
        if (pos >= 0) goal_set(s_cov[c], pos);
    }
    plat_haptic(PLAT_SELECT);
    group_refresh();
}

/* Goals go out as the link takes them; devices of one kind going to the same value share one
 * message, "set 0,1,2 40" (one service call in Home Assistant, not one per light). */
static void send_goals(void)
{
    uint32_t ready = s_goal_pending;
    if (plat_ms() - s_goal_ms < COVER_SETTLE_MS)        /* curtains wait for the knob to rest */
        for (int i = 0; i < targets_count(); i++)
            if (targets_get(i)->dom == DOM_COVER) ready &= ~(1u << i);
    while (ready) {
        int first = 0;
        while (!(ready & (1u << first))) first++;
        target_t *t = targets_get(first);
        char msg[LINK_LINE_MAX], v[16];
        target_format(t, pct_index(t, s_goal[first]), false, v, sizeof v);
        uint32_t sent = 0;
        size_t n = (size_t)snprintf(msg, sizeof msg, "set ");
        for (int i = first; i < targets_count() && n + 16 + strlen(v) < sizeof msg; i++) {
            if (!(ready & (1u << i))) continue;
            target_t *o = targets_get(i);
            char w[16];
            target_format(o, pct_index(o, s_goal[i]), false, w, sizeof w);
            if (o->dom != t->dom || strcmp(w, v)) continue;
            n += (size_t)snprintf(msg + n, sizeof msg - n, sent ? ",%d" : "%d", i);
            sent |= 1u << i;
        }
        snprintf(msg + n, sizeof msg - n, " %s", v);
        if (!link_send(msg)) return;
        s_goal_pending &= ~sent;
        ready &= ~sent;
        if (t->dom == DOM_SCENE)             /* turned on: nothing to wait for */
            for (int i = first; i < targets_count(); i++) if (sent & (1u << i)) s_goal[i] = -1;
        s_last_send_ms = plat_ms();
    }
}

/* a cover reported in: its goal is done when it got there, or when it stopped elsewhere */
static void goal_check(int slot)
{
    target_t *t = targets_get(slot);
    if (s_goal[slot] < 0 || (s_goal_pending & (1u << slot))) return;
    if (ABS(pct_of(t, t->actual) - s_goal[slot]) <= PRESET_SLACK / 2
        || (!is_moving(t) && plat_ms() - s_goal_ms > 2 * ADOPT_AFTER_MS))
        s_goal[slot] = -1;
}

/* -------------------------------------------------------------- lights ----
 * One ring, the room's brightness (the lights on average, off counting as 0). Turning dims or
 * brightens every light of the room to the same level; at 0 they are off. A tap on the ring
 * switches to scenes: one detent to the next scene, left of the first one is Off. */
static void lights_collect(void)
{
    s_lit_n = s_scn_n = 0;
    for (int i = 0; i < targets_count(); i++) {
        const target_t *t = targets_get(i);
        if (t->room != s_room) continue;
        if (t->dom == DOM_LIGHT) s_lit[s_lit_n++] = i;
        if (t->dom == DOM_SCENE) s_scn[s_scn_n++] = i;
    }
    if (s_scene >= s_scn_n) s_scene = SCENE_NONE;
}

/* every light of the room to pct */
static void lights_to(int pct)
{
    for (int c = 0; c < s_lit_n; c++) goal_set(s_lit[c], pct);
}

/* Everything on the lights screen (the curtains' screen with one ring). Display lock held. */
static void lights_show(void)
{
    static const char *const none[UI_RINGS] = { "", "", "" };
    const char *pnames[TARGETS_MAX + 1];
    bool moving = goals_active(s_lit, s_lit_n);
    int avg = avg_pct(s_lit, s_lit_n), shown = moving ? s_lcmd : avg;
    ui_covers_set(none, 1, s_scenes_on ? -1 : 0);
    ui_covers_ring(0, avg, moving ? s_lcmd : -1);

    pnames[0] = "Off";
    for (int k = 0; k < s_scn_n; k++) pnames[1 + k] = target_short_name(targets_get(s_scn[k]));
    ui_covers_presets(pnames, 1 + s_scn_n, s_scene == SCENE_NONE ? -1 : s_scene + 1);

    char value[12] = "", state[40] = "";
    const char *big = "";
    if (s_scenes_on && s_scene != SCENE_NONE) {
        big = pnames[s_scene + 1];
        if (shown > 0 && s_scene >= 0) snprintf(state, sizeof state, "%d%%", shown);
    } else if (shown == 0) {
        big = "Off";
    } else {
        snprintf(value, sizeof value, "%d", shown);
        if (s_scene >= 0) copy_utf8(state, pnames[s_scene + 1], sizeof state);
    }
    ui_covers_text(s_scenes_on ? "Scenes" : KIND[DOM_LIGHT].group, big, value, state);
}

static void group_refresh(void)
{
    if (!plat_lock()) return;
    if (s_gdom == DOM_LIGHT) lights_show(); else covers_show();
    plat_unlock();
}

static void open_lights(int room)
{
    flush_send();
    s_gdom = DOM_LIGHT;
    s_room = room;
    s_sel = -1;
    s_scenes_on = false;
    s_at_limit = false;
    lights_collect();
    if (s_lit_n && room >= 0 && room < ROOMS_MAX) s_last[room] = (int8_t)s_lit[0];
    if (plat_lock()) { ui_covers_fill(true); lights_show(); ui_show_covers(); plat_unlock(); }
}

/* one detent on the lights screen */
static void lights_step(int delta, uint32_t dt_ms)
{
    uint32_t now = plat_ms();
    if (s_scenes_on) {
        int next = s_scene == SCENE_NONE ? (delta > 0 ? 0 : -1) : s_scene + (delta > 0 ? 1 : -1);
        if (next < -1 || next >= s_scn_n) {
            hit_limit();
            return;
        }
        s_at_limit = false;
        s_scene = next;
        if (next < 0) {
            lights_to(0);
            s_lcmd = 0;
        } else {                             /* the scene decides where the lights go */
            for (int c = 0; c < s_lit_n; c++) goal_clear(s_lit[c]);
            goal_set(s_scn[next], 100);      /* "set <scene> 1" */
        }
        plat_haptic(PLAT_SELECT);
        group_refresh();
        return;
    }
    if (!goals_active(s_lit, s_lit_n) && now - s_last_turn_ms > ADOPT_AFTER_MS) s_lcmd = avg_pct(s_lit, s_lit_n);
    int next = s_lcmd + (delta > 0 ? 1 : -1) * accel(dt_ms, 100);
    next = MAX2(0, MIN2(100, next));
    if (next == s_lcmd) {
        hit_limit();
        return;
    }
    s_at_limit = false;
    s_lcmd = next;
    s_last_turn_ms = now;
    s_scene = SCENE_NONE;                    /* not the scene any more */
    for (int k = 0; k < s_scn_n; k++) goal_clear(s_scn[k]);
    lights_to(next);
    plat_haptic(dt_ms < 30 ? PLAT_TICK_FAST : PLAT_TICK);
    group_refresh();
}

static int first_in_room(int room)
{
    int last = room >= 0 && room < ROOMS_MAX ? s_last[room] : -1;
    target_t *t = targets_get(last);
    if (t && t->room == room) return last;
    for (int i = 0; i < targets_count(); i++)
        if (targets_get(i)->room == room && is_device(targets_get(i))) return i;
    return -1;
}

void app_init(void)
{
    targets_demo();
    memset(s_last, -1, sizeof s_last);
    memset(s_goal, -1, sizeof s_goal);
    s_sel = 0;
    s_cmd = 0;
    s_room = 0;
    show_target();
    show_home();
    show_link();
}

void app_home(void)
{
    s_req = REQ_NONE;
    if (plat_ms() - s_energy_ms > ENERGY_STALE_MS) s_energy_ask = true;   /* for the menu */
    flush_send();
    refresh_home();
    if (plat_lock()) { ui_wake(); plat_unlock(); }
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
    flush_send();
    s_energy_ask = true;
    energy_refresh();
    s_en_page = energy_page();
    if (plat_lock()) { ui_show_energy(s_en_page); plat_unlock(); }
}

/* ------------------------------------------------------------------ knob ---- */
void app_knob(int delta, uint32_t dt_ms)
{
    ui_view_t v = view();
    if (v == UI_VIEW_HOME) {                              /* through the rooms, round and round */
        int n = targets_room_count();
        if (n < 2) {
            hit_limit();
            return;
        }
        s_at_limit = false;
        s_room = (s_room + (delta > 0 ? 1 : n - 1)) % n;
        plat_haptic(PLAT_TICK);
        show_home();
        return;
    }
    if (v == UI_VIEW_ENERGY) {                            /* through the pages, no wrap */
        int page[UI_EN_PAGES], n = energy_pages(page), at = 0;
        while (at < n && page[at] != s_en_page) at++;
        int next = at + (delta > 0 ? 1 : -1);
        if (next < 0 || next >= n) {
            hit_limit();
            return;
        }
        s_at_limit = false;
        s_en_page = page[next];
        plat_haptic(PLAT_TICK);
        if (plat_lock()) { ui_show_energy(s_en_page); plat_unlock(); }
        return;
    }
    if (v == UI_VIEW_COVERS && s_gdom == DOM_LIGHT) { lights_step(delta, dt_ms); return; }
    if (v == UI_VIEW_COVERS && s_ring < 0) { covers_step(delta); return; }
    if (v == UI_VIEW_COVERS) delta = -delta;              /* turning left opens */
    else if (v != UI_VIEW_DIAL) return;      /* menu, settings, Wi-Fi or USB screen */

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
            if (v == UI_VIEW_DIAL && plat_lock()) { ui_flash_limit(); plat_unlock(); }
        }
        return;
    }
    s_at_limit = false;
    s_cmd = next;
    s_last_turn_ms = plat_ms();
    s_send_pending = targets_from_ha();
    plat_haptic(dt_ms < 30 ? PLAT_TICK_FAST : PLAT_TICK);
    if (plat_lock()) {
        if (v == UI_VIEW_COVERS) covers_show();
        else show_value(t);
        plat_unlock();
    }
}

/* ------------------------------------------------------ ui callbacks ---- */
void app_on_tap(void) { s_req = REQ_TAP; plat_poke(); }
void app_on_ring(int k) { s_req = REQ_RING + k; plat_poke(); }
void app_on_menu_pick(int id) { s_req = id; plat_poke(); }
void app_on_menu_hover(int id) { plat_haptic(PLAT_TICK); }

/* The menu's Lights or Curtains item: all of the room's devices of that kind in one. */
static void group_item(target_dom_t dom, ui_menu_item_t *it)
{
    int slots[TARGETS_MAX], n = 0, on = 0;
    for (int i = 0; i < targets_count(); i++) {
        const target_t *t = targets_get(i);
        if (t->room != s_room || t->dom != dom) continue;
        slots[n++] = i;
        on += target_is_on(t);
    }
    memset(it, 0, sizeof *it);
    it->id = dom == DOM_LIGHT ? REQ_LIGHTS : REQ_COVERS;
    it->icon = KIND[dom].icon;
    copy_utf8(it->label, n == 1 ? target_short_name(targets_get(slots[0])) : KIND[dom].group, sizeof it->label);
    if (n == 0) return;
    if (on == 0) {
        copy_utf8(it->value, dom == DOM_LIGHT ? "Off" : "Closed", sizeof it->value);
        return;
    }
    snprintf(it->value, sizeof it->value, "%d", avg_pct(slots, n));
    copy_utf8(it->unit, "%", sizeof it->unit);
    if (dom == DOM_LIGHT && s_scene >= 0 && s_scene < s_scn_n && targets_get(s_scn[s_scene])->room == s_room)
        copy_utf8(it->state, target_short_name(targets_get(s_scn[s_scene])), sizeof it->state);
    else if (n > 1)
        count_text(on, n, dom, it->state, sizeof it->state);
}

/* The display lock is held: the device list can't change under us. */
void app_on_menu(void)
{
    static ui_menu_item_t items[UI_MENU_MAX];
    int count = 0;                           /* s_room: the dial's device is in it too */
    int room_for = UI_MENU_MAX - 1 - targets_has_energy();   /* Energy keeps its place */
    uint8_t grouped = 0;
    for (int i = 0; i < targets_count() && count < room_for; i++) {
        target_t *t = targets_get(i);
        if (t->room != s_room || !is_device(t)) continue;
        if (t->dom == DOM_LIGHT || t->dom == DOM_COVER) {    /* one item for all of them */
            if (!(grouped & (1u << t->dom))) group_item((target_dom_t)t->dom, &items[count++]);
            grouped |= (uint8_t)(1u << t->dom);
            continue;
        }
        ui_menu_item_t *it = &items[count++];
        memset(it, 0, sizeof *it);
        it->id = (int16_t)i;
        it->icon = KIND[t->dom].icon;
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
    if (targets_has_energy() && count < UI_MENU_MAX - 1) {   /* last: next to Settings */
        ui_menu_item_t *it = &items[count++];
        ui_energy_t e;
        const char *unit;
        energy_get(&e);
        memset(it, 0, sizeof *it);
        it->id = REQ_ENERGY;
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
    plat_haptic(PLAT_SELECT);
    ui_menu_show(items, count);
}

/* ------------------------------------------------------------------ tick ---- */
static void demo_state(target_t *t)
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
    target_t *t = targets_get(s_sel);
    if (!t || t->actual == s_cmd) { s_demo_ms = now; return; }
    if (now - s_demo_ms < DEMO_MS_PER_STEP) return;
    s_demo_ms = now;
    if (plat_lock()) {
        t->actual += s_cmd > t->actual ? 1 : -1;
        demo_state(t);
        show_actual(t);
        plat_unlock();
    }
}

static void demo_goals(uint32_t now)
{
    if (now - s_demo_goal_ms < DEMO_MS_PER_STEP) return;
    s_demo_goal_ms = now;
    bool here = false;                       /* a device in the shown room moved */
    for (int i = 0; i < targets_count(); i++) {
        target_t *t = targets_get(i);
        if (s_goal[i] < 0 || i == s_sel) continue;
        if (t->dom == DOM_SCENE) {           /* the demo's scenes: their room's lights to a level */
            int pct = targets_demo_scene_pct(t);
            s_goal[i] = -1;
            for (int k = 0; pct >= 0 && k < targets_count(); k++)
                if (targets_get(k)->dom == DOM_LIGHT && targets_get(k)->room == t->room) goal_set(k, pct);
            if (pct >= 0 && t->room == s_room) s_lcmd = pct;
            continue;
        }
        int to = pct_index(t, s_goal[i]);
        if (t->actual != to) {
            t->actual += to > t->actual ? 1 : -1;
            demo_state(t);
            if (t->dom == DOM_COVER && t->actual != to) strcpy(t->state, to > t->actual ? "opening" : "closing");
            here |= t->room == s_room;
        }
        if (t->actual == to) s_goal[i] = -1;
    }
    if (here && view() == UI_VIEW_COVERS) group_refresh();
    if (here) refresh_home();
}

static void handle_request(void)
{
    int req = s_req;
    if (req == REQ_NONE) return;
    s_req = REQ_NONE;
    ui_view_t v = view();
    if (req == REQ_ENERGY) { s_at_limit = false; open_energy(); return; }
    if (req == REQ_COVERS) { open_covers(s_room, -1); return; }
    if (req == REQ_LIGHTS) { open_lights(s_room); return; }
    if (req >= REQ_RING) {
        if (v != UI_VIEW_COVERS) return;
        plat_haptic(PLAT_SELECT);
        if (s_gdom == DOM_LIGHT) {               /* brightness <-> scenes */
            s_scenes_on = !s_scenes_on;
            s_at_limit = false;
            group_refresh();
            return;
        }
        select_ring(req - REQ_RING == s_ring ? -1 : req - REQ_RING);
        return;
    }
    if (req == REQ_TAP) {
        if (v == UI_VIEW_COVERS && s_gdom == DOM_COVER && s_ring >= 0) { plat_haptic(PLAT_SELECT); select_ring(-1); return; }
        if (v == UI_VIEW_DIAL || v == UI_VIEW_COVERS || v == UI_VIEW_ENERGY) { flush_send(); show_home(); return; }
        int slot = v == UI_VIEW_HOME ? first_in_room(s_room) : -1;
        if (slot < 0) return;
        plat_haptic(PLAT_SELECT);
        if (targets_get(slot)->dom == DOM_COVER) open_covers(s_room, -1);
        else open_device(slot);              /* lights: their screen */
        return;
    }
    if (req >= 0 && req < targets_count()) open_device(req);
}

void app_tick(void)
{
    uint32_t now = plat_ms();
    handle_request();

    bool up = link_connected();
    if (up != s_was_connected) {
        s_was_connected = up;
        /* a turn made while offline is dropped: by the time the link is back it is stale,
         * and the device list may have changed */
        s_send_pending = false;
        if (up) link_send("sync");           /* HA answers with the list, all states, the energy */
        s_energy_ask = false;
        s_energy_ms = now;
        show_link();
    }

    /* Under the display lock: the menu (LVGL task) reads the device list. */
    char line[LINK_LINE_MAX];
    bool refresh = false, home_dirty = false, covers_dirty = false, energy_dirty = false;
    bool locked = plat_lock();
    while (link_recv(line, sizeof line)) {
        int slot;
        switch (targets_apply(line, &slot)) {
        case TGT_LIST:
            if (s_sel >= targets_count()) s_sel = 0;
            memset(s_last, -1, sizeof s_last);
            memset(s_goal, -1, sizeof s_goal);
            s_goal_pending = 0;
            s_send_pending = false;           /* meant for the old list */
            s_scene = SCENE_NONE;
            if (view() == UI_VIEW_COVERS) show_home();   /* its covers may be gone */
            refresh = home_dirty = true;
            show_link();
            break;
        case TGT_DEF:                         /* D, R, N or P */
            if (slot == s_sel) refresh = true;
            home_dirty = covers_dirty = true;
            break;
        case TGT_STATE: {
            target_t *t = targets_get(slot);
            if (t->room == s_room) home_dirty = true;
            if (t->dom == DOM_COVER || t->dom == DOM_LIGHT) {
                goal_check(slot);
                covers_dirty |= t->room == s_room && t->dom == s_gdom;
            }
            if (slot != s_sel || refresh) break;
            if (!s_send_pending && now - s_last_turn_ms > ADOPT_AFTER_MS && t->actual >= 0) {
                s_cmd = t->actual;           /* changed elsewhere (app, switch, automation) */
                show_value(t);
            }
            show_actual(t);
            break;
        }
        case TGT_ENERGY:
            energy_dirty = true;
            break;
        default:
            break;
        }
    }
    if (locked) plat_unlock();
    if (energy_dirty && view() == UI_VIEW_ENERGY) {
        energy_refresh();
        if (energy_page() != s_en_page) {                /* its data went away */
            s_en_page = energy_page();
            if (plat_lock()) { ui_show_energy(s_en_page); plat_unlock(); }
        }
    }
    if (refresh) show_target();
    if (home_dirty) refresh_home();
    if (covers_dirty && view() == UI_VIEW_COVERS) {
        if (s_gdom == DOM_LIGHT) lights_collect(); else covers_collect();
        group_refresh();
    }

    const target_t *sel = targets_get(s_sel);
    bool settled = !sel || sel->dom != DOM_COVER || now - s_last_turn_ms >= COVER_SETTLE_MS;
    if (s_send_pending && settled && up && now - s_last_send_ms >= SEND_EVERY_MS && send_cmd()) s_send_pending = false;
    if (s_goal_pending && up && now - s_last_send_ms >= SEND_EVERY_MS) send_goals();
    /* The house's energy only when someone may look: Home Assistant doesn't push it. */
    if (up && now - s_energy_ms >= ENERGY_EVERY_MS && targets_has_energy()) {
        if (view() == UI_VIEW_ENERGY) s_energy_ask = true;
        else s_energy_ms = now;              /* look again in 10 s, not every tick */
    }
    if (s_energy_ask && !targets_has_energy()) s_energy_ask = false;   /* none configured */
    if (s_energy_ask && up && now - s_last_send_ms >= SEND_EVERY_MS && link_send("energy")) {
        s_energy_ask = false;
        s_energy_ms = s_last_send_ms = now;
    }

    if (!targets_from_ha()) { demo_follow(now); demo_goals(now); }
}

bool app_busy(void)
{
    target_t *t = targets_get(s_sel);
    bool goals = false;
    for (int i = 0; i < targets_count() && !goals; i++) goals = s_goal[i] >= 0;
    return ((s_send_pending || s_goal_pending) && link_connected())
        || (!targets_from_ha() && ((t && t->actual != s_cmd) || goals));
}
