/* radar_motion.c: how well the radar's model follows real traffic, from recorded adsb.lol answers
 * (tools/radar_record.py). The answers go through the firmware's own parser and model as the knob
 * gets them: each one at the local time its last byte came. A frame every 33 ms draws every
 * aircraft where rm_pos puts it; that is scored against where it really was then, from the
 * recorded fixes themselves (the one before and the one after, in the server's time, a straight
 * line between). Only aircraft in the air, faster than 50 kt.
 *
 *   radar_motion DIR [--stamp last|first]
 *     last:  a fix is (last byte) - seen_pos: what the knob did (the answer's download time counts
 *            as the aircraft's age)
 *     first: (first byte) - seen_pos
 *     server: (the answer's "now", on the local clock) - seen_pos; the clocks' offset is the
 *            largest (server now - first byte) so far, as the knob would know it
 *
 * What it prints, in NM and in pixels at the 2.5 NM range (72 px a NM):
 *   error:      drawn - true, every frame
 *   correction: at each new fix, how far the new prediction is from where it was drawn
 *   jerk:       frame-to-frame change of the drawn velocity, as px/s per frame; and the frames where
 *               the drawn aircraft goes backwards (against the way it really goes) */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "radar/radar_json.h"
#include "radar/radar_model.h"

/* dead reckoning from the last fix alone, no smoothing (radar_model.c) */
void rm_reckon(const rm_ac_t *a, uint32_t now_ms, float *x, float *y, float *trk);

static double PX_NM = 72.0;    /* 180 px for the range, 2.5 NM unless --range */
#define MAX_ANS 2000
#define MAX_FIX 400000
#define FRAME   33

typedef struct { uint32_t hex; double t, lat, lon; } fix_t;   /* t: server ms */
typedef struct { char *json; size_t len; double now_s; uint32_t sent, first, last; } ans_t;

static ans_t s_ans[MAX_ANS];
static int s_n_ans;
static fix_t *s_fix;
static int s_n_fix;
static ans_t *s_cur;

static void keep_fix(const rj_ac_t *a, void *ctx)
{
    (void)ctx;
    if (!(a->have & RJ_POS) || s_n_fix >= MAX_FIX) return;
    double t = s_cur->now_s * 1000 - (a->have & RJ_SEEN_POS ? a->seen_pos * 1000 : 0);
    s_fix[s_n_fix++] = (fix_t){ a->hex, t, a->lat, a->lon };
}

static void skip(const rj_ac_t *a, void *ctx) { (void)a; (void)ctx; }

static int by_hex_t(const void *x, const void *y)
{
    const fix_t *a = x, *b = y;
    if (a->hex != b->hex) return a->hex < b->hex ? -1 : 1;
    return (a->t > b->t) - (a->t < b->t);
}

static int by_dbl(const void *x, const void *y)
{
    double a = *(const double *)x, b = *(const double *)y;
    return (a > b) - (a < b);
}

/* the fixes of hex: [*lo, *hi) */
static int fixes_of(uint32_t hex, int *lo)
{
    int a = 0, b = s_n_fix;
    while (a < b) { int m = (a + b) / 2; if (s_fix[m].hex < hex) a = m + 1; else b = m; }
    *lo = a;
    while (b < s_n_fix && s_fix[b].hex == hex) b++;
    return b;
}

/* where hex really was at server time t: between two fixes at most 15 s apart */
static bool truth(const rm_t *m, uint32_t hex, double t, float *x, float *y)
{
    int lo, hi = fixes_of(hex, &lo);
    for (int i = lo; i + 1 < hi; i++) {
        const fix_t *a = &s_fix[i], *b = &s_fix[i + 1];
        if (a->t <= t && t <= b->t && b->t - a->t <= 15000 && b->t > a->t) {
            double k = (t - a->t) / (b->t - a->t);
            geo_xy(&m->home, a->lat + (b->lat - a->lat) * k, a->lon + (b->lon - a->lon) * k, x, y);
            return true;
        }
    }
    return false;
}

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    *len = fread(b, 1, (size_t)n, f);
    b[*len] = 0;
    fclose(f);
    return b;
}

typedef struct { double *v; int n, cap; } vec_t;
static void push(vec_t *v, double x)
{
    if (v->n == v->cap) { v->cap = v->cap ? v->cap * 2 : 4096; v->v = realloc(v->v, v->cap * sizeof *v->v); }
    v->v[v->n++] = x;
}
static double pct(vec_t *v, double p)
{
    if (!v->n) return NAN;
    qsort(v->v, v->n, sizeof *v->v, by_dbl);
    return v->v[(int)fmin(v->n - 1, p / 100 * v->n)];
}

