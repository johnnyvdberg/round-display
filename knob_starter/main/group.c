/*
 * group.c — a room's curtains or lights on one screen (ui_show_covers), and the "goals" that
 * send several devices somewhere at once. Each kind is a group_ops_t; app.c only calls the
 * group_* functions in app_int.h.
 *
 * Curtains: turning left opens. With no ring selected the knob steps the whole room through
 * the presets: one detent to the next more open (left) or more closed (right) preset. A tap on
 * a ring hands the knob to that cover alone, a tap in the middle goes back to all of them.
 *
 * Lights: the room's scenes first, if it has any: one detent to the next scene, left of the first
 * one is Off. A tap on the ring switches to one ring, the room's brightness (the lights on
 * average, off counting as 0): turning dims or brightens every light of the room to the same
 * level; at 0 they are off. Lights, scenes and curtains get their new level once the knob rests
 * (KNOB_SETTLE_MS, COVER_SETTLE_MS): one message per turn, and lights fade there themselves.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_int.h"
#include "link.h"

#define PRESET_SLACK 2                   /* % a cover may be off and still be at a preset */
#define SCENE_NONE (-2)

typedef struct { int8_t pct; bool pending; uint32_t ms; } goal_t;   /* pct -1 = none; ms: set */

typedef struct {
    target_dom_t dom;
    void (*collect)(void);               /* the room's devices of this kind */
    void (*show)(void);                  /* everything on the screen; display lock held */
    void (*open)(int slot);
    void (*step)(int delta, uint32_t dt_ms);
    void (*ring)(int k);
    bool (*tap)(void);
    void (*menu_state)(ui_menu_item_t *it, int on, int n);
} group_ops_t;

static const group_ops_t COVERS, LIGHTS;
static const group_ops_t *s_g = &COVERS;   /* what the screen shows */

/* per slot, s_cap of each (grown with the device list) */
static int s_cap;
static goal_t *s_goal;                   /* where a cover or light was sent */
static int *s_cov, *s_lit, *s_scn;       /* the room's covers, lights, scenes */
static const char **s_names;             /* lights: "Off" and the scenes' names (s_cap + 1) */
static int s_cov_n, s_lit_n, s_scn_n;
static uint32_t s_goal_ms, s_demo_goal_ms;

static int s_ring = -1;                  /* curtains: ring the knob drives, -1 = all of them */
static int s_order[PRESETS_MAX], s_order_n;  /* presets, most open first */
static int s_preset = -1;                /* preset (its k, not its place in s_order) last chosen
                                            by turning: s_order is sorted again as covers move */

static bool s_scenes_on;                 /* lights: the knob steps through the scenes */
static int s_lcmd;                       /* brightness the knob asked for, 0-100 */
static int s_scene = SCENE_NONE;         /* last chosen: index in s_scn, -1 = Off */

static const group_ops_t *ops_for(int dom) { return dom == DOM_LIGHT ? &LIGHTS : dom == DOM_COVER ? &COVERS : NULL; }
bool group_has(int dom) { return ops_for(dom) != NULL; }

static void refresh(void)
{
    if (!plat_lock()) return;
    s_g->show();
    plat_unlock();
}

/* ----------------------------------------------------------------- goals ---- */
static int pct_of(const target_t *t, int index)
{
    if (index < 0) return -1;
    int range = t->max - t->min;
    return range > 0 ? ((target_value(t, index) - t->min) * 100 + range / 2) / range : 0;
}

static int pct_index(const target_t *t, int pct) { return target_index(t, t->min + pct * (t->max - t->min) / 100); }

static bool is_moving(const target_t *t) { return !strcmp(t->state, "opening") || !strcmp(t->state, "closing"); }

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
    for (int c = 0; c < n; c++) if (s_goal[slots[c]].pct >= 0) return true;
    return false;
}

/* send a device to pct (0-100) without the dial: as the link takes it (group_send) */
static void goal_set(int slot, int pct)
{
    s_goal[slot].pct = (int8_t)pct;
    s_goal[slot].pending = targets_from_ha();
    s_goal[slot].ms = s_goal_ms = plat_ms();
}

static void goal_clear(int slot) { s_goal[slot] = (goal_t){ -1, false, 0 }; }

/* the slots there is per-slot state for: all of them, unless memory ran out (group_list) */
static int slots(void) { return MIN2(targets_count(), s_cap); }

/* where preset k is in s_order, -1 if nowhere */
static int order_of(int k)
{
    for (int o = 0; o < s_order_n; o++) if (s_order[o] == k) return o;
    return -1;
}

