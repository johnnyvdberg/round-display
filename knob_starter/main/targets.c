#include "targets.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>

#define LINE_MAX_SNAP 160            /* LINK_LINE_MAX: a "D" line with a long name */

static target_t *s_t;                 /* s_cap entries, s_count used; grows, never shrinks */
static int s_count, s_cap;
static int16_t *s_first;              /* rooms_rebuild: a device of each room (s_cap entries) */
static int s_version;
static bool s_from_ha;
static int s_room_count;
static char s_preset_name[PRESETS_MAX][PRESET_NAME_MAX + 1];
static int s_preset_count;            /* cover presets from HA ("N" lines) */
static int s_energy[EN_COUNT];
static uint16_t s_energy_has;         /* bit per energy_key_t */
static const char *const ENERGY_KEY[EN_COUNT] = {
    "grid", "solar", "battery", "home", "day_in", "day_out", "day_solar", "day_home",
    "gas_day", "gas_rate", "gas_avg",
};

static int s_car[CAR_COUNT];
static uint32_t s_car_has;            /* bit per car_key_t */
static char s_car_state[CAR_STATE_MAX + 1];
static charger_t s_chargers[CHARGERS_MAX];
static const char *const CAR_KEY[CAR_COUNT] = {
    "battery", "limit", "range", "power", "charging", "plugged", "wish",
    "inside", "outside", "climate", "locked", "doors", "windows", "trunk", "frunk", "sentry",
    "tyre_fl", "tyre_fr", "tyre_rl", "tyre_rr",
    "door_fl", "door_fr", "door_rl", "door_rr",
};

static void car_forget(void)
{
    s_car_has = 0;
    s_car_state[0] = 0;
    memset(s_chargers, 0, sizeof s_chargers);
}

static void set_default(target_t *t, const char *name)
{
    memset(t, 0, sizeof *t);
    strncpy(t->name, name, TARGET_NAME_MAX);
    strcpy(t->unit, "%");
    t->min = 0; t->max = 1000; t->step = 10;
    t->actual = -1;
    t->room = 0;
    memset(t->preset, -1, sizeof t->preset);
}


/* Rooms are Home Assistant's areas, in the order their first device comes in the list; the
 * knob never shows their names. Devices without an area share a room too. */
static void rooms_rebuild(void)
{
    s_room_count = 0;
    for (int i = 0; i < s_count; i++) {
        int r = 0;
        while (r < s_room_count && strcasecmp(s_t[s_first[r]].area, s_t[i].area) != 0) r++;
        if (r == s_room_count) s_first[s_room_count++] = (int16_t)i;
        s_t[i].room = (int16_t)r;
    }
    if (s_room_count == 0) s_room_count = 1;
}

/* room for n devices; false (and the list unchanged) if there is no memory for it */
static bool reserve(int n)
{
    if (n <= s_cap) return true;
    int cap = s_cap ? s_cap : 16;
    while (cap < n) cap *= 2;
    if (cap > TARGETS_LIMIT) cap = TARGETS_LIMIT;
    target_t *t = realloc(s_t, (size_t)cap * sizeof *t);
    if (!t) return false;
    s_t = t;
    int16_t *f = realloc(s_first, (size_t)cap * sizeof *f);
    if (!f) return false;
    s_first = f;
    s_cap = cap;
    return true;
}

static void demo(int i, const char *room, const char *name, target_dom_t dom, int pct, const char *state)
{
    target_t *t = &s_t[i];
    set_default(t, name);
    strcpy(t->area, room);
    t->dom = (uint8_t)dom;
    t->actual = pct / (t->step / 10);
    strcpy(t->state, state);
}

/* The demo's living room scenes and the brightness each gives its lights. */
static const struct { const char *name; int pct; } DEMO_SCENES[] = {
    { "Relax", 40 }, { "Read", 100 }, { "Concentrate", 80 }, { "Nightlight", 5 },
};

