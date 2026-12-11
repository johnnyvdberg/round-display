/* radar_model.c — see radar_model.h */
#include "radar_model.h"
#include <math.h>
#include <string.h>
#include "radar_gfx.h"
#include "radar_mem.h"

#define HASH 2048                 /* > 2 * RM_MAX */
#ifndef MAX_RATE
#define MAX_RATE 6.0f                 /* deg/s: more than a steep turn */
#endif

static unsigned slot_of(uint32_t hex) { return (hex * 2654435761u) >> 21; }   /* 11 bits */

static void rehash(rm_t *m)
{
    memset(m->hash, 0, HASH * sizeof *m->hash);
    for (int i = 0; i < m->n; i++) {
        unsigned s = slot_of(m->ac[i].d.hex);
        while (m->hash[s]) s = (s + 1) & (HASH - 1);
        m->hash[s] = (uint16_t)(i + 1);
    }
}

int rm_find(const rm_t *m, uint32_t hex)
{
    for (unsigned s = slot_of(hex);; s = (s + 1) & (HASH - 1)) {
        int i = m->hash[s] - 1;
        if (i < 0) return -1;
        if (m->ac[i].d.hex == hex) return i;
    }
}

/* the runway ends around m->home. Built in the same order every time (whatever the centre), so
 * a new centre keeps when each was last used. */
static void ends(rm_t *m, const rmap_t *map)
{
    int n = 0;
    for (int a = 0; map && a < map->n_apt; a++) {
        const rmap_apt_t *ap = &map->apt[a];
        for (int k = 0; k < ap->n_rwy; k++) {
            const rmap_rwy_t *r = &map->rwy[ap->first_rwy + k];
            float lx, ly, hx, hy;
            geo_xy(&m->home, r->le_lat / 1e6, r->le_lon / 1e6, &lx, &ly);
            geo_xy(&m->home, r->he_lat / 1e6, r->he_lon / 1e6, &hx, &hy);
            float len = hypotf(hx - lx, hy - ly);
            if (len < 1e-4f) continue;           /* both ends in one place: no runway (any centre) */
            for (int side = 0; side < 2; side++) {
                rm_end_t *e = &m->end[n++];
                float s = side ? -1.0f : 1.0f;
                e->tx = side ? hx : lx;
                e->ty = side ? hy : ly;
                e->ux = s * (hx - lx) / len;
                e->uy = s * (hy - ly) / len;
                e->hdg = atan2f(e->ux, e->uy) / (float)GEO_RAD;
                if (e->hdg < 0) e->hdg += 360;
                e->len_nm = len;
                e->elev_ft = side || !r->le_elev_ft ? ap->elev_ft : r->le_elev_ft;
                e->apt = (int16_t)a;
                e->rwy = (int16_t)(ap->first_rwy + k);
                memcpy(e->id, side ? r->he_id : r->le_id, 4);
            }
        }
    }
    m->n_end = n;
}

bool rm_init(rm_t *m, const rmap_t *map, double lat, double lon)
{
    memset(m, 0, sizeof *m);
    geo_home(&m->home, lat, lon);
    m->ac = RADAR_CALLOC(RM_MAX, sizeof *m->ac);
    m->hash = RADAR_CALLOC(HASH, sizeof *m->hash);
    m->end = RADAR_CALLOC(map && map->n_rwy ? 2 * map->n_rwy : 1, sizeof *m->end);
    if (!m->ac || !m->hash || !m->end) {
        rm_free(m);
        return false;
    }
    ends(m, map);
    return true;
}

