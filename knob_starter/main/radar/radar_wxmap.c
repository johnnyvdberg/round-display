/* radar_wxmap.c — see radar_wxmap.h */
#include "radar_wxmap.h"
#include <math.h>
#include <string.h>

#define PI    3.14159265358979323846
#define NODE  8                    /* the projection is worked out exactly every NODE px, between linearly */
#define S     360
#define C     180

/* Web Mercator, in pixels of the whole world at zoom z */
static double merc_x(double lon, int z) { return (lon + 180.0) / 360.0 * (double)(WX_TILE << z); }
static double merc_y(double lat, int z)
{
    if (lat > 85.05) lat = 85.05;
    if (lat < -85.05) lat = -85.05;
    double s = sin(lat * GEO_RAD);
    return (0.5 - log((1 + s) / (1 - s)) / (4 * PI)) * (double)(WX_TILE << z);
}

/* NM a pixel of zoom z is wide at lat */
static double px_nm(int z, double lat) { return 2 * PI * GEO_R_NM * cos(lat * GEO_RAD) / (double)(WX_TILE << z); }

int wx_zoom(float range_nm, double lat)
{
    double want = range_nm / (double)C;              /* NM a screen pixel */
    double z = log(px_nm(0, lat) / want) / log(2.0);
    int zi = (int)floor(z + 0.5);
    return zi < 0 ? 0 : zi > WX_ZMAX ? WX_ZMAX : zi;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void wx_span(double lat, double lon, float range_nm, int z, int *tx0, int *ty0, int *nx, int *ny)
{
    double dlat = range_nm / 60.0, top = lat + dlat, bot = lat - dlat;
    double far = fabs(top) > fabs(bot) ? top : bot;   /* meridians closest: the widest in longitude */
    double c = cos((far > 89 ? 89 : far < -89 ? -89 : far) * GEO_RAD);
    double dlon = range_nm / (60.0 * c);
    if (dlon > 179) dlon = 179;
    int last = (1 << z) - 1;
    int x0 = clampi((int)floor(merc_x(lon - dlon, z) / WX_TILE), 0, last);
    int x1 = clampi((int)floor(merc_x(lon + dlon, z) / WX_TILE), 0, last);
    int y0 = clampi((int)floor(merc_y(top, z) / WX_TILE), 0, last);
    int y1 = clampi((int)floor(merc_y(bot, z) / WX_TILE), 0, last);
    if (x1 - x0 + 1 > WX_SIDE) {                     /* the middle ones */
        x0 = clampi((int)floor(merc_x(lon, z) / WX_TILE) - WX_SIDE / 2, 0, last);
        x1 = x0 + WX_SIDE - 1;
    }
    if (y1 - y0 + 1 > WX_SIDE) {
        y0 = clampi((int)floor(merc_y(lat, z) / WX_TILE) - WX_SIDE / 2, 0, last);
        y1 = y0 + WX_SIDE - 1;
    }
    *tx0 = x0;
    *ty0 = y0;
    *nx = clampi(x1 - x0 + 1, 1, WX_SIDE);
    *ny = clampi(y1 - y0 + 1, 1, WX_SIDE);
}

bool wx_has(const wx_grid_t *g, uint32_t time, int z, int tx, int ty)
{
    if (!g || !g->time || g->time != time || g->z != z) return false;
    int i = tx - g->tx0, j = ty - g->ty0;
    return i >= 0 && j >= 0 && i < g->nx && j < g->ny && g->have[j * WX_SIDE + i];
}

bool wx_covers(const wx_grid_t *g, uint32_t time, int z, int tx0, int ty0, int nx, int ny)
{
    for (int j = 0; j < ny; j++)
        for (int i = 0; i < nx; i++)
            if (!wx_has(g, time, z, tx0 + i, ty0 + j)) return false;
    return true;
}

void wx_begin(wx_grid_t *g, uint32_t time, int z, int tx0, int ty0, int nx, int ny)
{
    g->time = time;
    g->z = z;
    g->tx0 = tx0;
    g->ty0 = ty0;
    g->nx = clampi(nx, 1, WX_SIDE);
    g->ny = clampi(ny, 1, WX_SIDE);
    memset(g->have, 0, sizeof g->have);
    g->n_pal = 1;
    g->rgba[0] = g->pre[0] = 0;
    memset(g->px, 0, sizeof g->px);
}

static uint32_t premul(uint32_t c)
{
    uint32_t a = c >> 24, r = c & 255, gg = (c >> 8) & 255, b = (c >> 16) & 255;
    return a << 24 | ((b * a + 127) / 255) << 16 | ((gg * a + 127) / 255) << 8 | (r * a + 127) / 255;
}

/* the index of colour c (0xAABBGGRR), added if new; past WX_COLORS the nearest */
static uint8_t pal_index(wx_grid_t *g, uint32_t c)
{
    if ((c >> 24) < 6) return 0;                        /* next to nothing: no rain */
    for (int k = 1; k < g->n_pal; k++)
        if (g->rgba[k] == c) return (uint8_t)k;
    if (g->n_pal < WX_COLORS) {
        g->rgba[g->n_pal] = c;
        g->pre[g->n_pal] = premul(c);
        return (uint8_t)g->n_pal++;
    }
    int best = 1;
    long bd = -1;
    for (int k = 1; k < g->n_pal; k++) {
        long d = 0;
        for (int s = 0; s < 32; s += 8) {
            long e = (long)((c >> s) & 255) - (long)((g->rgba[k] >> s) & 255);
            d += e * e;
        }
        if (bd < 0 || d < bd) { bd = d; best = k; }
    }
    return (uint8_t)best;
}

bool wx_put(wx_grid_t *g, int tx, int ty, const uint8_t *rgba, int w, int h)
{
    int i = tx - g->tx0, j = ty - g->ty0;
    if (!rgba || w != WX_TILE || h != WX_TILE || i < 0 || j < 0 || i >= g->nx || j >= g->ny) return false;
    /* a small cache of the last colours: a tile has a few dozen, in runs */
    uint32_t key[64];
    uint8_t val[64];
    memset(key, 0, sizeof key);
    for (int y = 0; y < WX_TILE; y++) {
        uint8_t *row = &g->px[(size_t)(j * WX_TILE + y) * WX_W + i * WX_TILE];
        const uint8_t *p = rgba + (size_t)y * WX_TILE * 4;
        for (int x = 0; x < WX_TILE; x++, p += 4) {
            uint32_t c = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
            if (p[3] < 6) { row[x] = 0; continue; }
            unsigned hsh = (c * 2654435761u) >> 26;
            if (key[hsh] != c) {
                key[hsh] = c;
                val[hsh] = pal_index(g, c);
            }
            row[x] = val[hsh];
        }
    }
    g->have[j * WX_SIDE + i] = true;
    return true;
}

bool wx_copy(wx_grid_t *g, const wx_grid_t *from, int tx, int ty)
{
    if (!wx_has(from, g->time, g->z, tx, ty)) return false;
    int i = tx - g->tx0, j = ty - g->ty0, fi = tx - from->tx0, fj = ty - from->ty0;
    if (i < 0 || j < 0 || i >= g->nx || j >= g->ny) return false;
    uint8_t map[WX_COLORS];
    for (int k = 0; k < from->n_pal; k++) map[k] = k ? pal_index(g, from->rgba[k]) : 0;
    for (int k = from->n_pal; k < WX_COLORS; k++) map[k] = 0;
    for (int y = 0; y < WX_TILE; y++) {
        uint8_t *d = &g->px[(size_t)(j * WX_TILE + y) * WX_W + i * WX_TILE];
        const uint8_t *s = &from->px[(size_t)(fj * WX_TILE + y) * WX_W + fi * WX_TILE];
        for (int x = 0; x < WX_TILE; x++) d[x] = map[s[x]];
    }
    g->have[j * WX_SIDE + i] = true;
    return true;
}

/* ------------------------------------------------------------------ draw ---- */
static inline uint8_t at(const wx_grid_t *g, int x, int y)
{
    return (unsigned)x < (unsigned)(g->nx * WX_TILE) && (unsigned)y < (unsigned)(g->ny * WX_TILE) ? g->px[(size_t)y * WX_W + x] : 0;
}

/* premultiplied src (0xAABBGGRR) at opacity over one swapped RGB565 pixel */
static inline void over(uint16_t *p, uint32_t src, int op)
{
    int a = (int)((src >> 24) * (uint32_t)op) >> 8;
    if (a <= 0) return;
    int r = (int)((src & 255) * (uint32_t)op) >> 8, gg = (int)(((src >> 8) & 255) * (uint32_t)op) >> 8,
        b = (int)(((src >> 16) & 255) * (uint32_t)op) >> 8;
    uint16_t v = (uint16_t)(*p >> 8 | *p << 8);
    int dr = (v >> 11) & 31, dg = (v >> 5) & 63, db = v & 31;
    int ia = 255 - a;
    int R = ((dr << 3 | dr >> 2) * ia + 127) / 255 + r, G = ((dg << 2 | dg >> 4) * ia + 127) / 255 + gg,
        B = ((db << 3 | db >> 2) * ia + 127) / 255 + b;
    if (R > 255) R = 255;
    if (G > 255) G = 255;
    if (B > 255) B = 255;
    v = (uint16_t)((R >> 3) << 11 | (G >> 2) << 5 | B >> 3);
    *p = (uint16_t)(v >> 8 | v << 8);
}

/* the four colours around (fx, fy: 0-255 between them), blended */
static inline uint32_t bilinear(const wx_grid_t *g, uint8_t i00, uint8_t i10, uint8_t i01, uint8_t i11, int fx, int fy)
{
    uint32_t c00 = g->pre[i00], c10 = g->pre[i10], c01 = g->pre[i01], c11 = g->pre[i11], out = 0;
    int w00 = (256 - fx) * (256 - fy), w10 = fx * (256 - fy), w01 = (256 - fx) * fy, w11 = fx * fy;
    for (int s = 0; s < 32; s += 8) {
        uint32_t v = (((c00 >> s) & 255) * (uint32_t)w00 + ((c10 >> s) & 255) * (uint32_t)w10 +
                      ((c01 >> s) & 255) * (uint32_t)w01 + ((c11 >> s) & 255) * (uint32_t)w11 + 32768) >> 16;
        out |= (v > 255 ? 255 : v) << s;
    }
    return out;
}

static int32_t fix(double v)                         /* 16.16, far off the grid held there */
{
    v *= 65536.0;
    return (int32_t)(v > 1e9 ? 1e9 : v < -1e9 ? -1e9 : v);
}

void wx_draw(gfx_t *dst, const wx_grid_t *g, const geo_home_t *c, float ppn, int opacity)
{
    if (!g || !g->time || !c || ppn <= 0 || opacity <= 0 || dst->w != S || dst->h != S) return;
    if (opacity > 255) opacity = 255;
    /* grid coordinates (16.16, pixel centres at whole numbers) every NODE screen pixels, two
     * rows of them at a time (the stack is small, and two drawers may run at once) */
    enum { N = S / NODE + 1 };
    int32_t gx[2][N + 1], gy[2][N + 1];
    const double ox = (double)g->tx0 * WX_TILE + 0.5, oy = (double)g->ty0 * WX_TILE + 0.5;
    int top = -1;                                   /* the last node row worked out */
    /* bigger grid pixels than the screen's: blend between them, else the nearest */
    bool smooth = px_nm(g->z, c->lat) * ppn > 1.25;
    for (int y = 0; y < S; y++) {
        int dy = y - C, r2 = (C - 1) * (C - 1) - (dy * dy + dy), xa, xb;   /* the round screen */
        if (r2 < 0) continue;
        int half = (int)sqrt((double)r2);
        xa = C - half - 1;
        xb = C + half;
        if (xa < 0) xa = 0;
        if (xb > S - 1) xb = S - 1;
        int j = y / NODE, fy = y % NODE;
        if (top < j - 1) top = j - 1;               /* rows skipped (outside the round screen) */
        while (top < j + 1) {                        /* node rows j and j + 1 */
            int r = ++top;
            for (int i = 0; i < N; i++) {
                double lat, lon;
                geo_ll(c, (float)((i * NODE + 0.5f - C) / ppn), (float)((C - (r * NODE + 0.5f)) / ppn), &lat, &lon);
                gx[r & 1][i] = fix(merc_x(lon, g->z) - ox);
                gy[r & 1][i] = fix(merc_y(lat, g->z) - oy);
            }
        }
        const int32_t *ax = gx[j & 1], *bx = gx[(j + 1) & 1], *ay = gy[j & 1], *by = gy[(j + 1) & 1];
        uint16_t *row = &dst->px[y * S];
        for (int x = xa; x <= xb;) {
            int i = x / NODE, end = (i + 1) * NODE - 1;
            if (end > xb) end = xb;
            /* this row of the cell: its ends, then a step a pixel */
            int64_t lx = ax[i] + (int64_t)(bx[i] - ax[i]) * fy / NODE, ly = ay[i] + (int64_t)(by[i] - ay[i]) * fy / NODE;
            int64_t rx = ax[i + 1] + (int64_t)(bx[i + 1] - ax[i + 1]) * fy / NODE;
            int64_t ry = ay[i + 1] + (int64_t)(by[i + 1] - ay[i + 1]) * fy / NODE;
            int32_t sx = (int32_t)((rx - lx) / NODE), sy = (int32_t)((ry - ly) / NODE);
            int32_t px = (int32_t)(lx + (int64_t)sx * (x - i * NODE)), py = (int32_t)(ly + (int64_t)sy * (x - i * NODE));
            for (; x <= end; x++, px += sx, py += sy) {
                int xi = px >> 16, yi = py >> 16;      /* arithmetic: floor */
                if (smooth) {
                    uint8_t i00 = at(g, xi, yi), i10 = at(g, xi + 1, yi), i01 = at(g, xi, yi + 1), i11 = at(g, xi + 1, yi + 1);
                    if (!(i00 | i10 | i01 | i11)) continue;
                    over(&row[x], bilinear(g, i00, i10, i01, i11, (px >> 8) & 255, (py >> 8) & 255), opacity);
                } else {
                    uint8_t k = at(g, (px + 32768) >> 16, (py + 32768) >> 16);
                    if (k) over(&row[x], g->pre[k], opacity);
                }
            }
        }
    }
}