int targets_demo_scene_pct(const target_t *t)
{
    if (s_from_ha || t->dom != DOM_SCENE) return -1;
    for (size_t k = 0; k < sizeof DEMO_SCENES / sizeof DEMO_SCENES[0]; k++)
        if (strcmp(t->name, DEMO_SCENES[k].name) == 0) return DEMO_SCENES[k].pct;
    return -1;
}

void targets_demo(void)
{
    static const char *const names[] = { "Open", "Default", "Closed" };
    static const int8_t pos[3][3] = { { 100, 60, 0 }, { 100, 60, 0 }, { 100, 20, 0 } };
    if (!reserve(13)) return;
    s_count = 13;
    s_from_ha = false;
    demo(0,  "Living room", "Ceiling",      DOM_LIGHT,   70, "on");
    demo(1,  "Living room", "Floor lamp",   DOM_LIGHT,   40, "on");
    demo(2,  "Living room", "Window left",  DOM_COVER,   60, "open");
    demo(3,  "Living room", "Window right", DOM_COVER,   60, "open");
    demo(4,  "Living room", "Far side",     DOM_COVER,   20, "open");
    demo(5,  "Living room", "Heating",      DOM_CLIMATE, 0,  "heating");
    demo(6,  "Living room", "Speaker",      DOM_MEDIA,   34, "paused");
    for (int k = 0; k < 4; k++) demo(7 + k, "Living room", DEMO_SCENES[k].name, DOM_SCENE, 0, "scene");
    demo(11, "Bedroom",     "Lamp",         DOM_LIGHT,   0,  "off");
    demo(12, "Bedroom",     "Fan",          DOM_FAN,     0,  "off");
    s_preset_count = 3;
    for (int k = 0; k < 3; k++) {
        strcpy(s_preset_name[k], names[k]);
        for (int c = 0; c < 3; c++) s_t[2 + c].preset[k] = pos[c][k];
    }
    static const int en[EN_COUNT] = { -3000, 21000, -5000, 0, 32, 21, 60, 0, 24300, 4200, 31000 };   /* tenths */
    memcpy(s_energy, en, sizeof s_energy);
    s_energy_has = (1u << EN_GRID) | (1u << EN_SOLAR) | (1u << EN_BATTERY)
                 | (1u << EN_DAY_IN) | (1u << EN_DAY_OUT) | (1u << EN_DAY_SOLAR)
                 | (1u << EN_GAS_DAY) | (1u << EN_GAS_RATE) | (1u << EN_GAS_AVG);
    static const int car[CAR_COUNT] = { 640, 800, 3120, 110, 10, 10, 0,
                                        215, 82, 0, 10, 0, 0, 0, 0, 10, 29, 29, 28, 29, 0, 0, 0, 0 };
    memcpy(s_car, car, sizeof s_car);
    s_car_has = (uint32_t)((1ull << CAR_COUNT) - 1);
    strcpy(s_car_state, "charging");
    s_chargers[0] = (charger_t){ true, 2, 2, "Charger 1" };
    s_chargers[1] = (charger_t){ true, 0, 2, "Charger 2" };
    target_t *h = &s_t[5];
    strcpy(h->unit, "°");
    h->min = 70; h->max = 300; h->step = 5;
    h->actual = target_index(h, 220);
    h->has_current = true;
    h->current = 215;
    rooms_rebuild();
}

int targets_room_count(void) { return s_room_count; }
int targets_version(void) { return s_version; }

static volatile bool s_rooms_shown = true;
void targets_show_rooms(bool on) { s_rooms_shown = on; }
bool targets_rooms_shown(void) { return s_rooms_shown; }

const char *target_short_name(const target_t *t)
{
    size_t n = strlen(t->area);
    if (n && strlen(t->name) > n + 1 && t->name[n] == ' ' && strncasecmp(t->name, t->area, n) == 0)
        return t->name + n + 1;
    return t->name;
}

