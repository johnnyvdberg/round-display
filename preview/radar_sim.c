/*
 * radar_sim.c — the radar (knob_starter/main/radar) in the web preview: the firmware's own
 * radar_ui.c, radar_model.c and radar_map.c with the real radar_map.bin, fed by simulated traffic
 * instead of the feed over Wi-Fi.
 *
 * radar.c's part is done here: the loading screen, the map, the model around home, then a poll
 * every RADAR_POLL_MS (3 s) that puts the simulated aircraft into the model, as body_cb does
 * with the feed's answer. The page starts a fresh instance to open the radar and another to leave
 * it, as the knob restarts both ways.
 *
 * The traffic, around whatever the scope is centred on:
 *   - at each large or medium airport near it, the runway most into the wind: aircraft on a 3
 *     degree final that land, roll out and are gone, and departures that climb out and turn away,
 *     so the model infers the runways in use like it does with real traffic;
 *   - airliners and a few heavies crossing at cruise, light aircraft and helicopters low down.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "radar_sim.h"
#include "radar/radar_geo.h"
#include "radar/radar_map.h"
#include "radar/radar_model.h"
#include "radar/radar_net.h"
#include "radar/radar_ui.h"

#define START_ZOOM   12               /* radar.c */
#define WIND_FROM    240.0f           /* the simulated wind: south-west, the usual one here */
#define MAX_SIM      220
#define D2R          0.017453292f

enum { K_EN, K_LIGHT, K_HELI, K_ARR, K_ROLL, K_DEP };

typedef struct {
    int kind, end;                    /* end: rm_t.end for arrivals and departures */
    float x, y, trk, gs, alt, vs, rate, target_alt, t;   /* t: seconds in this phase */
    rj_ac_t d;                        /* who it is (hex, flight, type...) */
} sim_ac_t;

static rmap_t s_map;
static rm_t s_m;
static sim_ac_t s_ac[MAX_SIM];
static int s_n;
static int s_end[16], s_end_load[16], s_n_end;    /* runways in use, and aircraft for each */
static double s_lat, s_lon;          /* home */
static float s_range = 20;           /* NM, centre to edge */
static uint32_t s_t0, s_next_poll, s_last_step, s_rng = 12345, s_hex = 0x484000;
static int s_phase;                   /* 0 loading, 1 Wi-Fi up, 2 polling */
static bool s_exit;

static uint32_t rnd(void) { s_rng = s_rng * 1664525u + 1013904223u; return s_rng >> 8; }
static float frand(float a, float b) { return a + (b - a) * (float)(rnd() & 0xffff) / 65535.0f; }
static float wrap360(float a) { while (a < 0) a += 360; while (a >= 360) a -= 360; return a; }

/* ----------------------------------------------------------- who flies ---- */
typedef struct { const char *icao, *name, *reg, *types[3], *desc[3]; } airline_t;
static const airline_t JETS[] = {
    { "KLM", "KLM", "PH-B", { "B738", "E190", "B739" }, { "BOEING 737-800", "EMBRAER 190", "BOEING 737-900" } },
    { "TRA", "Transavia", "PH-H", { "B738", "B38M", "A21N" }, { "BOEING 737-800", "BOEING 737 MAX 8", "AIRBUS A321neo" } },
    { "EZY", "easyJet", "G-EZ", { "A320", "A20N", "A319" }, { "AIRBUS A320", "AIRBUS A320neo", "AIRBUS A319" } },
    { "BAW", "British Airways", "G-EU", { "A320", "A319", "A321" }, { "AIRBUS A320", "AIRBUS A319", "AIRBUS A321" } },
    { "RYR", "Ryanair", "EI-D", { "B738", "B38M", "B738" }, { "BOEING 737-800", "BOEING 737 MAX 8", "BOEING 737-800" } },
    { "DLH", "Lufthansa", "D-AI", { "A321", "A320", "A20N" }, { "AIRBUS A321", "AIRBUS A320", "AIRBUS A320neo" } },
    { "AFR", "Air France", "F-GK", { "A319", "A320", "BCS3" }, { "AIRBUS A319", "AIRBUS A320", "AIRBUS A220-300" } },
    { "SAS", "SAS", "SE-R", { "A20N", "A320", "CRJ9" }, { "AIRBUS A320neo", "AIRBUS A320", "CRJ-900" } },
};
static const airline_t HEAVIES[] = {
    { "KLM", "KLM", "PH-B", { "B77W", "B789", "A332" }, { "BOEING 777-300ER", "BOEING 787-9", "AIRBUS A330-200" } },
    { "UAE", "Emirates", "A6-E", { "B77W", "A388", "B77W" }, { "BOEING 777-300ER", "AIRBUS A380-800", "BOEING 777-300ER" } },
    { "DAL", "Delta", "N50", { "A359", "A333", "B763" }, { "AIRBUS A350-900", "AIRBUS A330-300", "BOEING 767-300" } },
    { "MPH", "Martinair Cargo", "PH-C", { "B748", "B744", "B77L" }, { "BOEING 747-8F", "BOEING 747-400F", "BOEING 777F" } },
};
static const char *LIGHT_T[] = { "C172", "PA28", "DA40", "SR22" };
static const char *LIGHT_D[] = { "CESSNA 172", "PIPER PA-28", "DIAMOND DA40", "CIRRUS SR22" };
static const char *HELI_T[] = { "EC35", "A139", "EC45" };
static const char *HELI_D[] = { "EUROCOPTER EC135", "AGUSTAWESTLAND AW139", "EUROCOPTER EC145" };

