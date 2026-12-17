/* radar_gfx.c — see radar_gfx.h */
#include "radar_gfx.h"
#include <math.h>

uint16_t gfx_565s(uint32_t rgb)
{
    uint16_t v = (uint16_t)(((rgb >> 8) & 0xF800) | ((rgb >> 5) & 0x07E0) | ((rgb >> 3) & 0x001F));
    return (uint16_t)(v >> 8 | v << 8);
}

uint32_t gfx_mix(uint32_t a, uint32_t b, int k)
{
    uint32_t out = 0;
    for (int s = 0; s < 24; s += 8) {
        int ca = (a >> s) & 255, cb = (b >> s) & 255;
        out |= (uint32_t)((ca * (255 - k) + cb * k + 127) / 255) << s;
    }
    return out;
}

void gfx_blend(gfx_t *g, int x, int y, uint32_t rgb, int alpha)
{
    if ((unsigned)x >= (unsigned)g->w || (unsigned)y >= (unsigned)g->h || alpha <= 0) return;
    uint16_t *p = &g->px[y * g->w + x];
    if (alpha >= 255) {
        *p = gfx_565s(rgb);
        return;
    }
    uint16_t v = (uint16_t)(*p >> 8 | *p << 8);
    int r = (v >> 11) & 31, gg = (v >> 5) & 63, b = v & 31;
    int R = (rgb >> 19) & 31, G = (rgb >> 10) & 63, B = (rgb >> 3) & 31;
    r += ((R - r) * alpha + 128) >> 8;
    gg += ((G - gg) * alpha + 128) >> 8;
    b += ((B - b) * alpha + 128) >> 8;
    v = (uint16_t)(r << 11 | gg << 5 | b);
    *p = (uint16_t)(v >> 8 | v << 8);
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Wu's line */
void gfx_line(gfx_t *g, float x0, float y0, float x1, float y1, uint32_t rgb, int alpha)
{
    if ((x0 < -1 && x1 < -1) || (y0 < -1 && y1 < -1) || (x0 > g->w && x1 > g->w) || (y0 > g->h && y1 > g->h)) return;
    float dx = x1 - x0, dy = y1 - y0;
    int steep = fabsf(dy) > fabsf(dx);
    if (steep) {
        float t = x0; x0 = y0; y0 = t;
        t = x1; x1 = y1; y1 = t;
        t = dx; dx = dy; dy = t;
    }
    if (x0 > x1) {
        float t = x0; x0 = x1; x1 = t;
        t = y0; y0 = y1; y1 = t;
    }
    float grad = dx == 0 ? 0 : (y1 - y0) / (x1 - x0);
    int lim = steep ? g->h : g->w;
    float a = clampf(x0, -1, (float)lim), b = clampf(x1, -1, (float)lim);
    for (int x = (int)floorf(a + 0.5f); x <= (int)floorf(b + 0.5f); x++) {
        float y = y0 + grad * ((float)x - x0), f = y - floorf(y);
        int yi = (int)floorf(y);
        float cov = 1;
        if (x == (int)floorf(x0 + 0.5f)) cov = 0.5f + (floorf(x0 + 0.5f) - x0);   /* the ends */
        if (x == (int)floorf(x1 + 0.5f)) cov = 0.5f - (floorf(x1 + 0.5f) - x1);
        cov = clampf(cov, 0, 1);
        int a1 = (int)(alpha * (1 - f) * cov), a2 = (int)(alpha * f * cov);
        if (steep) {
            gfx_blend(g, yi, x, rgb, a1);
            gfx_blend(g, yi + 1, x, rgb, a2);
        } else {
            gfx_blend(g, x, yi, rgb, a1);
            gfx_blend(g, x, yi + 1, rgb, a2);
        }
    }
}

/* a capsule: each pixel by its distance to the segment */
void gfx_thick(gfx_t *g, float x0, float y0, float x1, float y1, float w, uint32_t rgb, int alpha)
{
    float h = w / 2, dx = x1 - x0, dy = y1 - y0, l2 = dx * dx + dy * dy;
    int xa = (int)floorf(fminf(x0, x1) - h - 1), xb = (int)ceilf(fmaxf(x0, x1) + h + 1);
    int ya = (int)floorf(fminf(y0, y1) - h - 1), yb = (int)ceilf(fmaxf(y0, y1) + h + 1);
    if (xa < 0) xa = 0;
    if (ya < 0) ya = 0;
    if (xb >= g->w) xb = g->w - 1;
    if (yb >= g->h) yb = g->h - 1;
    for (int y = ya; y <= yb; y++)
        for (int x = xa; x <= xb; x++) {
            float px = x + 0.5f - x0, py = y + 0.5f - y0;
            float t = l2 > 0 ? clampf((px * dx + py * dy) / l2, 0, 1) : 0;
            float d = hypotf(px - t * dx, py - t * dy), cov = clampf(h - d + 0.5f, 0, 1);
            if (cov > 0) gfx_blend(g, x, y, rgb, (int)(alpha * cov));
        }
}

static void ring_span(gfx_t *g, int y, float dy, float x0, float x1, float cx, float r, uint32_t rgb, int alpha)
{
    int xa = (int)floorf(x0) - 1, xb = (int)ceilf(x1) + 1;
    if (xa < 0) xa = 0;
    if (xb > g->w - 1) xb = g->w - 1;
    for (int x = xa; x <= xb; x++) {
        float cov = clampf(1 - fabsf(hypotf(x + 0.5f - cx, dy) - r), 0, 1);
        if (cov > 0) gfx_blend(g, x, y, rgb, (int)(alpha * cov));
    }
}

/* only the pixels near the circle, row by row: two spans, one across the top and bottom */
void gfx_ring(gfx_t *g, float cx, float cy, float r, uint32_t rgb, int alpha)
{
    int ya = (int)floorf(cy - r - 1), yb = (int)ceilf(cy + r + 1);
    if (ya < 0) ya = 0;
    if (yb > g->h - 1) yb = g->h - 1;
    for (int y = ya; y <= yb; y++) {
        float dy = y + 0.5f - cy, ro = (r + 1) * (r + 1) - dy * dy, ri = (r - 1) * (r - 1) - dy * dy;
        if (ro < 0) continue;
        float xo = sqrtf(ro), xi = ri > 0 ? sqrtf(ri) : 0;
        if (xi < 1) {
            ring_span(g, y, dy, cx - xo, cx + xo, cx, r, rgb, alpha);
        } else {
            ring_span(g, y, dy, cx - xo, cx - xi, cx, r, rgb, alpha);
            ring_span(g, y, dy, cx + xi, cx + xo, cx, r, rgb, alpha);
        }
    }
}

void gfx_dot(gfx_t *g, float cx, float cy, float r, uint32_t rgb, int alpha)
{
    int xa = (int)floorf(cx - r - 1), xb = (int)ceilf(cx + r + 1), ya = (int)floorf(cy - r - 1), yb = (int)ceilf(cy + r + 1);
    for (int y = ya; y <= yb; y++)
        for (int x = xa; x <= xb; x++) {
            float cov = clampf(r - hypotf(x + 0.5f - cx, y + 0.5f - cy) + 0.5f, 0, 1);
            if (cov > 0) gfx_blend(g, x, y, rgb, (int)(alpha * cov));
        }
}

/* the symbols, pointing up, in a 16 x 16 box centred on 0, 0 */
static const float JET[][2] = {                 /* swept wings, the tail */
    { 0, -7.5f }, { 1.1f, -5.5f }, { 1.1f, -2.2f }, { 7.2f, 1.4f }, { 7.2f, 2.8f }, { 1.1f, 1.0f },
    { 1.0f, 4.6f }, { 3.2f, 6.4f }, { 3.2f, 7.4f }, { 0, 6.6f }, { -3.2f, 7.4f }, { -3.2f, 6.4f },
    { -1.0f, 4.6f }, { -1.1f, 1.0f }, { -7.2f, 2.8f }, { -7.2f, 1.4f }, { -1.1f, -2.2f }, { -1.1f, -5.5f },
};
static const float LIGHT[][2] = {               /* straight high wing, a thin body */
    { 0, -6.0f }, { 0.8f, -5.0f }, { 0.8f, -2.6f }, { 6.6f, -2.6f }, { 6.6f, -0.6f }, { 0.7f, -0.6f },
    { 0.5f, 4.2f }, { 2.6f, 4.4f }, { 2.6f, 5.8f }, { -2.6f, 5.8f }, { -2.6f, 4.4f }, { -0.5f, 4.2f },
    { -0.7f, -0.6f }, { -6.6f, -0.6f }, { -6.6f, -2.6f }, { -0.8f, -2.6f }, { -0.8f, -5.0f },
};
#define N(p) ((int)(sizeof p / sizeof p[0]))

static int inside(const float (*p)[2], int n, float x, float y)
{
    int c = 0;
    for (int i = 0, j = n - 1; i < n; j = i++)
        if ((p[i][1] > y) != (p[j][1] > y) && x < (p[j][0] - p[i][0]) * (y - p[i][1]) / (p[j][1] - p[i][1]) + p[i][0]) c = !c;
    return c;
}

/* is x, y (the symbol pointing up) on the symbol */
static int on(int kind, float x, float y)
{
    switch (kind) {
    case GFX_LIGHT: return inside(LIGHT, N(LIGHT), x / 0.95f, y / 0.95f);
    case GFX_JET:   return inside(JET, N(JET), x / 0.86f, y / 0.86f);
    case GFX_HEAVY: return inside(JET, N(JET), x / 1.04f, y / 1.04f) || (fabsf(y + 0.4f) < 0.55f && fabsf(x) < 7.4f &&
                                                                        fabsf(x) > 6.4f);   /* the outer engines */
    default: {                                  /* rotor disc, cabin, tail boom and rotor */
        float r = hypotf(x, y + 1.0f);
        if (r > 5.0f && r < 6.2f) return 1;
        if ((x * x) / (1.9f * 1.9f) + ((y + 1.0f) * (y + 1.0f)) / (2.8f * 2.8f) <= 1) return 1;
        if (fabsf(x) < 0.55f && y > 0 && y < 7.0f) return 1;
        return fabsf(y - 6.4f) < 0.5f && fabsf(x) < 2.0f;
    }
    }
}

void gfx_plane_mask(uint64_t *mask, int kind, float deg)
{
    float s = sinf(deg * 3.14159265f / 180), c = cosf(deg * 3.14159265f / 180);
    for (int y = 0; y < GFX_MASK; y++) {
        uint64_t row = 0;
        for (int x = 0; x < GFX_MASK; x++) {
            /* the sample turned back by deg (screen y is down: clockwise is +deg) */
            float px = (x + 0.5f) / 4 - 8, py = (y + 0.5f) / 4 - 8;
            if (on(kind, px * c + py * s, -px * s + py * c)) row |= (uint64_t)1 << x;
        }
        mask[y] = row;
    }
}

static int bits4(uint64_t row, int x0)          /* samples x0 .. x0 + 3 of a row */
{
    if (x0 >= GFX_MASK || x0 <= -4) return 0;
    uint64_t w = x0 >= 0 ? row >> x0 : row << -x0;
    return __builtin_popcount((unsigned)(w & 15));
}

void gfx_plane_from(uint8_t *a8, int size, const uint64_t *mask, int qx, int qy)
{
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            int hits = 0;
            for (int sy = 4 * y - qy; sy < 4 * y - qy + 4; sy++)
                if (sy >= 0 && sy < GFX_MASK) hits += bits4(mask[sy], 4 * x - qx);
            a8[y * size + x] = (uint8_t)(hits * 255 / 16);
        }
}

void gfx_plane(uint8_t *a8, int kind, float deg)
{
    uint64_t mask[GFX_MASK];
    gfx_plane_mask(mask, kind, deg);
    gfx_plane_from(a8, GFX_SPRITE, mask, 0, 0);
}