bool target_is_on(const target_t *t)
{
    if (t->dom == DOM_SCENE) return false;
    static const char *const off[] = { "off", "closed", "paused", "idle", "standby", "unavailable", "unknown" };
    if (!t->state[0]) return false;          /* no "X" yet */
    for (size_t i = 0; i < sizeof off / sizeof off[0]; i++)
        if (strcmp(t->state, off[i]) == 0) return false;
    return true;
}

int targets_preset_count(void) { return s_preset_count; }

const char *targets_preset_name(int k)
{
    return k >= 0 && k < s_preset_count ? s_preset_name[k] : "";
}

int target_preset_pos(const target_t *t, int k)
{
    return k >= 0 && k < s_preset_count ? t->preset[k] : -1;
}

bool targets_energy(energy_key_t k, int *tenths)
{
    if (k >= EN_COUNT || !(s_energy_has & (1u << k))) return false;
    *tenths = s_energy[k];
    return true;
}

bool targets_has_energy(void) { return s_energy_has & ((1u << EN_GRID) | (1u << EN_GAS_DAY)); }

bool targets_car(car_key_t k, int *tenths)
{
    if (k >= CAR_COUNT || !(s_car_has & (1u << k))) return false;
    *tenths = s_car[k];
    return true;
}

void targets_car_set(car_key_t k, int tenths)
{
    if (k >= CAR_COUNT) return;
    s_car[k] = tenths;
    s_car_has |= (uint32_t)(1u << k);
}

const char *targets_car_state(void) { return s_car_state; }

const charger_t *targets_charger(int k)
{
    return k >= 0 && k < CHARGERS_MAX && s_chargers[k].known ? &s_chargers[k] : NULL;
}

bool targets_has_car(void) { return s_car_has || s_chargers[0].known || s_chargers[1].known; }

bool targets_from_ha(void) { return s_from_ha; }
int targets_count(void) { return s_count; }
target_t *targets_get(int slot) { return slot >= 0 && slot < s_count ? &s_t[slot] : NULL; }

int target_steps(const target_t *t) { return (t->max - t->min) / t->step; }
int target_value(const target_t *t, int index) { return t->min + index * t->step; }

int target_index(const target_t *t, int tenths)
{
    if (tenths <= t->min) return 0;
    int i = (tenths - t->min + t->step / 2) / t->step;
    int n = target_steps(t);
    return i > n ? n : i;
}

/* integer formatting only: the preview has no printf with floats */
static size_t put_tenths(int v, bool decimals, char *buf, size_t n)
{
    char tmp[16];
    int len = 0;
    bool neg = v < 0;
    unsigned u = neg ? (unsigned)-v : (unsigned)v;
    if (!decimals) u = (u + 5) / 10 * 10;
    if (decimals) { tmp[len++] = (char)('0' + u % 10); tmp[len++] = '.'; }
    u /= 10;
    do { tmp[len++] = (char)('0' + u % 10); u /= 10; } while (u);
    if (neg) tmp[len++] = '-';
    size_t o = 0;
    while (len && o + 1 < n) buf[o++] = tmp[--len];
    buf[o] = 0;
    return o;
}

void target_format_tenths(int tenths, const char *unit, char *buf, size_t n)
{
    if (!n) return;
    size_t o = put_tenths(tenths, tenths % 10 != 0, buf, n);
    strncat(buf + o, unit, n - o - 1);
}

void target_format(const target_t *t, int index, bool with_unit, char *buf, size_t n)
{
    if (!n) return;
    size_t o = put_tenths(target_value(t, index), t->step % 10 != 0, buf, n);
    if (with_unit) strncat(buf + o, t->unit, n - o - 1);
}

/* ------------------------------------------------------------- parsing ---- */
static void skip_ws(const char **p) { while (**p == ' ') (*p)++; }