static void letters(char *dst, int n)
{
    for (int i = 0; i < n; i++) dst[i] = (char)('A' + rnd() % 26);
    dst[n] = 0;
}

static void identity(sim_ac_t *s, int kind, bool heavy)
{
    rj_ac_t *d = &s->d;
    memset(d, 0, sizeof *d);
    d->hex = s_hex++;
    snprintf(d->squawk, sizeof d->squawk, "%d%d%d%d", 1 + rnd() % 6, rnd() % 8, rnd() % 8, rnd() % 8);
    if (kind == K_LIGHT || kind == K_HELI) {
        char l[4];
        letters(l, 3);
        snprintf(d->reg, sizeof d->reg, "PH-%s", l);
        snprintf(d->flight, sizeof d->flight, "PH%s", l);
        int k = (int)(rnd() % (kind == K_HELI ? 3 : 4));
        snprintf(d->type, sizeof d->type, "%s", kind == K_HELI ? HELI_T[k] : LIGHT_T[k]);
        snprintf(d->desc, sizeof d->desc, "%s", kind == K_HELI ? HELI_D[k] : LIGHT_D[k]);
        snprintf(d->cat, sizeof d->cat, "%s", kind == K_HELI ? "A7" : "A1");
        if (kind == K_LIGHT) snprintf(d->squawk, sizeof d->squawk, "7000");
        return;
    }
    const airline_t *a = heavy ? &HEAVIES[rnd() % (sizeof HEAVIES / sizeof HEAVIES[0])] : &JETS[rnd() % (sizeof JETS / sizeof JETS[0])];
    int k = (int)(rnd() % 3);
    char l[4];
    letters(l, 2);
    snprintf(d->flight, sizeof d->flight, "%s%d", a->icao, 10 + (int)(rnd() % 1990));
    snprintf(d->reg, sizeof d->reg, "%s%s", a->reg, l);
    snprintf(d->type, sizeof d->type, "%s", a->types[k]);
    snprintf(d->desc, sizeof d->desc, "%s", a->desc[k]);
    snprintf(d->op, sizeof d->op, "%s", a->name);
    snprintf(d->cat, sizeof d->cat, "%s", heavy ? "A5" : "A3");
}

/* ------------------------------------------------------------ spawning ---- */
static float field_r(void) { float r = s_range * 1.15f + 1; return r < 45 ? 45 : r; }

static void put_final(sim_ac_t *s, float along)
{
    const rm_end_t *e = &s_m.end[s_end[s->end]];
    s->kind = K_ARR;
    s->x = e->tx - e->ux * along;
    s->y = e->ty - e->uy * along;
    s->trk = e->hdg;
    s->gs = frand(135, 160);
    s->alt = e->elev_ft + 318 * along + 40;
    s->vs = -s->gs * 318 / 60;
    s->rate = 0;
    s->t = 0;
}

static void spawn_arrival(sim_ac_t *s, int slot, float along)
{
    const rm_end_t *e = &s_m.end[s_end[slot]];
    identity(s, K_ARR, e->len_nm > 1.6f && rnd() % 5 == 0);
    s->end = slot;
    put_final(s, along);
}

