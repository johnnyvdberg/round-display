/* radar_json.c — see radar_json.h */
#include "radar_json.h"
#include <stdlib.h>
#include <string.h>

typedef struct { const char *p, *end; } rd_t;

static void ws(rd_t *r)
{
    while (r->p < r->end && (*r->p == ' ' || *r->p == '\n' || *r->p == '\r' || *r->p == '\t')) r->p++;
}

static bool eat(rd_t *r, char c)
{
    ws(r);
    if (r->p < r->end && *r->p == c) {
        r->p++;
        return true;
    }
    return false;
}

/* a string into out (cut to size - 1 bytes, never in a UTF-8 character; \u escapes become '?') */
static bool str(rd_t *r, char *out, size_t size)
{
    size_t n = 0;
    if (!eat(r, '"')) return false;
    while (r->p < r->end && *r->p != '"') {
        char c = *r->p++;
        if (c == '\\') {
            if (r->p >= r->end) return false;
            c = *r->p++;
            if (c == 'u') {
                if (r->end - r->p < 4) return false;
                r->p += 4;
                c = '?';
            } else if (c == 'n' || c == 't' || c == 'r' || c == 'b' || c == 'f') {
                c = ' ';
            }
        }
        if (out && n + 1 < size) out[n++] = c;
    }
    if (r->p >= r->end) return false;
    r->p++;
    if (out && size) {
        while (n > 0 && ((unsigned char)out[n - 1] & 0xC0) == 0x80) n--;   /* a cut character */
        if (n > 0 && ((unsigned char)out[n - 1] & 0xC0) == 0xC0) n--;
        out[n] = 0;
        while (n > 0 && out[n - 1] == ' ') out[--n] = 0;    /* "KLM1234 " */
    }
    return true;
}

static bool number(rd_t *r, double *v)
{
    char buf[32];
    size_t n = 0;
    ws(r);
    while (r->p < r->end && n + 1 < sizeof buf && strchr("+-0123456789.eE", *r->p)) buf[n++] = *r->p++;
    if (!n) return false;
    buf[n] = 0;
    char *e;
    *v = strtod(buf, &e);
    return *e == 0;
}

static bool skip(rd_t *r, int depth)
{
    ws(r);
    if (r->p >= r->end || depth > 16) return false;
    char c = *r->p;
    if (c == '"') return str(r, NULL, 0);
    if (c == '{' || c == '[') {
        char close = c == '{' ? '}' : ']';
        r->p++;
        if (eat(r, close)) return true;
        do {
            if (c == '{' && (!str(r, NULL, 0) || !eat(r, ':'))) return false;
            if (!skip(r, depth + 1)) return false;
        } while (eat(r, ','));
        return eat(r, close);
    }
    if (c == 't' || c == 'n') {
        if (r->end - r->p < 4) return false;
        r->p += 4;
        return true;
    }
    if (c == 'f') {
        if (r->end - r->p < 5) return false;
        r->p += 5;
        return true;
    }
    double v;
    return number(r, &v);
}

static bool num_field(rd_t *r, double *v)   /* a number, or false for null and the rest (skipped) */
{
    ws(r);
    if (r->p < r->end && (*r->p == '-' || (*r->p >= '0' && *r->p <= '9'))) return number(r, v);
    skip(r, 0);
    return false;
}

static uint32_t hex(const char *s)
{
    uint32_t v = 0;
    if (*s == '~') s++;
    for (; *s; s++) {
        int d = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'f' ? *s - 'a' + 10 : *s >= 'A' && *s <= 'F' ? *s - 'A' + 10 : -1;
        if (d < 0) break;
        v = v << 4 | (uint32_t)d;
    }
    return v & 0xFFFFFF;
}