static bool parse_int(const char **p, int *out)
{
    skip_ws(p);
    bool neg = **p == '-';
    if (neg) (*p)++;
    if (**p < '0' || **p > '9') return false;
    long v = 0;
    while (**p >= '0' && **p <= '9') { if (v < 100000000) v = v * 10 + (**p - '0'); (*p)++; }
    *out = (int)(neg ? -v : v);
    return true;
}

/* "21.5", "-3", "42.25" -> tenths, rounded */
static bool parse_tenths(const char **p, int *out)
{
    skip_ws(p);
    bool neg = **p == '-';
    if (neg) (*p)++;
    if ((**p < '0' || **p > '9') && **p != '.') return false;
    long v = 0;
    while (**p >= '0' && **p <= '9') { if (v < 10000000) v = v * 10 + (**p - '0'); (*p)++; }
    v *= 10;
    if (**p == '.') {
        (*p)++;
        if (**p >= '0' && **p <= '9') { v += **p - '0'; (*p)++; }
        if (**p >= '5' && **p <= '9') v++;              /* round on the second decimal */
        while (**p >= '0' && **p <= '9') (*p)++;
    }
    *out = (int)(neg ? -v : v);
    return true;
}

static size_t word(const char **p, char *out, size_t n)
{
    skip_ws(p);
    size_t o = 0;
    while (**p && **p != ' ') { if (o + 1 < n) out[o++] = **p; (*p)++; }
    out[o] = 0;
    return o;
}