void rm_centre(rm_t *m, const rmap_t *map, double lat, double lon)
{
    geo_home_t old = m->home;
    geo_home(&m->home, lat, lon);
    const float lim = 32767 / RM_TRAIL_UNIT;
    for (int i = 0; i < m->n; i++) {
        rm_ac_t *a = &m->ac[i];
        geo_xy(&m->home, a->d.lat, a->d.lon, &a->x, &a->y);
        a->blend_ms = 0;                          /* nothing to blend: it is where its fix says */
        for (int k = 0; k < a->trail_n; k++) {
            rm_pt_t *p = &a->trail[(a->trail_head + RM_TRAIL - 1 - k) % RM_TRAIL];
            double plat, plon;
            float x, y;
            geo_ll(&old, p->x / RM_TRAIL_UNIT, p->y / RM_TRAIL_UNIT, &plat, &plon);
            geo_xy(&m->home, plat, plon, &x, &y);
            if (fabsf(x) > lim || fabsf(y) > lim) {   /* out of reach from here: the path ends */
                a->trail_n = (uint8_t)k;
                break;
            }
            *p = (rm_pt_t){ (int16_t)lrintf(x * RM_TRAIL_UNIT), (int16_t)lrintf(y * RM_TRAIL_UNIT) };
        }
    }
    ends(m, map);
}

void rm_free(rm_t *m)
{
    RADAR_FREE(m->ac);
    RADAR_FREE(m->hash);
    RADAR_FREE(m->end);
    memset(m, 0, sizeof *m);
}

/* dead reckoning from the fix alone, no blend */
void rm_reckon(const rm_ac_t *a, uint32_t now_ms, float *x, float *y, float *trk)
{
    float t = (int32_t)(now_ms - a->fix_ms) / 1000.0f;
    if (t < 0) t = 0;
    if (t > RM_DROP_MS / 1000) t = RM_DROP_MS / 1000;
    float th = a->d.trk * (float)GEO_RAD, v = a->d.gs / 3600.0f;
    *x = a->x;
    *y = a->y;
    if (!(a->d.have & RJ_GS) || !(a->d.have & RJ_TRK) || (a->d.ground && v < 1 / 3600.0f)) {
        *trk = a->d.trk;
        return;
    }
    float w = a->d.ground ? 0 : a->rate * (float)GEO_RAD, tt = t < RM_TURN_S ? t : RM_TURN_S;
    if (fabsf(w) > 0.01f * (float)GEO_RAD) {        /* along the arc, radius v / w */
        float r = v / w, th1 = th + w * tt;
        *x += r * (cosf(th) - cosf(th1));
        *y += r * (sinf(th1) - sinf(th));
        th = th1;
        t -= tt;
    }
    *x += v * t * sinf(th);
    *y += v * t * cosf(th);
    *trk = fmodf(th / (float)GEO_RAD + 720.0f, 360.0f);
}

/* Where it is drawn: the new path, but for RM_BLEND_MS after a fix, a blend from the old one
 * (where it was drawn and how it moved then, on straight or round its turn) onto it, by
 * smoothstep: its position and its speed go on from what they were, no jump and no surge. An
 * error e shows as at most
 * 1.5 e / RM_BLEND_MS of speed, spread over the blend, not all at once. */
void rm_pos(const rm_ac_t *a, uint32_t now_ms, float *x, float *y, float *trk)
{
    rm_reckon(a, now_ms, x, y, trk);
    if (!a->blend_ms) return;
    int32_t dt = (int32_t)(now_ms - a->blend_ms);
    if (dt >= RM_BLEND_MS) return;
    if (dt < 0) dt = 0;
    float s = (float)dt / RM_BLEND_MS, h = s * s * (3 - 2 * s), t = dt / 1000.0f;
    float ox = a->bx + a->bvx * t, oy = a->by + a->bvy * t;      /* the old path, on as it went */
    float w = a->brate * (float)GEO_RAD;
    if (fabsf(w) > 0.01f * (float)GEO_RAD) {         /* turning: on round the same arc */
        float c = cosf(w * t), sn = sinf(w * t);      /* x east, y north; positive w turns right */
        ox = a->bx + (a->bvx * sn + a->bvy * (1 - c)) / w;
        oy = a->by + (a->bvy * sn - a->bvx * (1 - c)) / w;
    }
    *x = ox + (*x - ox) * h;
    *y = oy + (*y - oy) * h;
}