bool group_list(int count)
{
    if (count > s_cap) {
        int cap = MAX2(count, 16);
        goal_t *g = realloc(s_goal, (size_t)cap * sizeof *g);
        if (g) s_goal = g;
        int *a = realloc(s_cov, (size_t)cap * sizeof *a);
        if (a) s_cov = a;
        int *b = realloc(s_lit, (size_t)cap * sizeof *b);
        if (b) s_lit = b;
        int *c = realloc(s_scn, (size_t)cap * sizeof *c);
        if (c) s_scn = c;
        const char **d = realloc(s_names, (size_t)(cap + 1) * sizeof *d);
        if (d) s_names = d;
        if (!g || !a || !b || !c || !d) return false;
        s_cap = cap;
    }
    for (int i = 0; i < s_cap; i++) goal_clear(i);
    s_cov_n = s_lit_n = s_scn_n = 0;
    s_ring = s_preset = -1;
    s_scene = SCENE_NONE;
    return true;
}

/* Goals go out as the link takes them; devices of one kind going to the same value share one
 * message, "set 0,1,2 40" (one service call in Home Assistant, not one per light). */
void group_send(uint32_t now)
{
    if (!app_may_send(now)) return;
    int n = slots(), first = -1;
    /* nothing while the knob turns: lights, scenes and curtains go once it rests (s_goal_ms
     * is the last detent's goal) */
    for (int i = 0; i < n && first < 0; i++)
        if (s_goal[i].pending && app_settled(targets_get(i)->dom, now, s_goal_ms)) first = i;
    if (first < 0) return;
    const target_t *t = targets_get(first);
    char msg[LINK_LINE_MAX], v[16], w[16];
    target_format(t, pct_index(t, s_goal[first].pct), false, v, sizeof v);
    size_t len = (size_t)snprintf(msg, sizeof msg, "set %d", first);
    int count = 1;
    for (int i = first + 1; i < n && len + 16 + strlen(v) < sizeof msg; i++) {
        const target_t *o = targets_get(i);
        if (!s_goal[i].pending || o->dom != t->dom) continue;
        target_format(o, pct_index(o, s_goal[i].pct), false, w, sizeof w);
        if (strcmp(w, v)) continue;
        len += (size_t)snprintf(msg + len, sizeof msg - len, ",%d", i);
        count++;
    }
    snprintf(msg + len, sizeof msg - len, " %s", v);
    if (!app_send(msg, t->dom == DOM_LIGHT ? count : 0)) return;
    /* the slots in msg: pending, same kind, same value, from first on */
    for (int i = first, left = count; i < n && left; i++) {
        const target_t *o = targets_get(i);
        if (!s_goal[i].pending || o->dom != t->dom) continue;
        target_format(o, pct_index(o, s_goal[i].pct), false, w, sizeof w);
        if (strcmp(w, v)) continue;
        s_goal[i].pending = false;
        if (o->dom == DOM_SCENE) s_goal[i].pct = -1;    /* turned on: nothing to wait for */
        left--;
    }
}

/* a cover or light reported in: its goal is done when it got there, or when it stopped */
static void goal_check(int slot)
{
    const target_t *t = targets_get(slot);
    if (s_goal[slot].pct < 0 || s_goal[slot].pending) return;
    if (ABS(pct_of(t, t->actual) - s_goal[slot].pct) <= PRESET_SLACK / 2
        || (!is_moving(t) && plat_ms() - s_goal[slot].ms > 2 * ADOPT_AFTER_MS))
        s_goal[slot].pct = -1;
}

/* Goals that no state line ends: a light that was on already (Home Assistant reports no
 * change), a cover sent where it was. They end on time, as goal_check() would. */
bool group_expire(uint32_t now)
{
    bool shown = false;
    for (int i = 0; i < slots(); i++) {
        if (s_goal[i].pct < 0 || s_goal[i].pending || now - s_goal[i].ms <= 2 * ADOPT_AFTER_MS) continue;
        const target_t *t = targets_get(i);
        if (is_moving(t)) continue;
        s_goal[i].pct = -1;
        shown |= t->room == app_room && (t->dom == s_g->dom || (s_g->dom == DOM_LIGHT && t->dom == DOM_SCENE));
    }
    return shown;
}

bool group_state(int slot)
{
    const target_t *t = targets_get(slot);
    if (!t || !group_has(t->dom) || slot >= s_cap) return false;
    goal_check(slot);
    return t->room == app_room && t->dom == s_g->dom;
}

void group_update(void)
{
    s_g->collect();
    refresh();
}