void copy_utf8(char *dst, const char *src, size_t size)
{
    size_t n = strlen(src);
    if (n > size - 1) {
        n = size - 1;
        while (n && ((unsigned char)src[n] & 0xC0) == 0x80) n--;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

static bool s_has_home;
static double s_home_lat, s_home_lon;

bool targets_home(double *lat, double *lon)
{
    if (!s_has_home) return false;
    *lat = s_home_lat;
    *lon = s_home_lon;
    return true;
}

static const struct { const char *word; target_dom_t dom; } kinds[] = {
    { "light", DOM_LIGHT }, { "cover", DOM_COVER }, { "fan", DOM_FAN },
    { "media_player", DOM_MEDIA }, { "climate", DOM_CLIMATE },
    { "number", DOM_NUMBER }, { "input_number", DOM_NUMBER }, { "scene", DOM_SCENE },
};

tgt_change_t targets_apply(const char *line, int *slot)
{
    const char *p = line + 1;
    int i = 0;
    *slot = -1;
    switch (line[0]) {
    case 'V':
        if (!parse_int(&p, &s_version)) s_version = 0;
        return TGT_VERSION;
    case 'Z':
        return !line[1] || line[1] == ' ' ? TGT_END : TGT_NONE;
    case 'H': {
        char *e1, *e2;
        double lat = strtod(p, &e1), lon = strtod(e1, &e2);
        if (e1 == p || e2 == e1 || lat < -90 || lat > 90 || lon < -180 || lon > 180) return TGT_NONE;
        s_home_lat = lat;
        s_home_lon = lon;
        s_has_home = true;
        return TGT_HOME;
    }
    case 'L': {
        int n;
        if (!parse_int(&p, &n) || n < 0) return TGT_NONE;
        if (n > TARGETS_LIMIT) n = TARGETS_LIMIT;
        if (!reserve(n)) n = s_cap;             /* out of memory: the first ones */
        for (int k = 0; k < n; k++) set_default(&s_t[k], "...");
        s_count = n;
        s_from_ha = true;
        s_preset_count = 0;
        s_energy_has = 0;
        car_forget();
        if (n == 0) targets_demo();            /* nothing picked in Home Assistant yet */
        else rooms_rebuild();
        return TGT_LIST;
    }
    case 'D': {
        int mn, mx, st;
        char unit[16];
        if (!parse_int(&p, &i) || i < 0 || i >= s_count) return TGT_NONE;
        if (!parse_tenths(&p, &mn) || !parse_tenths(&p, &mx) || !parse_tenths(&p, &st)) return TGT_NONE;
        word(&p, unit, sizeof unit);
        skip_ws(&p);
        target_t *t = &s_t[i];
        if (mx <= mn) mx = mn + 10;
        if (st <= 0) st = 10;
        if ((mx - mn) / st > TARGET_STEPS_MAX) st = (mx - mn + TARGET_STEPS_MAX - 1) / TARGET_STEPS_MAX;
        t->min = mn; t->max = mx; t->step = st;
        copy_utf8(t->unit, strcmp(unit, "-") ? unit : "", sizeof t->unit);
        copy_utf8(t->name, *p ? p : "?", sizeof t->name);
        if (t->actual > target_steps(t)) t->actual = -1;
        *slot = i;
        return TGT_DEF;
    }
    case 'S': {
        int v;
        if (!parse_int(&p, &i) || i < 0 || i >= s_count) return TGT_NONE;
        target_t *t = &s_t[i];
        skip_ws(&p);
        t->actual = parse_tenths(&p, &v) ? target_index(t, v) : -1;
        *slot = i;
        return TGT_STATE;
    }
    case 'R': {
        char kind[16];
        if (!parse_int(&p, &i) || i < 0 || i >= s_count) return TGT_NONE;
        word(&p, kind, sizeof kind);
        skip_ws(&p);
        target_t *t = &s_t[i];
        t->dom = DOM_OTHER;
        for (size_t k = 0; k < sizeof kinds / sizeof kinds[0]; k++)
            if (strcmp(kind, kinds[k].word) == 0) t->dom = (uint8_t)kinds[k].dom;
        copy_utf8(t->area, *p ? p : "", sizeof t->area);
        rooms_rebuild();
        *slot = i;
        return TGT_DEF;
    }
    case 'X': {
        char st[TARGET_STATE_MAX * 2];
        if (!parse_int(&p, &i) || i < 0 || i >= s_count) return TGT_NONE;
        word(&p, st, sizeof st);
        copy_utf8(s_t[i].state, st, sizeof s_t[i].state);
        *slot = i;
        return TGT_STATE;
    }
    case 'C': {
        int v;
        if (!parse_int(&p, &i) || i < 0 || i >= s_count) return TGT_NONE;
        s_t[i].has_current = parse_tenths(&p, &v);
        s_t[i].current = s_t[i].has_current ? v : 0;
        *slot = i;
        return TGT_STATE;
    }
    case 'N': {
        int k;
        if (!parse_int(&p, &k) || k < 0 || k >= PRESETS_MAX) return TGT_NONE;
        skip_ws(&p);
        copy_utf8(s_preset_name[k], *p ? p : "?", sizeof s_preset_name[k]);
        if (k >= s_preset_count) {
            for (int j = s_preset_count; j < k; j++) strcpy(s_preset_name[j], "?");
            s_preset_count = k + 1;
        }
        return TGT_DEF;
    }
    case 'P': {
        if (!parse_int(&p, &i) || i < 0 || i >= s_count) return TGT_NONE;
        target_t *t = &s_t[i];
        for (int k = 0; k < PRESETS_MAX; k++) {
            int v;
            skip_ws(&p);
            if (*p == '-' && (p[1] == ' ' || !p[1])) { t->preset[k] = -1; p++; continue; }
            t->preset[k] = (int8_t)(parse_int(&p, &v) ? (v < 0 ? 0 : v > 100 ? 100 : v) : -1);
        }
        *slot = i;
        return TGT_DEF;
    }
    case 'E': {
        char key[12];
        int v;
        word(&p, key, sizeof key);
        for (int k = 0; k < EN_COUNT; k++) {
            if (strcmp(key, ENERGY_KEY[k])) continue;
            if (parse_tenths(&p, &v)) { s_energy[k] = v; s_energy_has |= (uint16_t)(1u << k); }
            else s_energy_has &= (uint16_t)~(1u << k);
            return TGT_ENERGY;
        }
        return TGT_NONE;
    }
    case 'K': {
        char key[12];
        int v;
        word(&p, key, sizeof key);
        for (int k = 0; k < CAR_COUNT; k++) {
            if (strcmp(key, CAR_KEY[k])) continue;
            if (parse_tenths(&p, &v)) { s_car[k] = v; s_car_has |= (uint32_t)(1u << k); }
            else s_car_has &= ~(uint32_t)(1u << k);
            return TGT_CAR;
        }
        return TGT_NONE;
    }
    case 'T': {
        char st[CAR_STATE_MAX * 2];
        word(&p, st, sizeof st);
        copy_utf8(s_car_state, strcmp(st, "-") ? st : "", sizeof s_car_state);
        return TGT_CAR;
    }
    case 'J': {
        int k, fr = 0, tot;
        if (!parse_int(&p, &k) || k < 0 || k >= CHARGERS_MAX) return TGT_NONE;
        charger_t *c = &s_chargers[k];
        skip_ws(&p);
        bool unknown = *p == '-' && (p[1] == ' ' || !p[1]);
        if (unknown) p++;
        else if (!parse_int(&p, &fr)) return TGT_NONE;
        if (!parse_int(&p, &tot) || tot < 1) tot = 2;
        skip_ws(&p);
        c->known = true;
        c->total = tot > CHARGER_SPOTS ? CHARGER_SPOTS : tot;
        c->free = unknown ? -1 : fr < 0 ? 0 : fr > c->total ? c->total : fr;   /* the feed can say more than total */
        copy_utf8(c->name, *p ? p : "", sizeof c->name);
        return TGT_CAR;
    }
    default:
        return TGT_NONE;
    }
}

/* ------------------------------------------------------------- snapshot ----
 * The list as the lines Home Assistant sent, for the next cold boot: the devices (D, R, P), the
 * presets (N), which room temperatures, energy and car values there are, with their last
 * values (C, E, K, T, J). Not the devices' states (S, X): they're unknown until the link is up.
 * The hash covers what decides the screens (not the values), so it changes with the list. */
#define SNAP_MAGIC "#knob-list 1\n"

typedef struct { char *buf; size_t cap, n; bool full; } snap_t;

static void snap_put(snap_t *s, const char *a, const char *b, const char *c)
{
    const char *parts[3] = { a, b, c };
    for (int k = 0; k < 3; k++) {
        if (!parts[k]) continue;
        size_t l = strlen(parts[k]);
        if (s->n + l + 1 >= s->cap) { s->full = true; return; }
        memcpy(s->buf + s->n, parts[k], l);
        s->n += l;
    }
    s->buf[s->n] = 0;
}

static void snap_line(snap_t *s, const char *line) { snap_put(s, line, "\n", NULL); }

static void tenths_str(int v, char *buf, size_t n) { put_tenths(v, v % 10 != 0, buf, n); }

static uint32_t fnv(uint32_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n--) { h ^= *b++; h *= 16777619u; }
    return h;
}

size_t targets_snapshot(char *buf, size_t cap, uint32_t *layout)
{
    snap_t s = { buf, cap, 0, false };
    char line[LINE_MAX_SNAP], a[16], b[16], c[16];
    if (!s_from_ha || cap < 64) return 0;
    snap_put(&s, SNAP_MAGIC, NULL, NULL);
    snprintf(line, sizeof line, "V %d", TARGETS_PROTOCOL); snap_line(&s, line);
    snprintf(line, sizeof line, "L %d", s_count); snap_line(&s, line);
    for (int k = 0; k < s_preset_count; k++) { snprintf(line, sizeof line, "N %d %s", k, s_preset_name[k]); snap_line(&s, line); }
    for (int i = 0; i < s_count; i++) {
        const target_t *t = &s_t[i];
        tenths_str(t->min, a, sizeof a); tenths_str(t->max, b, sizeof b); tenths_str(t->step, c, sizeof c);
        snprintf(line, sizeof line, "D %d %s %s %s %s %s", i, a, b, c, t->unit[0] ? t->unit : "-", t->name);
        snap_line(&s, line);
        const char *kind = "other";
        for (size_t k = 0; k < sizeof kinds / sizeof kinds[0]; k++)
            if (kinds[k].dom == t->dom) { kind = kinds[k].word; break; }
        snprintf(line, sizeof line, "R %d %s %s", i, kind, t->area);
        snap_line(&s, line);
        bool presets = false;
        for (int k = 0; k < PRESETS_MAX; k++) presets |= t->preset[k] >= 0;
        if (t->dom == DOM_COVER && presets) {
            int o = snprintf(line, sizeof line, "P %d", i);
            for (int k = 0; k < PRESETS_MAX; k++)
                o += snprintf(line + o, sizeof line - (size_t)o, t->preset[k] < 0 ? " -" : " %d", t->preset[k]);
            snap_line(&s, line);
        }
    }
    uint32_t h = fnv(2166136261u, buf, s.n);           /* the layout, then what shows a cover */
    for (int i = 0; i < s_count; i++) h = fnv(h, &s_t[i].has_current, sizeof s_t[i].has_current);
    uint16_t eh = s_energy_has & ((1u << EN_GRID) | (1u << EN_GAS_DAY));
    h = fnv(h, &eh, sizeof eh);
    bool car = targets_has_car();
    h = fnv(h, &car, sizeof car);
    if (layout) *layout = h;

    for (int i = 0; i < s_count; i++) {
        if (!s_t[i].has_current) continue;
        tenths_str(s_t[i].current, a, sizeof a);
        snprintf(line, sizeof line, "C %d %s", i, a); snap_line(&s, line);
    }
    for (int k = 0; k < EN_COUNT; k++) {
        if (!(s_energy_has & (1u << k))) continue;
        tenths_str(s_energy[k], a, sizeof a);
        snprintf(line, sizeof line, "E %s %s", ENERGY_KEY[k], a); snap_line(&s, line);
    }
    for (int k = 0; k < CAR_COUNT; k++) {
        if (!(s_car_has & (1u << k))) continue;
        tenths_str(s_car[k], a, sizeof a);
        snprintf(line, sizeof line, "K %s %s", CAR_KEY[k], a); snap_line(&s, line);
    }
    if (s_car_state[0]) { snprintf(line, sizeof line, "T %s", s_car_state); snap_line(&s, line); }
    for (int k = 0; k < CHARGERS_MAX; k++) {
        const charger_t *ch = &s_chargers[k];
        if (!ch->known) continue;
        if (ch->free < 0) snprintf(line, sizeof line, "J %d - %d %s", k, ch->total, ch->name);
        else snprintf(line, sizeof line, "J %d %d %d %s", k, ch->free, ch->total, ch->name);
        snap_line(&s, line);
    }
    return s.full ? 0 : s.n;
}

bool targets_restore(const char *buf, size_t n)
{
    size_t m = strlen(SNAP_MAGIC);
    char vline[16];
    snprintf(vline, sizeof vline, "V %d\n", TARGETS_PROTOCOL);
    if (n < m || memcmp(buf, SNAP_MAGIC, m) || n - m < strlen(vline) || memcmp(buf + m, vline, strlen(vline)))
        return false;                          /* another format, or another protocol: not ours */
    char line[LINE_MAX_SNAP];
    bool listed = false;
    for (size_t at = m; at < n;) {
        size_t l = 0;
        while (at + l < n && buf[at + l] != '\n') l++;
        if (l < sizeof line) {
            memcpy(line, buf + at, l);
            line[l] = 0;
            int slot;
            if (targets_apply(line, &slot) == TGT_LIST) listed = true;
        }
        at += l + 1;
    }
    if (!listed) return false;
    rooms_rebuild();
    return true;
}