uint32_t rm_answer_ms(rm_t *m, double server_now_s, uint32_t first_ms)
{
    if (server_now_s <= 0) return first_ms;
    double sample = server_now_s * 1000 - first_ms;
    if (!m->clk_ms) m->clk_off = sample;
    else m->clk_off -= RM_CLOCK_DRIFT * (int32_t)(first_ms - m->clk_ms) / 1000.0;
    if (sample > m->clk_off) m->clk_off = sample;
    m->clk_ms = first_ms ? first_ms : 1;
    double lag = m->clk_off - sample;                /* how long before its first byte it was made */
    return lag < 10000 ? first_ms - (uint32_t)(lag + 0.5) : first_ms;
}

int rm_trail(const rm_ac_t *a, int i, float *x, float *y)
{
    if (i < 0 || i >= a->trail_n) return 0;
    const rm_pt_t *p = &a->trail[(a->trail_head + RM_TRAIL - 1 - i) % RM_TRAIL];
    *x = p->x / RM_TRAIL_UNIT;
    *y = p->y / RM_TRAIL_UNIT;
    return 1;
}

static void trail_add(rm_ac_t *a)
{
    float lim = 32767 / RM_TRAIL_UNIT;
    if (fabsf(a->x) > lim || fabsf(a->y) > lim) return;
    a->trail[a->trail_head] = (rm_pt_t){ (int16_t)lrintf(a->x * RM_TRAIL_UNIT), (int16_t)lrintf(a->y * RM_TRAIL_UNIT) };
    a->trail_head = (a->trail_head + 1) % RM_TRAIL;
    if (a->trail_n < RM_TRAIL) a->trail_n++;
    a->trail_ms = a->fix_ms;
}

void rm_answer(rm_t *m, const rj_ac_t *ac, int n, double server_now_s, uint32_t first_ms, uint32_t now_ms)
{
    uint32_t made = rm_answer_ms(m, server_now_s, first_ms);
    float since = (int32_t)(now_ms - made) > 0 ? (int32_t)(now_ms - made) / 1000.0f : 0;
    for (int i = 0; i < n; i++) {
        rj_ac_t d = ac[i];
        d.seen_pos = (d.have & RJ_SEEN_POS ? d.seen_pos : 0) + since;   /* its age now */
        d.have |= RJ_SEEN_POS;
        rm_add(m, &d, now_ms);
    }
    rm_poll_done(m, now_ms);
}