bool group_busy(bool sending)
{
    for (int i = 0; i < slots(); i++)
        if (sending ? s_goal[i].pending : s_goal[i].pct >= 0) return true;
    return false;
}

/* -------------------------------------------------------------- curtains ---- */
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

static void covers_collect(void)
{
    s_cov_n = 0;
    for (int i = 0; i < slots(); i++)
        if (targets_get(i)->room == app_room && targets_get(i)->dom == DOM_COVER) s_cov[s_cov_n++] = i;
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
    if (s_preset >= s_order_n) s_preset = -1;     /* (s_preset is a k: still valid if < count) */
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
        int goal = s_goal[s_cov[k]].pct;
        if (k == s_ring && app_cmd != t->actual) goal = pct_of(t, app_cmd);
        ui_covers_ring(k, pct_of(t, t->actual), goal);
    }
    ui_covers_set(names, rings, s_ring);
    for (int o = 0; o < s_order_n; o++) pnames[o] = targets_preset_name(s_order[o]);

    char value[12] = "", state[40] = "";
    if (s_ring < 0) {
        int cur = goals_active(s_cov, s_cov_n) && s_preset >= 0 ? order_of(s_preset) : preset_at();
        for (int c = 0; c < s_cov_n && !state[0]; c++) {
            const target_t *t = targets_get(s_cov[c]);
            if (is_moving(t)) copy_utf8(state, t->state, sizeof state);
        }
        if (cur < 0) snprintf(value, sizeof value, "%d", avg_pct(s_cov, s_cov_n));
        ui_covers_text(APP_KIND[DOM_COVER].group, cur >= 0 ? pnames[cur] : "", value, state);
        ui_covers_presets(pnames, s_order_n, cur);
        return;
    }
    const target_t *t = targets_get(app_sel);
    int pct = pct_of(t, app_cmd), cur = -1;
    for (int o = 0; o < s_order_n && cur < 0; o++)
        if (target_preset_pos(t, s_order[o]) == pct) cur = o;
    target_format(t, app_cmd, false, value, sizeof value);
    if (t->actual >= 0 && t->actual != app_cmd) snprintf(state, sizeof state, "now %d%%", pct_of(t, t->actual));
    else if (cur >= 0) copy_utf8(state, pnames[cur], sizeof state);
    else copy_utf8(state, app_cover_word(t), sizeof state);
    ui_covers_text(target_short_name(t), "", value, state);
    ui_covers_presets(pnames, 0, -1);        /* one cover: the knob sets where, not a preset */
}

/* ring -1: all the room's covers */
static void select_ring(int ring)
{
    app_flush_send();
    s_ring = ring < MIN2(s_cov_n, UI_RINGS) ? ring : -1;
    app_at_limit = false;
    if (s_ring < 0) {
        app_sel = -1;                        /* the knob drives the group, no one device */
    } else {
        app_sel = s_cov[s_ring];
        const target_t *t = targets_get(app_sel);
        app_cmd = t->actual >= 0 ? t->actual : 0;
        goal_clear(app_sel);                 /* the knob drives it now */
    }
    refresh();
}

static void covers_open(int slot)
{
    s_ring = -1;
    s_preset = -1;
    covers_collect();
    int ring = -1;
    for (int k = 0; k < MIN2(s_cov_n, UI_RINGS); k++) if (s_cov[k] == slot) ring = k;
    select_ring(ring);
    if (plat_lock()) { ui_covers_fill(false); ui_show_covers(); plat_unlock(); }
}

/* one detent: the next preset that way, or (a ring selected) that cover alone */
static void covers_step(int delta, uint32_t dt_ms)
{
    if (s_ring >= 0) {
        if (app_dial_step(-delta, dt_ms)) refresh();     /* turning left opens */
        return;
    }
    uint32_t now = plat_ms();
    int next = -1;
    if (s_preset >= 0 && (goals_active(s_cov, s_cov_n) || now - s_goal_ms < ADOPT_AFTER_MS)) {
        next = order_of(s_preset) + (delta < 0 ? -1 : 1);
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
        app_hit_limit();
        return;
    }
    app_at_limit = false;
    s_preset = s_order[next];
    for (int c = 0; c < s_cov_n; c++) {
        int pos = target_preset_pos(targets_get(s_cov[c]), s_order[next]);
        if (pos >= 0) goal_set(s_cov[c], pos);
    }
    plat_haptic(PLAT_ACTION);
    refresh();
}

static void covers_ring(int k) { select_ring(k == s_ring ? -1 : k); }