static void spawn_departure(sim_ac_t *s, int slot, float along)
{
    const rm_end_t *e = &s_m.end[s_end[slot]];
    identity(s, K_DEP, e->len_nm > 1.6f && rnd() % 5 == 0);
    s->kind = K_DEP;
    s->end = slot;
    s->x = e->tx + e->ux * along;
    s->y = e->ty + e->uy * along;
    s->trk = e->hdg;
    s->gs = 170 + 12 * along;
    s->alt = e->elev_ft + 400 + 900 * along;
    s->vs = 2400;
    s->rate = 0;
    s->target_alt = frand(24, 37) * 1000;
    s->t = 0;
}

static void spawn_cruise(sim_ac_t *s, bool edge)
{
    bool heavy = rnd() % 6 == 0;
    identity(s, K_EN, heavy);
    float r = field_r(), a = frand(0, 360);
    float d = edge ? r : r * sqrtf(frand(0.02f, 1));
    s->kind = K_EN;
    s->x = d * sinf(a * D2R);
    s->y = d * cosf(a * D2R);
    s->trk = edge ? wrap360(a + 180 + frand(-50, 50)) : frand(0, 360);   /* from the edge: inwards */
    s->alt = heavy ? frand(31, 40) * 1000 : frand(9, 38) * 1000;
    s->alt = 1000 * roundf(s->alt / 1000);
    s->target_alt = s->alt;
    s->gs = 250 + s->alt / 1000 * 6.2f + frand(-15, 25);
    s->vs = 0;
    s->rate = 0;
    s->t = frand(0, 60);
}

static void spawn_low(sim_ac_t *s, int kind)
{
    identity(s, kind, false);
    float r = frand(2, kind == K_HELI ? 14 : 22), a = frand(0, 360);
    s->kind = kind;
    s->x = r * sinf(a * D2R);
    s->y = r * cosf(a * D2R);
    s->trk = frand(0, 360);
    s->alt = kind == K_HELI ? frand(8, 15) * 100 : frand(15, 35) * 100;
    s->target_alt = s->alt;
    s->gs = kind == K_HELI ? frand(105, 130) : frand(90, 120);
    s->vs = 0;
    s->rate = frand(-1, 1);
    s->t = frand(0, 40);
}

/* the runway most into the wind at each large or medium airport near the centre, long enough */
static void pick_runways(void)
{
    s_n_end = 0;
    for (int ai = 0; ai < s_map.n_apt && s_n_end < 16; ai++) {
        const rmap_apt_t *ap = &s_map.apt[ai];
        if (ap->kind == RMAP_SMALL) continue;
        int best = -1;
        float score = 0;
        for (int k = 0; k < s_m.n_end; k++) {
            const rm_end_t *e = &s_m.end[k];
            if (e->apt != ai || !s_map.rwy[e->rwy].hard || e->len_nm < 0.9f) continue;
            if (hypotf(e->tx, e->ty) > 45) continue;
            float sc = cosf((e->hdg - WIND_FROM) * D2R) * (0.5f + e->len_nm);
            if (sc > score) { score = sc; best = k; }
        }
        if (best >= 0) {
            s_end_load[s_n_end] = ap->kind == RMAP_LARGE ? 3 : 1;
            s_end[s_n_end++] = best;
        }
    }
}

static void populate(void)
{
    s_n = 0;
    pick_runways();
    for (int k = 0; k < s_n_end; k++) {
        for (int i = 0; i < s_end_load[k] && s_n < MAX_SIM; i++) spawn_arrival(&s_ac[s_n++], k, 3 + i * 4.5f + frand(0, 1.5f));
        for (int i = 0; i < (s_end_load[k] + 1) / 2 && s_n < MAX_SIM; i++) spawn_departure(&s_ac[s_n++], k, 1 + i * 6 + frand(0, 2));
    }
    for (int i = 0; i < 4; i++) spawn_low(&s_ac[s_n++], K_LIGHT);
    for (int i = 0; i < 2; i++) spawn_low(&s_ac[s_n++], K_HELI);
}

/* as many crossing at cruise as the area asks for: more when zoomed out */
static void fill_cruise(void)
{
    int want = 18 + (int)(field_r() * 0.45f), have = 0;
    for (int i = 0; i < s_n; i++) have += s_ac[i].kind == K_EN;
    while (have < want && s_n < MAX_SIM) { spawn_cruise(&s_ac[s_n++], false); have++; }
}