void rm_add(rm_t *m, const rj_ac_t *d, uint32_t now_ms)
{
    if (!(d->have & RJ_POS)) return;              /* nothing to draw */
    float seen = d->have & RJ_SEEN_POS ? d->seen_pos : 0;
    if (seen < 0) seen = 0;
    if (seen * 1000 >= RM_DROP_MS) return;
    uint32_t fix = now_ms - (uint32_t)(seen * 1000);
    int i = rm_find(m, d->hex);
    rm_ac_t *a;
    if (i < 0) {
        if (m->n >= RM_MAX) return;
        a = &m->ac[m->n];
        memset(a, 0, sizeof *a);
        a->rwy = -1;
        a->ui_x = INT16_MIN;
        unsigned s = slot_of(d->hex);
        while (m->hash[s]) s = (s + 1) & (HASH - 1);
        m->hash[s] = (uint16_t)(++m->n);
    } else {
        a = &m->ac[i];
    }
    /* a new fix is a new position, or the same one reported again well after (standing still):
     * the same report again, its age grown, changes nothing, however it was timed */
    bool known = a->fix_ms != 0, new_fix = !known || d->lat != a->d.lat || d->lon != a->d.lon ||
                 (int32_t)(fix - a->fix_ms) > 5000;
    float ox = 0, oy = 0, vx = 0, vy = 0, otrk;
    if (known) {                                  /* where it is drawn, how it moves there */
        float x0, y0, x1, y1;
        rm_pos(a, now_ms, &ox, &oy, &otrk);
        rm_pos(a, now_ms - 100, &x0, &y0, &otrk);
        rm_pos(a, now_ms + 100, &x1, &y1, &otrk);
        vx = (x1 - x0) * 5;
        vy = (y1 - y0) * 5;
    }
    float orate = known && !a->d.ground && (int32_t)(now_ms - a->fix_ms) < RM_TURN_S * 1000 ? a->rate : 0;
    /* the turn rate: as reported, or from how far the track turned since the last fix */
    if (d->have & RJ_RATE) {
        a->rate = d->rate;
    } else if (known && new_fix && (d->have & RJ_TRK) && (a->d.have & RJ_TRK)) {
        float dt = (int32_t)(fix - a->fix_ms) / 1000.0f, turn = geo_wrap(d->trk - a->d.trk);
        if (dt >= 0.5f && dt <= 20) a->rate = fabsf(turn) < 1.0f ? 0 : turn / dt;
    } else if (!known) {
        a->rate = 0;
    }
    if (a->rate > MAX_RATE) a->rate = MAX_RATE;
    if (a->rate < -MAX_RATE) a->rate = -MAX_RATE;
    if (new_fix) {
        a->d = *d;
        a->fix_ms = fix;
        geo_xy(&m->home, d->lat, d->lon, &a->x, &a->y);
        if (!a->trail_n || (int32_t)(a->fix_ms - a->trail_ms) >= RM_TRAIL_MS) trail_add(a);
    } else {
        double lat = a->d.lat, lon = a->d.lon;    /* same fix: only the rest is new */
        uint32_t have = a->d.have;
        a->d = *d;
        a->d.lat = lat;
        a->d.lon = lon;
        a->d.have |= have & RJ_POS;
    }
    a->kind = (uint8_t)rm_kind(&a->d);
    a->heard_ms = now_ms;
    /* a new fix, or a new speed, track or turn for the old one: blended into from where it is drawn */
    a->blend_ms = 0;
    if (known) {
        float nx, ny, ntrk;
        rm_reckon(a, now_ms, &nx, &ny, &ntrk);
        float e = hypotf(ox - nx, oy - ny);
        if (e > 1e-4f && e < RM_SNAP_NM) {
            a->bx = ox;
            a->by = oy;
            a->bvx = vx;
            a->bvy = vy;
            a->brate = orate;
            a->blend_ms = now_ms ? now_ms : 1;
        }
    }
}

/* s begins with one of list ("=X": is X) */
static bool starts(const char *s, const char *const *list)
{
    for (; *list; list++)
        if (**list == '=' ? !strcmp(s, *list + 1) : !strncmp(s, *list, strlen(*list))) return true;
    return false;
}

int rm_kind(const rj_ac_t *d)
{
    /* ICAO type designators (prefixes) */
    static const char *const HELI[] = { "EC", "H160", "H175", "H47", "H53", "H60", "H64", "AS32", "AS3B", "AS50",
                                        "AS55", "AS65", "A109", "A119", "A129", "A139", "A149", "A169", "A189",
                                        "B06", "B105", "B407", "B412", "B429", "B505", "BK17", "R22", "R44", "R66",
                                        "S76", "S92", "=MI8", "MI17", "NH90", "EH10", "LYNX", "PUMA", "GAZL", "ALO",
                                        NULL };
    static const char *const HEAVY[] = { "B74", "B76", "B77", "B78", "BLCF", "A306", "A30B", "A310", "A33", "A34",
                                         "A35", "A38", "MD11", "DC10", "IL76", "IL96", "A124", "A225", "=C17", "C5M",
                                         "K35", "A400", "B52", "A3ST", NULL };
    const char *c = d->cat;
    if (c[0] == 'A' && c[1] == '7') return GFX_HELI;
    if (c[0] == 'A' && c[1] == '5') return GFX_HEAVY;
    /* A2 (15,500 to 75,000 lb) is business jets and turboprop airliners: not light aircraft */
    if (c[0] == 'A' && (c[1] == '2' || c[1] == '3' || c[1] == '4' || c[1] == '6')) return GFX_JET;
    if ((c[0] == 'A' && c[1] == '1') || c[0] == 'B') return GFX_LIGHT;
    if (strstr(d->desc, "COPTER") || strstr(d->desc, "copter") || (d->type[0] && starts(d->type, HELI))) return GFX_HELI;
    if (d->type[0] && starts(d->type, HEAVY)) return GFX_HEAVY;
    return (d->have & RJ_GS) && d->gs < 180 && (!(d->have & RJ_ALT) || d->alt < 12000) ? GFX_LIGHT : GFX_JET;
}