/* a press anywhere: all of them -> the first ring alone -> the next ... -> all of them again */
static bool covers_tap(void)
{
    int n = MIN2(s_cov_n, UI_RINGS);
    if (n < 2) return true;                  /* one cover: it is all of them already */
    plat_haptic(PLAT_SELECT);
    select_ring(s_ring + 1 < n ? s_ring + 1 : -1);
    return true;
}

static void covers_menu_state(ui_menu_item_t *it, int on, int n)
{
    if (n > 1) app_count_text(on, n, DOM_COVER, it->state, sizeof it->state);
}

/* ---------------------------------------------------------------- lights ---- */
static void lights_collect(void)
{
    s_lit_n = s_scn_n = 0;
    for (int i = 0; i < slots(); i++) {
        const target_t *t = targets_get(i);
        if (t->room != app_room) continue;
        if (t->dom == DOM_LIGHT) s_lit[s_lit_n++] = i;
        if (t->dom == DOM_SCENE) s_scn[s_scn_n++] = i;
    }
    if (s_scene >= s_scn_n) s_scene = SCENE_NONE;
}

static void lights_to(int pct)
{
    for (int c = 0; c < s_lit_n; c++) goal_set(s_lit[c], pct);
}

/* the curtains' screen with one ring */
static void lights_show(void)
{
    static const char *const none[UI_RINGS] = { "", "", "" };
    bool moving = goals_active(s_lit, s_lit_n);
    int avg = avg_pct(s_lit, s_lit_n), shown = moving ? s_lcmd : avg;
    ui_covers_set(none, 1, s_scenes_on ? -1 : 0);
    ui_covers_ring(0, avg, moving ? s_lcmd : -1);

    s_names[0] = "Off";
    for (int k = 0; k < s_scn_n; k++) s_names[1 + k] = target_short_name(targets_get(s_scn[k]));
    ui_covers_presets(s_names, s_scenes_on ? 1 + s_scn_n : 0, s_scene == SCENE_NONE ? -1 : s_scene + 1);

    char value[12] = "", state[40] = "";
    const char *big = "";
    const char *scene = s_scene >= 0 ? s_names[1 + s_scene] : "Off";
    if (s_scenes_on && s_scene != SCENE_NONE) {
        big = scene;
        if (shown > 0 && s_scene >= 0) snprintf(state, sizeof state, "%d%%", shown);
    } else if (shown == 0) {
        big = "Off";
    } else {
        snprintf(value, sizeof value, "%d", shown);
        if (s_scene >= 0) copy_utf8(state, scene, sizeof state);
    }
    ui_covers_text(s_scenes_on ? "Scenes" : APP_KIND[DOM_LIGHT].group, big, value, state);
}

static void lights_open(int slot)
{
    (void)slot;                              /* all of them, always */
    app_sel = -1;
    app_at_limit = false;
    lights_collect();
    s_scenes_on = s_scn_n > 0;               /* scenes first */
    if (s_lit_n) app_remember(s_lit[0]);
    if (plat_lock()) { ui_covers_fill(true); lights_show(); ui_show_covers(); plat_unlock(); }
}

static void lights_step(int delta, uint32_t dt_ms)
{
    uint32_t now = plat_ms();
    if (s_scenes_on) {
        int next = s_scene == SCENE_NONE ? (delta > 0 ? 0 : -1) : s_scene + (delta > 0 ? 1 : -1);
        if (next < -1 || next >= s_scn_n) {
            app_hit_limit();
            return;
        }
        app_at_limit = false;
        s_scene = next;
        for (int k = 0; k < s_scn_n; k++) goal_clear(s_scn[k]);   /* only the one it rests on goes out */
        if (next < 0) {
            lights_to(0);
            s_lcmd = 0;
        } else {                             /* the scene decides where the lights go */
            for (int c = 0; c < s_lit_n; c++) goal_clear(s_lit[c]);
            goal_set(s_scn[next], 100);      /* "set <scene> 1" */
        }
        plat_haptic(PLAT_ACTION);
        refresh();
        return;
    }
    if (!goals_active(s_lit, s_lit_n) && now - app_last_turn_ms > ADOPT_AFTER_MS) s_lcmd = avg_pct(s_lit, s_lit_n);
    int next = s_lcmd + (delta > 0 ? 1 : -1) * app_accel(delta, dt_ms, 100);
    next = MAX2(0, MIN2(100, next));
    if (next == s_lcmd) {
        app_hit_limit();
        return;
    }
    app_at_limit = false;
    plat_haptic(app_passes(s_lcmd, next, 50) ? PLAT_MARK : app_tick_feel(dt_ms));
    s_lcmd = next;
    app_last_turn_ms = now;
    s_scene = SCENE_NONE;                    /* not the scene any more */
    for (int k = 0; k < s_scn_n; k++) goal_clear(s_scn[k]);
    lights_to(next);
    refresh();
}