/* ------------------------------------------------------------- flying ---- */
static void step(sim_ac_t *s, float dt)
{
    s->t += dt;
    switch (s->kind) {
    case K_ARR: {
        const rm_end_t *e = &s_m.end[s_end[s->end]];
        float along = -((s->x - e->tx) * e->ux + (s->y - e->ty) * e->uy) - s->gs * dt / 3600;
        if (along <= 0) {                             /* down: the roll-out */
            s->kind = K_ROLL;
            s->d.ground = true;
            s->alt = e->elev_ft;
            s->vs = 0;
            s->t = 0;
            break;
        }
        float t = s->gs;
        put_final(s, along);
        s->gs = t > 125 ? t - 0.4f * dt : t;          /* slowing a little on the way down */
        s->vs = -s->gs * 318 / 60;
        return;
    }
    case K_ROLL:
        s->gs = s->gs > 20 ? s->gs - 6 * dt : 15;
        break;
    case K_DEP:
        if (s->gs < 290) s->gs += 2.2f * dt;
        if (s->alt < s->target_alt) s->alt += s->vs * dt / 60;
        else { s->alt = s->target_alt; s->vs = 0; }
        if (s->t > 150 && s->rate == 0) s->rate = (rnd() & 1) ? 1.5f : -1.5f;   /* off the centreline */
        if (s->t > 150 + 30 + (s->d.hex % 40)) s->rate = 0;
        break;
    case K_EN:
        if (s->t > 70) {                              /* now and then a gentle turn */
            s->rate = rnd() % 3 == 0 ? frand(-0.8f, 0.8f) : 0;
            s->t = frand(0, 20);
        }
        break;
    default:                                          /* light aircraft, helicopters: wandering */
        if (s->t > 40) { s->rate = frand(-2.5f, 2.5f); s->t = 0; }
        if (hypotf(s->x, s->y) > 26) s->rate = 3;     /* stay in the area */
        break;
    }
    s->trk = wrap360(s->trk + s->rate * dt);
    s->x += s->gs * dt / 3600 * sinf(s->trk * D2R);
    s->y += s->gs * dt / 3600 * cosf(s->trk * D2R);
}

/* who has gone: landed and stopped, or out of the area; in their place a new one */
static void replace(int i)
{
    sim_ac_t *s = &s_ac[i];
    if (s->kind == K_ROLL && s->t > 40) spawn_arrival(s, s->end, frand(10, 13));
    else if ((s->kind == K_EN || s->kind == K_DEP) && hypotf(s->x, s->y) > field_r() * 1.1f) {
        if (s->kind == K_DEP) {
            int slot = s->end;
            spawn_departure(s, slot, 0.3f);
        } else spawn_cruise(s, true);
    }
}

/* what the feed would say about it */
static void report(const sim_ac_t *s, rj_ac_t *d)
{
    *d = s->d;
    geo_ll(&s_m.home, s->x, s->y, &d->lat, &d->lon);
    d->alt = (int32_t)(s->alt / 25) * 25;
    d->gs = s->gs;
    d->trk = s->trk;
    d->vs = (float)((int)(s->vs / 64) * 64);
    d->rate = s->rate;
    d->have = RJ_POS | RJ_ALT | RJ_GS | RJ_TRK | RJ_VS | RJ_SEEN_POS;
    d->seen_pos = 0.4f;
    if (s->rate != 0) d->have |= RJ_RATE;
    if (s->kind == K_LIGHT || s->kind == K_HELI || d->ground) return;
    /* the airliners also send what the details page shows: air data and the wind */
    float ws = 8 + s->alt / 1000 * 1.6f, rel = (WIND_FROM - s->trk) * D2R;
    float tas = s->gs + ws * cosf(rel);
    float oat = 15 - 1.98f * s->alt / 1000;
    if (oat < -56.5f) oat = -56.5f;
    d->tas = tas;
    d->hdg = wrap360(s->trk + (float)asin(ws * sinf(rel) / tas) / D2R);
    d->mach = tas / (661.47f * sqrtf((oat + 273.15f) / 288.15f));
    d->ias = tas * sqrtf(1 - s->alt / 145000.0f);
    d->wd = WIND_FROM;
    d->ws = ws;
    d->oat = oat;
    d->nav_alt = (int32_t)(s->kind == K_DEP ? s->target_alt : s->kind == K_ARR ? 2000 : s->alt);
    d->have |= RJ_TAS | RJ_HDG | RJ_MACH | RJ_IAS | RJ_WIND | RJ_OAT | RJ_NAV_ALT;
}