/* the runway end a is landing on or leaving, if any: flying along its extended centreline,
 * low enough, and coming down to it (or climbing away from it) */
static void runway(rm_t *m, rm_ac_t *a, uint32_t now_ms)
{
    a->rwy = -1;
    a->phase = RM_NONE;
    if (a->d.ground || !(a->d.have & RJ_ALT) || !(a->d.have & RJ_TRK) || !(a->d.have & RJ_GS) || a->d.gs < 60) return;
    float vs = a->d.have & RJ_VS ? a->d.vs : 0, best = 1e9f;
    for (int k = 0; k < m->n_end; k++) {
        rm_end_t *e = &m->end[k];
        float dx = a->x - e->tx, dy = a->y - e->ty;
        if (fabsf(dx) > 14 || fabsf(dy) > 14) continue;
        float agl = (float)(a->d.alt - e->elev_ft);
        if (agl > 4000 || agl < -300 || fabsf(geo_wrap(a->d.trk - e->hdg)) > 15) continue;
        float along = dx * e->ux + dy * e->uy, cross = fabsf(dx * e->uy - dy * e->ux);
        int phase = RM_NONE;
        if (along >= -12 && along <= 0.3f && cross < 0.4f + 0.05f * -along && vs <= 300 &&
            agl < 450 * -along + 1000)                       /* ~3 degree path, and some */
            phase = RM_ARR;
        else if (along >= 0 && along <= e->len_nm + 8 && cross < 0.6f && vs > 300)
            phase = RM_DEP;
        if (phase && cross < best) {
            best = cross;
            a->rwy = (int16_t)k;
            a->phase = (uint8_t)phase;
        }
    }
    if (a->rwy >= 0) {
        rm_end_t *e = &m->end[a->rwy];
        if (a->phase == RM_ARR) e->arr_ms = now_ms ? now_ms : 1;
        else e->dep_ms = now_ms ? now_ms : 1;
    }
}

bool rm_active(const rm_end_t *e, uint32_t now_ms, bool arrivals)
{
    uint32_t t = arrivals ? e->arr_ms : e->dep_ms;
    return t && (int32_t)(now_ms - t) < RM_ACTIVE_MS;
}

void rm_expire(rm_t *m, uint32_t now_ms)
{
    int j = 0;
    for (int i = 0; i < m->n; i++)
        if ((int32_t)(now_ms - m->ac[i].fix_ms) < RM_DROP_MS) {
            if (j != i) m->ac[j] = m->ac[i];
            j++;
        }
    if (j != m->n) {
        m->n = j;
        rehash(m);
    }
}

void rm_poll_done(rm_t *m, uint32_t now_ms)
{
    rm_expire(m, now_ms);
    for (int i = 0; i < m->n; i++)
        if (m->ac[i].heard_ms == now_ms) runway(m, &m->ac[i], now_ms);
    m->poll_ms = now_ms ? now_ms : 1;
}
