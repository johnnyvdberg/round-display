#include "app.h"
#include <stdio.h>
#include <string.h>
#include "ui.h"
#include "targets.h"
#include "link.h"

#define SEND_EVERY_MS      150   /* at most ~7 "set" messages per second while turning */
#define ADOPT_AFTER_MS    2000   /* a state from HA replaces the knob's value once it rests */
#define DEMO_MS_PER_STEP    60   /* demo devices: "actual" follows at ~17 steps/s */

/* requests from the LVGL task (ui callbacks) to the app task */
#define REQ_NONE  (-1)
#define REQ_TAP   1000           /* else: a slot to open */

static int s_room;               /* room on the home screen */
static int s_sel;                /* device on the dial */
static int s_cmd;                /* its commanded step index (the knob's value) */
static bool s_dial;              /* the dial is showing, else home */
static int8_t s_last[ROOMS_MAX]; /* last device opened in each room, -1 = none */
static bool s_at_limit;
static uint32_t s_last_turn_ms, s_last_send_ms, s_demo_ms;
static bool s_send_pending, s_was_connected;
static volatile int s_req = REQ_NONE;

static int accel(uint32_t dt_ms, int steps)
{
    int k = dt_ms < 12 ? 4 : dt_ms < 30 ? 2 : 1;
    if (steps > 200) k *= steps / 100;       /* fine ranges: a fast spin still crosses them */
    return k;
}

/* copy at most n-1 bytes without cutting a UTF-8 sequence */
static void copy_text(char *dst, const char *src, size_t n)
{
    size_t len = strlen(src);
    if (len > n - 1) {
        len = n - 1;
        while (len && ((unsigned char)src[len] & 0xC0) == 0x80) len--;
    }
    memcpy(dst, src, len);
    dst[len] = 0;
}

/* ------------------------------------------------------------ wording ---- */
static int shown_index(int slot, const target_t *t) { return slot == s_sel ? s_cmd : t->actual; }

static const char *cover_word(const target_t *t)
{
    if (t->state[0] && strcmp(t->state, "open") && strcmp(t->state, "closed")) return t->state;  /* opening */
    return target_is_on(t) ? "open" : "closed";
}

static void climate_sub(const target_t *t, int index, char *buf, size_t n)
{
    char v[16];
    int tenths = target_value(t, index);           /* "22°", "21.5°": no ".0" in a sentence */
    target_format_tenths(tenths, tenths % 10 != 0, v, sizeof v - 8);
    strncat(v, t->unit, sizeof v - strlen(v) - 1);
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
    case DOM_MEDIA:   snprintf(buf, n, "%s", t->state[0] ? t->state : v); break;
    case DOM_CLIMATE: climate_sub(t, idx, buf, n); break;
    default:          snprintf(buf, n, "%s", v); break;
    }
}

/* the line under a device's number when nothing is moving */
static void state_word(const target_t *t, char *buf, size_t n)
{
    char v[12];
    buf[0] = 0;
    switch (t->dom) {
    case DOM_LIGHT:
    case DOM_FAN:   if (!target_is_on(t)) snprintf(buf, n, "off"); break;
    case DOM_COVER: snprintf(buf, n, "%s", cover_word(t)); break;
    case DOM_CLIMATE:
        if (t->has_current) {
            target_format_tenths(t->current, t->current % 10 != 0, v, sizeof v);
            if (t->state[0] && strcmp(t->state, "idle")) snprintf(buf, n, "%s \xC2\xB7 room %s%s", t->state, v, t->unit);
            else snprintf(buf, n, "room %s%s", v, t->unit);
        } else {
            snprintf(buf, n, "%s", t->state);
        }
        break;
    default:        snprintf(buf, n, "%s", t->state); break;
    }
}

static uint8_t dom_icon(uint8_t dom)
{
    switch (dom) {
    case DOM_LIGHT:   return UI_ICON_LIGHT;
    case DOM_COVER:   return UI_ICON_COVER;
    case DOM_FAN:     return UI_ICON_FAN;
    case DOM_MEDIA:   return UI_ICON_MEDIA;
    case DOM_CLIMATE: return UI_ICON_CLIMATE;
    case DOM_NUMBER:  return UI_ICON_NUMBER;
    default:          return UI_ICON_OTHER;
    }
}

static const char *dom_group(uint8_t dom)
{
    switch (dom) {
    case DOM_LIGHT:   return "Lights";
    case DOM_COVER:   return "Blinds";
    case DOM_FAN:     return "Fans";
    case DOM_MEDIA:   return "Speakers";
    case DOM_CLIMATE: return "Heating";
    default:          return "Other";
    }
}