static bool aircraft(rd_t *r, rj_ac_t *a)
{
    char key[24], s[32];
    double v;
    memset(a, 0, sizeof *a);
    if (!eat(r, '{')) return false;
    if (eat(r, '}')) return true;
    do {
        if (!str(r, key, sizeof key) || !eat(r, ':')) return false;
        ws(r);
        const char *at = r->p;
#define K(name) (!strcmp(key, name))
#define NUM(name, field, bit) else if (K(name)) { if (num_field(r, &v)) { a->field = v; a->have |= bit; } }
        if (K("hex")) {
            if (!str(r, s, sizeof s)) return false;
            a->hex = hex(s) | (s[0] == '~' ? RJ_HEX_OTHER : 0);
        }
        else if (K("flight")) { if (!str(r, a->flight, sizeof a->flight)) return false; }
        else if (K("r")) { if (!str(r, a->reg, sizeof a->reg)) return false; }
        else if (K("t")) { if (!str(r, a->type, sizeof a->type)) return false; }
        else if (K("desc")) { if (!str(r, a->desc, sizeof a->desc)) return false; }
        else if (K("ownOp")) { if (!str(r, a->op, sizeof a->op)) return false; }
        else if (K("squawk")) { if (!str(r, a->squawk, sizeof a->squawk)) return false; }
        else if (K("category")) { if (!str(r, a->cat, sizeof a->cat)) return false; }
        else if (K("emergency")) {
            if (!str(r, s, sizeof s)) return false;
            a->emergency = s[0] && strcmp(s, "none");
        }
        else if (K("alt_baro")) {
            if (*at == '"') {
                if (!str(r, s, sizeof s)) return false;
                if (!strcmp(s, "ground")) { a->ground = true; a->alt = 0; a->have |= RJ_ALT; }
            } else if (num_field(r, &v)) { a->alt = (int32_t)v; a->have |= RJ_ALT; }
        }
        else if (K("lat")) { if (num_field(r, &v)) { a->lat = v; a->have |= RJ_POS; } }
        else if (K("lon")) { if (num_field(r, &v)) { a->lon = v; a->have |= RJ_POS << 16; } }
        NUM("gs", gs, RJ_GS)
        NUM("track", trk, RJ_TRK)
        NUM("track_rate", rate, RJ_RATE)
        NUM("baro_rate", vs, RJ_VS)
        NUM("tas", tas, RJ_TAS)
        NUM("ias", ias, RJ_IAS)
        NUM("mach", mach, RJ_MACH)
        NUM("true_heading", hdg, RJ_HDG)
        NUM("wd", wd, RJ_WIND)
        NUM("ws", ws, RJ_WIND << 16)
        NUM("oat", oat, RJ_OAT)
        NUM("seen_pos", seen_pos, RJ_SEEN_POS)
        else if (K("nav_altitude_mcp")) { if (num_field(r, &v)) { a->nav_alt = (int32_t)v; a->have |= RJ_NAV_ALT; } }
        else if (K("geom_rate") && !(a->have & RJ_VS)) { if (num_field(r, &v)) { a->vs = v; a->have |= RJ_VS; } }
        else if (!skip(r, 0)) return false;
#undef NUM
#undef K
        if (r->p == at) return false;            /* nothing read: not JSON */
    } while (eat(r, ','));
    /* both halves of the pairs, or neither */
    a->have = (a->have & 0xFFFF) & ~((RJ_POS | RJ_WIND) & ~(a->have >> 16));
    return eat(r, '}');
}

int rj_parse(const char *json, size_t len, rj_cb_t cb, void *ctx, double *now_s)
{
    rd_t r = { json, json + len };
    char key[16];
    int n = 0;
    bool list = false;
    if (now_s) *now_s = 0;
    if (!eat(&r, '{')) return -1;
    if (eat(&r, '}')) return -1;
    do {
        if (!str(&r, key, sizeof key) || !eat(&r, ':')) return -1;
        if (!strcmp(key, "ac") || !strcmp(key, "aircraft")) {
            ws(&r);
            if (r.p < r.end && *r.p == 'n') { if (!skip(&r, 0)) return -1; list = true; continue; }   /* null */
            if (!eat(&r, '[')) return -1;
            list = true;
            if (eat(&r, ']')) continue;
            do {
                rj_ac_t a;
                if (!aircraft(&r, &a)) return -1;
                if (a.hex) {
                    cb(&a, ctx);
                    n++;
                }
            } while (eat(&r, ','));
            if (!eat(&r, ']')) return -1;
        } else if (!strcmp(key, "now")) {
            double v;
            if (!num_field(&r, &v)) continue;
            if (now_s) *now_s = v > 1e11 ? v / 1000 : v;     /* airplanes.live: ms; readsb: s */
        } else if (!skip(&r, 0)) {
            return -1;
        }
    } while (eat(&r, ','));
    return list && eat(&r, '}') ? n : -1;
}