static void lights_ring(int k)               /* brightness <-> scenes */
{
    (void)k;
    s_scenes_on = !s_scenes_on;
    app_at_limit = false;
    refresh();
}

static bool lights_tap(void)                 /* a press anywhere: scenes <-> brightness */
{
    plat_haptic(PLAT_SELECT);
    lights_ring(0);
    return true;
}

static void lights_menu_state(ui_menu_item_t *it, int on, int n)
{
    if (s_scene >= 0 && s_scene < s_scn_n && targets_get(s_scn[s_scene])->room == app_room)
        copy_utf8(it->state, target_short_name(targets_get(s_scn[s_scene])), sizeof it->state);
    else if (n > 1)
        app_count_text(on, n, DOM_LIGHT, it->state, sizeof it->state);
}

static const group_ops_t COVERS = { DOM_COVER, covers_collect, covers_show, covers_open, covers_step,
                                    covers_ring, covers_tap, covers_menu_state };
static const group_ops_t LIGHTS = { DOM_LIGHT, lights_collect, lights_show, lights_open, lights_step,
                                    lights_ring, lights_tap, lights_menu_state };

/* ------------------------------------------------------------------- API ---- */
void group_open(int dom, int room, int slot)
{
    const group_ops_t *g = ops_for(dom);
    if (!g) return;
    app_flush_send();
    s_g = g;
    app_room = room;
    g->open(slot);
}

void group_knob(int delta, uint32_t dt_ms) { s_g->step(delta, dt_ms); }

void group_ring(int k)
{
    plat_haptic(PLAT_SELECT);
    s_g->ring(k);
}

bool group_tap(void) { return s_g->tap(); }

/* The menu's Lights or Curtains item: all of the room's devices of that kind in one. */
void group_menu_item(int dom, ui_menu_item_t *it)
{
    int n = 0, on = 0, first = -1, sum = 0;
    for (int i = 0; i < targets_count(); i++) {
        const target_t *t = targets_get(i);
        if (t->room != app_room || t->dom != dom) continue;
        if (first < 0) first = i;
        n++;
        on += target_is_on(t);
        sum += target_is_on(t) ? MAX2(pct_of(t, t->actual), 0) : 0;
    }
    memset(it, 0, sizeof *it);
    it->id = (int16_t)(dom == DOM_LIGHT ? APP_MENU_LIGHTS : APP_MENU_COVERS);
    it->icon = APP_KIND[dom].icon;
    copy_utf8(it->label, n == 1 ? target_short_name(targets_get(first)) : APP_KIND[dom].group, sizeof it->label);
    if (n == 0) return;
    if (on == 0) {
        copy_utf8(it->value, dom == DOM_LIGHT ? "Off" : "Closed", sizeof it->value);
        return;
    }
    snprintf(it->value, sizeof it->value, "%d", (sum + n / 2) / n);
    copy_utf8(it->unit, "%", sizeof it->unit);
    ops_for(dom)->menu_state(it, on, n);
}

/* ------------------------------------------------------------------ demo ---- */
void group_demo(uint32_t now)
{
    if (now - s_demo_goal_ms < DEMO_MS_PER_STEP) return;
    s_demo_goal_ms = now;
    bool here = false;                       /* a device in the shown room moved */
    for (int i = 0; i < slots(); i++) {
        target_t *t = targets_get(i);
        if (s_goal[i].pct < 0 || i == app_sel) continue;
        if (t->dom == DOM_SCENE) {           /* the demo's scenes: their room's lights to a level */
            int pct = targets_demo_scene_pct(t);
            s_goal[i].pct = -1;
            for (int k = 0; pct >= 0 && k < slots(); k++)
                if (targets_get(k)->dom == DOM_LIGHT && targets_get(k)->room == t->room) goal_set(k, pct);
            if (pct >= 0 && t->room == app_room) s_lcmd = pct;
            continue;
        }
        int to = pct_index(t, s_goal[i].pct);
        if (t->actual != to) {
            t->actual += to > t->actual ? 1 : -1;
            app_demo_state(t);
            if (t->dom == DOM_COVER && t->actual != to) strcpy(t->state, to > t->actual ? "opening" : "closing");
            here |= t->room == app_room;
        }
        if (t->actual == to) s_goal[i].pct = -1;
    }
    if (here && app_view() == UI_VIEW_COVERS) refresh();
    if (here) app_refresh_home();
}