static void poll(uint32_t now)
{
    float dt = (float)(now - s_last_step) / 1000.0f;
    s_last_step = now;
    for (float left = dt; left > 0; left -= 1) {      /* in steps of a second at most */
        float h = left > 1 ? 1 : left;
        for (int i = 0; i < s_n; i++) step(&s_ac[i], h);
    }
    for (int i = 0; i < s_n; i++) replace(i);
    fill_cruise();
    rj_ac_t d;
    for (int i = 0; i < s_n; i++) {
        if (s_ac[i].kind == K_EN && hypotf(s_ac[i].x, s_ac[i].y) > field_r()) continue;   /* not asked for */
        report(&s_ac[i], &d);
        rm_add(&s_m, &d, now);
    }
    rm_poll_done(&s_m, now);
    char row[32];
    snprintf(row, sizeof row, "%d aircraft", s_m.n);
    radar_ui_row(RADAR_ROW_TRAFFIC, RADAR_OK, row);
    radar_ui_polled(true, NULL);
}

/* ---------------------------------------------------------- radar.c's ---- */
static void exit_cb(void) { s_exit = true; }
static void zoomed_cb(float range) { s_range = range; }
static void centred_cb(int k)
{
    double lat = k > 0 ? s_map.centre[k].lat / 1e6 : s_lat, lon = k > 0 ? s_map.centre[k].lon / 1e6 : s_lon;
    rm_centre(&s_m, &s_map, lat, lon);
    populate();                                       /* traffic around the new centre */
}
static const radar_ui_cb_t s_cb = { .exit = exit_cb, .zoomed = zoomed_cb, .centred = centred_cb };

bool radar_sim_start(uint32_t now, const uint8_t *map, size_t size)
{
    radar_ui_loading(&s_cb);
    radar_ui_row(RADAR_ROW_MAP, RADAR_BUSY, "loading");
    bool ok = map && rmap_load(&s_map, map, size);
    if (ok) {
        s_lat = s_map.lat;                            /* home: where the map was baked (Abbenbroek) */
        s_lon = s_map.lon;
        ok = rm_init(&s_m, &s_map, s_lat, s_lon) && radar_ui_open(&s_map, &s_m, START_ZOOM, 0, s_lat, s_lon);
    }
    char row[32];
    snprintf(row, sizeof row, "%d airports", ok ? s_map.n_apt : 0);
    radar_ui_row(RADAR_ROW_MAP, ok ? RADAR_OK : RADAR_FAILED, ok ? row : "no map");
    radar_ui_row(RADAR_ROW_WIFI, RADAR_BUSY, "connecting");
    radar_ui_row(RADAR_ROW_TRAFFIC, RADAR_WAIT, "after Wi-Fi");
    if (!ok) return false;
    s_range = radar_ui_range();
    s_t0 = s_last_step = now;
    s_rng ^= now;
    populate();
    fill_cruise();
    /* a few minutes of flying already done, so the paths have history */
    for (int k = 0; k < 120; k++) for (int i = 0; i < s_n; i++) { step(&s_ac[i], 1); replace(i); }
    return true;
}

void radar_sim_frame(uint32_t now)
{
    if (s_phase == 0 && now - s_t0 > 900) {           /* Wi-Fi up, the first ask */
        radar_ui_row(RADAR_ROW_WIFI, RADAR_OK, "HomeNet");
        radar_ui_row(RADAR_ROW_TRAFFIC, RADAR_BUSY, "asking");
        s_phase = 1;
        s_next_poll = now + 700;
    }
    if (s_phase >= 1 && (int32_t)(now - s_next_poll) >= 0) {
        s_phase = 2;
        s_next_poll = now + RADAR_POLL_MS;
        poll(now);
    }
}

bool radar_sim_knob(int delta) { return radar_ui_knob(delta); }
bool radar_sim_exit(void) { return s_exit; }
size_t radar_sim_describe(char *buf, size_t n, int what) { return radar_ui_describe(buf, n, what); }