/* ------------------------------------------------------------ home ---- */
static void build_room(int room, ui_room_t *r)
{
    memset(r, 0, sizeof *r);
    copy_text(r->room, targets_room_name(room), sizeof r->room);
    int n = targets_count(), on = 0, total = 0, climate = -1;
    for (int i = 0; i < n; i++) {
        target_t *t = targets_get(i);
        if (t->room != room) continue;
        total++;
        if (t->dom == DOM_CLIMATE) { if (climate < 0 && t->has_current) climate = i; }
        else if (target_is_on(t)) on++;
    }

    /* the big number: the room's temperature, else how many devices are on */
    if (climate >= 0) {
        target_t *t = targets_get(climate);
        target_format_tenths(t->current, t->current % 10 != 0, r->value, sizeof r->value);
        copy_text(r->unit, t->unit, sizeof r->unit);
        if (shown_index(climate, t) >= 0) climate_sub(t, shown_index(climate, t), r->sub, sizeof r->sub);
    } else if (on == 0) {
        snprintf(r->value, sizeof r->value, "Off");
    } else {
        snprintf(r->value, sizeof r->value, "%d", on);
        int others = total;
        snprintf(r->sub, sizeof r->sub, on == others ? (others == 1 ? "on" : "all on") : "of %d on", others);
    }

    /* rows: one per kind of device, in list order; a kind with one device shows its name */
    uint8_t done = 0;
    for (int i = 0; i < n && r->rows < UI_ROWS; i++) {
        target_t *t = targets_get(i);
        if (t->room != room || i == climate || (done & (1u << t->dom))) continue;
        done |= (uint8_t)(1u << t->dom);
        int count = 0, count_on = 0;
        for (int k = 0; k < n; k++) {
            target_t *o = targets_get(k);
            if (o->room == room && o->dom == t->dom && k != climate) { count++; count_on += target_is_on(o); }
        }
        if (count == 1 || t->dom == DOM_OTHER || t->dom == DOM_NUMBER) {
            copy_text(r->row[r->rows].key, target_short_name(t), sizeof r->row[0].key);
            row_value(i, t, r->row[r->rows].val, sizeof r->row[0].val);
            if (count > 1) done &= (uint8_t)~(1u << t->dom);   /* each one gets its own row */
        } else {
            copy_text(r->row[r->rows].key, dom_group(t->dom), sizeof r->row[0].key);
            snprintf(r->row[r->rows].val, sizeof r->row[0].val, "%d of %d %s", count_on, count,
                     t->dom == DOM_COVER ? "open" : t->dom == DOM_MEDIA ? "playing" : "on");
        }
        r->rows++;
    }
}

static void show_home(void)
{
    static ui_room_t r;                      /* app task only */
    if (s_room >= targets_room_count()) s_room = 0;
    build_room(s_room, &r);
    if (plat_lock()) {
        ui_set_room(&r);
        ui_show_home();
        plat_unlock();
    }
    s_dial = false;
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
    state_word(t, st, sizeof st);
    ui_set_state(st);
}