/* per aircraft, the last frame's drawn position and velocity */
#define HIST (1000 / FRAME)        /* frames in a second */
typedef struct { uint32_t hex; float x, y, vx, vy; int px, py; bool have, have_v, have_px;
                 float hvx[HIST], hvy[HIST]; int hn; } prev_t;
typedef struct { uint32_t hex; char flight[9]; float nm, gs, seen, rate; bool rate_rep; } worst_t;
static worst_t s_worst[16];
static void worst(const rj_ac_t *d, float nm, float rate)
{
    int k = 15;
    if (nm <= s_worst[k].nm) return;
    for (int i = 0; i < 16; i++) if (s_worst[i].hex == d->hex) { if (nm <= s_worst[i].nm) return; k = i; break; }
    s_worst[k] = (worst_t){ d->hex, "", nm, d->gs, d->seen_pos, rate, (d->have & RJ_RATE) != 0 };
    memcpy(s_worst[k].flight, d->flight, 8);
    for (; k > 0 && s_worst[k].nm > s_worst[k - 1].nm; k--) { worst_t t = s_worst[k]; s_worst[k] = s_worst[k - 1]; s_worst[k - 1] = t; }
}
static prev_t s_prev[RM_MAX];

static rj_ac_t s_batch[4000];
static int s_nb;
static void collect(const rj_ac_t *a, void *ctx) { (void)ctx; if (s_nb < 4000) s_batch[s_nb++] = *a; }

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "radar_motion DIR [--stamp last|first]\n"); return 2; }
    const char *dir = argv[1], *stamp = "last";
    for (int i = 2; i + 1 < argc; i++) {
        if (!strcmp(argv[i], "--stamp")) stamp = argv[++i];
        else if (!strcmp(argv[i], "--range")) PX_NM = 180.0 / atof(argv[++i]);
    }
    int mode = !strcmp(stamp, "first") ? 1 : !strcmp(stamp, "server") ? 2 : 0;
    double run_off = -1e300;                         /* "server": the offset known so far */

    char path[1024];
    snprintf(path, sizeof path, "%s/index.tsv", dir);
    FILE *idx = fopen(path, "r");
    if (!idx) { perror(path); return 1; }
    s_fix = malloc(MAX_FIX * sizeof *s_fix);
    char name[64];
    unsigned sent, fb, lb;
    while (s_n_ans < MAX_ANS && fscanf(idx, "%63s %u %u %u", name, &sent, &fb, &lb) == 4) {
        ans_t *a = &s_ans[s_n_ans];
        snprintf(path, sizeof path, "%s/%s", dir, name);
        if (!(a->json = slurp(path, &a->len))) continue;
        a->sent = sent; a->first = fb; a->last = lb;
        s_cur = a;
        if (rj_parse(a->json, a->len, skip, NULL, &a->now_s) < 0 || a->now_s <= 0) { free(a->json); continue; }
        rj_parse(a->json, a->len, keep_fix, NULL, NULL);      /* "now" comes after the aircraft */
        s_n_ans++;
    }
    fclose(idx);
    if (s_n_ans < 3) { fprintf(stderr, "too few answers\n"); return 1; }
    qsort(s_fix, s_n_fix, sizeof *s_fix, by_hex_t);
    int w = 0;                                       /* the same fix in several answers: once */
    for (int i = 0; i < s_n_fix; i++)
        if (!w || s_fix[i].hex != s_fix[w - 1].hex || s_fix[i].lat != s_fix[w - 1].lat || s_fix[i].lon != s_fix[w - 1].lon)
            s_fix[w++] = s_fix[i];
    s_n_fix = w;

    /* the two clocks: server ms = local ms + off; the answer is made before its first byte comes
     * (server now - off <= first), so the largest (server now - first byte) is the nearest */
    double off = -1e300;
    vec_t dl = { 0 }, fbv = { 0 };
    for (int i = 0; i < s_n_ans; i++) {
        off = fmax(off, s_ans[i].now_s * 1000 - s_ans[i].first);
        push(&dl, s_ans[i].last - s_ans[i].sent);
        push(&fbv, s_ans[i].first - s_ans[i].sent);
    }
    printf("%d answers over %.0f s, %d fixes; first byte after %.0f ms (p50) / %.0f (p90), last byte %.0f / %.0f\n",
           s_n_ans, (s_ans[s_n_ans - 1].last - s_ans[0].last) / 1000.0, s_n_fix, pct(&fbv, 50), pct(&fbv, 90),
           pct(&dl, 50), pct(&dl, 90));

    rm_t m;
    if (!rm_init(&m, NULL, 51.8492, 4.2436)) return 1;
    vec_t along = { 0 }, cross = { 0 };
    vec_t err = { 0 }, corr = { 0 }, jerk = { 0 }, surge = { 0 }, wob = { 0 }, wob_t = { 0 }, wob_px = { 0 };
    long frames = 0, back = 0, steps = 0, back_steps = 0, updates = 0;
    int next = 0;
    uint32_t t_end = s_ans[s_n_ans - 1].last;
    for (uint32_t now = s_ans[0].last; now <= t_end; now += FRAME) {
        while (next < s_n_ans && s_ans[next].last <= now) {      /* an answer came */
            ans_t *a = &s_ans[next++];
            s_nb = 0;
            rj_parse(a->json, a->len, collect, NULL, NULL);
            run_off = fmax(run_off, a->now_s * 1000 - a->first);
            uint32_t base = mode == 1 ? a->first : mode == 2 ? (uint32_t)llround(a->now_s * 1000 - run_off) : a->last;
            for (int i = 0; i < s_nb; i++) {
                rj_ac_t d = s_batch[i];
                float seen = d.have & RJ_SEEN_POS ? d.seen_pos : 0;
                d.seen_pos = seen + (float)(now - base) / 1000.0f;    /* its age at this moment */
                d.have |= RJ_SEEN_POS;
                int k = rm_find(&m, d.hex);
                float bx = 0, by = 0, bt;
                bool was = k >= 0;
                if (was) rm_pos(&m.ac[k], now, &bx, &by, &bt);
                rm_add(&m, &d, now);
                k = rm_find(&m, d.hex);
                if (was && k >= 0 && !d.ground && d.gs > 50) {
                    /* the correction: the new path, now, against where it was drawn (a repeated
                     * fix too, if the model moved it) */
                    float nx, ny, nt;
                    rm_reckon(&m.ac[k], now, &nx, &ny, &nt);
                    double c = hypot(nx - bx, ny - by);
                    updates++;
                    if (c > 0.0005) { push(&corr, c); worst(&d, (float)c, m.ac[k].rate); }
                    float ux = sinf(nt * (float)GEO_RAD), uy = cosf(nt * (float)GEO_RAD);
                    if (fabsf(m.ac[k].rate) < 0.5f) {
                        push(&along, fabs((nx - bx) * ux + (ny - by) * uy));
                        push(&cross, fabs((nx - bx) * uy - (ny - by) * ux));
                    }
                }
            }
            rm_poll_done(&m, now);
        }
        rm_expire(&m, now);
        for (int i = 0; i < m.n; i++) {
            const rm_ac_t *a = &m.ac[i];
            prev_t *p = &s_prev[i];
            if (p->hex != a->d.hex) *p = (prev_t){ .hex = a->d.hex };
            if (a->d.ground || a->d.gs < 50) { p->have = p->have_v = false; p->hn = 0; continue; }
            float x, y, t, tx, ty;
            rm_pos(a, now, &x, &y, &t);
            /* wobble: how much its drawn velocity changed in the last second, flying straight */
            if (p->have) {
                float vx = (x - p->x) * 1000 / FRAME, vy = (y - p->y) * 1000 / FRAME, v = hypotf(vx, vy);
                int k = p->hn % HIST;
                if (p->hn >= HIST && v > 0.01f)
                {
                    float wv = hypotf(vx - p->hvx[k], vy - p->hvy[k]) / v;
                    push(fabsf(a->rate) < 0.5f ? &wob : &wob_t, wv);
                    push(&wob_px, hypotf(vx - p->hvx[k], vy - p->hvy[k]) * PX_NM);
                    if (getenv("WOBBLY") && wv > atof(getenv("WOBBLY")))
                        printf("  wobble %3.0f%% %06X %-8s gs %3.0f rate %+5.2f%s alt %5d t %+6.1f s since fix %4.1f s\n", wv * 100,
                               a->d.hex, a->d.flight, a->d.gs, a->rate, a->d.have & RJ_RATE ? "r" : " ", a->d.alt,
                               (now - s_ans[0].last) / 1000.0, (int32_t)(now - a->fix_ms) / 1000.0);
                }
                p->hvx[k] = vx; p->hvy[k] = vy; p->hn++;
            }
            if (truth(&m, a->d.hex, now + off, &tx, &ty)) {
                push(&err, hypot(x - tx, y - ty));
                float tx2, ty2;
                if (p->have && truth(&m, a->d.hex, now + off + 1000, &tx2, &ty2)) {
                    float vx = (x - p->x) * 1000 / FRAME, vy = (y - p->y) * 1000 / FRAME;
                    float ux = tx2 - tx, uy = ty2 - ty, ul = hypotf(ux, uy);   /* NM in the next second */
                    if (ul > 0.01f) push(&surge, hypotf(vx - ux, vy - uy) / ul);
                    frames++;
                    if (ul > 0 && (vx * ux + vy * uy) / ul < 0) back++;
                    if (p->have_v) push(&jerk, hypot(vx - p->vx, vy - p->vy) * PX_NM);
                    p->vx = vx; p->vy = vy; p->have_v = true;
                }
            }
            p->x = x; p->y = y; p->have = true;
            /* on screen: whole pixels, as place() draws it; a step against the way it really goes */
            int px = (int)lround(x * PX_NM), py = (int)lround(-y * PX_NM);
            if (p->have_px && (px != p->px || py != p->py) && truth(&m, a->d.hex, now + off, &tx, &ty)) {
                float tx2, ty2;
                if (truth(&m, a->d.hex, now + off + 1000, &tx2, &ty2)) {
                    steps++;
                    if ((px - p->px) * (tx2 - tx) + (py - p->py) * -(ty2 - ty) < 0) back_steps++;
                }
            }
            p->px = px; p->py = py; p->have_px = true;
        }
    }
    printf("stamp %-5s  error NM p50 %.3f p90 %.3f p99 %.3f (px p50 %.1f p90 %.1f)\n", stamp, pct(&err, 50),
           pct(&err, 90), pct(&err, 99), pct(&err, 50) * PX_NM, pct(&err, 90) * PX_NM);
    printf("             correction NM p50 %.3f p90 %.3f p99 %.3f (px p50 %.1f p90 %.1f), %d fixes\n", pct(&corr, 50),
           pct(&corr, 90), pct(&corr, 99), pct(&corr, 50) * PX_NM, pct(&corr, 90) * PX_NM, corr.n);
    printf("             jerk px/s per frame p50 %.2f p99 %.1f p99.9 %.1f max %.0f;  backwards %.2f%% of %ld frames\n",
           pct(&jerk, 50), pct(&jerk, 99), pct(&jerk, 99.9), pct(&jerk, 100), 100.0 * back / (frames ? frames : 1), frames);
    printf("             speed off by (|drawn v - true v| / true speed) p50 %.0f%% p90 %.0f%% p99 %.0f%%\n",
           100 * pct(&surge, 50), 100 * pct(&surge, 90), 100 * pct(&surge, 99));
    printf("             not turning: along track NM p50 %.3f p90 %.3f, across p50 %.3f p90 %.3f\n", pct(&along, 50),
           pct(&along, 90), pct(&cross, 50), pct(&cross, 90));
    printf("             wobble (drawn velocity change in 1 s / speed, not turning) p90 %.1f%% p99 %.1f%% p99.9 %.0f%%\n",
           100 * pct(&wob, 90), 100 * pct(&wob, 99), 100 * pct(&wob, 99.9));
    printf("             wobble turning p50 %.1f%% p90 %.1f%% p99 %.1f%% (a steady 3 deg/s turn is 5.2%%)\n",
           100 * pct(&wob_t, 50), 100 * pct(&wob_t, 90), 100 * pct(&wob_t, 99));
    printf("             on screen: drawn speed change in 1 s, px/s, p90 %.2f p99 %.2f p99.9 %.1f max %.0f\n",
           pct(&wob_px, 90), pct(&wob_px, 99), pct(&wob_px, 99.9), pct(&wob_px, 100));
    printf("             pixel steps at %.1f NM: %ld, backwards %ld (%.2f%%); corrections > 0 in %d of %ld updates\n",
           180.0 / PX_NM, steps, back_steps, 100.0 * back_steps / (steps ? steps : 1), corr.n, updates);
    if (getenv("WORST"))
        for (int i = 0; i < 16 && s_worst[i].nm > 0; i++)
            printf("    %06X %-8s %.3f NM (%.0f px)  gs %3.0f  seen %4.1f s  rate %+.2f%s\n", s_worst[i].hex, s_worst[i].flight,
                   s_worst[i].nm, s_worst[i].nm * PX_NM, s_worst[i].gs, s_worst[i].seen, s_worst[i].rate,
                   s_worst[i].rate_rep ? " (reported)" : "");
    return 0;
}