static void show_target(void)
{
    target_t *t = targets_get(s_sel);
    if (!t) return;
    if (t->actual >= 0) s_cmd = t->actual;
    if (s_cmd > target_steps(t)) s_cmd = target_steps(t);
    if (plat_lock()) {
        ui_set_target(targets_room_name(t->room), target_short_name(t), t->unit, target_steps(t));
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

/* a turn not sent yet goes out now, before the knob moves on to another device */
static void flush_send(void)
{
    if (!s_send_pending) return;
    s_send_pending = false;
    target_t *t = targets_get(s_sel);
    if (!t || !link_connected()) return;
    char msg[32], v[16];
    target_format(t, s_cmd, false, v, sizeof v);
    snprintf(msg, sizeof msg, "set %d %s", s_sel, v);
    if (link_send(msg)) s_last_send_ms = plat_ms();
}

static void open_device(int slot)
{
    target_t *t = targets_get(slot);
    if (!t) return;
    flush_send();
    s_sel = slot;
    s_room = t->room;
    if (t->room >= 0 && t->room < ROOMS_MAX) s_last[t->room] = (int8_t)slot;
    s_at_limit = false;
    show_target();
    if (plat_lock()) { ui_show_dial(); plat_unlock(); }
    s_dial = true;
}

static int first_in_room(int room)
{
    int last = room >= 0 && room < ROOMS_MAX ? s_last[room] : -1;
    target_t *t = targets_get(last);
    if (t && t->room == room) return last;
    for (int i = 0; i < targets_count(); i++)
        if (targets_get(i)->room == room) return i;
    return -1;
}

void app_init(void)
{
    targets_demo();
    memset(s_last, -1, sizeof s_last);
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
    flush_send();
    if (plat_lock()) { ui_close_settings(); plat_unlock(); }
    show_home();
}

/* ------------------------------------------------------------------ knob ---- */
void app_knob(int delta, uint32_t dt_ms)
{
    bool home = false, dial = false;
    if (plat_lock()) { home = ui_home_active(); dial = ui_dial_active(); plat_unlock(); }

    if (home) {                              /* through the rooms, round and round */
        int n = targets_room_count();
        if (n < 2) {
            if (!s_at_limit) { s_at_limit = true; plat_haptic(PLAT_LIMIT); }
            return;
        }
        s_at_limit = false;
        s_room = (s_room + (delta > 0 ? 1 : n - 1)) % n;
        plat_haptic(PLAT_TICK);
        show_home();
        return;
    }
    if (!dial) return;                       /* menu, settings, Wi-Fi or USB screen */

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

/* ------------------------------------------------------ ui callbacks ---- */
void app_on_tap(void) { s_req = REQ_TAP; plat_poke(); }
void app_on_menu_pick(int id) { s_req = id; plat_poke(); }
void app_on_menu_hover(int id) { plat_haptic(PLAT_TICK); }

/* The display lock is held: the device list can't change under us. */
void app_on_menu(void)
{
    static ui_menu_item_t items[UI_MENU_MAX];
    int room = s_dial ? (targets_get(s_sel) ? targets_get(s_sel)->room : s_room) : s_room;
    int count = 0;
    for (int i = 0; i < targets_count() && count < UI_MENU_MAX - 1; i++) {
        target_t *t = targets_get(i);
        if (t->room != room) continue;
        ui_menu_item_t *it = &items[count++];
        memset(it, 0, sizeof *it);
        it->id = (int16_t)i;
        it->icon = dom_icon(t->dom);
        copy_text(it->label, target_short_name(t), sizeof it->label);
        int idx = shown_index(i, t);
        if (idx >= 0) {
            target_format(t, idx, false, it->value, sizeof it->value);
            copy_text(it->unit, t->unit, sizeof it->unit);
        }
        char st[40];
        if (t->dom == DOM_CLIMATE) snprintf(st, sizeof st, "%s", t->state);   /* room temp: too long here */
        else state_word(t, st, sizeof st);
        copy_text(it->state, st, sizeof it->state);
    }
    plat_haptic(PLAT_SELECT);
    ui_menu_show(targets_room_name(room), items, count);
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

static void handle_request(void)
{
    int req = s_req;
    if (req == REQ_NONE) return;
    s_req = REQ_NONE;
    if (req == REQ_TAP) {
        if (s_dial) { flush_send(); show_home(); return; }
        int slot = first_in_room(s_room);
        if (slot >= 0) { plat_haptic(PLAT_SELECT); open_device(slot); }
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
        if (up) link_send("sync");           /* HA answers with the list and all states */
        show_link();
    }

    /* Under the display lock: the menu (LVGL task) reads the device list. */
    char line[LINK_LINE_MAX];
    bool refresh = false, home_dirty = false;
    bool locked = plat_lock();
    while (link_recv(line, sizeof line)) {
        int slot;
        switch (targets_apply(line, &slot)) {
        case TGT_LIST:
            if (s_sel >= targets_count()) s_sel = 0;
            memset(s_last, -1, sizeof s_last);
            s_send_pending = false;           /* meant for the old list */
            refresh = home_dirty = true;
            show_link();
            break;
        case TGT_DEF:
        case TGT_ROOM:
            if (slot == s_sel) refresh = true;
            home_dirty = true;
            break;
        case TGT_STATE: {
            target_t *t = targets_get(slot);
            if (t->room == s_room) home_dirty = true;
            if (slot != s_sel || refresh) break;
            if (!s_send_pending && now - s_last_turn_ms > ADOPT_AFTER_MS && t->actual >= 0) {
                s_cmd = t->actual;           /* changed elsewhere (app, switch, automation) */
                show_value(t);
            }
            show_actual(t);
            break;
        }
        default:
            break;
        }
    }
    if (locked) plat_unlock();
    if (refresh) show_target();
    if (home_dirty && !s_dial) show_home();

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
