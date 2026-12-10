/* radar_map.c — reads radar_map.bin: see radar_map.h and tools/make_radar_map.py */
#include "radar_map.h"
#include <math.h>
#include <string.h>
#include "radar_mem.h"

_Static_assert(sizeof(rmap_apt_t) == 48, "airport record");
_Static_assert(sizeof(rmap_rwy_t) == 32, "runway record");

#define HEADER 32

/* the file is embedded with no promise of alignment: read it byte by byte */
static uint32_t u32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

bool rmap_load(rmap_t *m, const uint8_t *f, size_t size)
{
    memset(m, 0, sizeof *m);
    if (size < HEADER || memcmp(f, "RMAP", 4) || u16(f + 4) != 2) return false;
    m->file = f;
    m->size = size;
    m->n_apt = u16(f + 6);
    m->n_rwy = u16(f + 8);
    m->n_zoom = u16(f + 10);
    m->size_px = u16(f + 12);
    m->per_double = u16(f + 14);
    m->lat = (int32_t)u32(f + 16) / 1e6;
    m->lon = (int32_t)u32(f + 20) / 1e6;
    m->radius_nm = u16(f + 24);
    m->zoom_min_nm = u16(f + 26) / 10.0f;
    size_t apt = HEADER, rwy = apt + 48u * m->n_apt, zoom = rwy + 32u * m->n_rwy;
    if (m->n_zoom < 1 || m->per_double < 1 || m->size_px < 1 || zoom + 4u * (m->n_zoom + 1) > size ||
        u32(f + zoom + 4u * m->n_zoom) > size)
        return false;
    m->apt = RADAR_CALLOC(m->n_apt ? m->n_apt : 1, sizeof *m->apt);
    m->rwy = RADAR_CALLOC(m->n_rwy ? m->n_rwy : 1, sizeof *m->rwy);
    if (!m->apt || !m->rwy) {
        rmap_free(m);
        return false;
    }
    memcpy(m->apt, f + apt, 48u * m->n_apt);       /* little-endian like the file */
    memcpy(m->rwy, f + rwy, 32u * m->n_rwy);
    for (int i = 0; i < m->n_apt; i++)
        if (m->apt[i].first_rwy + m->apt[i].n_rwy > m->n_rwy) m->apt[i].n_rwy = 0;
    return true;
}

void rmap_free(rmap_t *m)
{
    RADAR_FREE(m->apt);
    RADAR_FREE(m->rwy);
    memset(m, 0, sizeof *m);
}

float rmap_zoom_nm(const rmap_t *m, int zoom)
{
    return m->zoom_min_nm * powf(2.0f, (float)zoom / (float)m->per_double);
}

static void fill(uint16_t *p, uint16_t v, int n)
{
    while (n-- > 0) *p++ = v;
}

bool rmap_water(const rmap_t *m, int zoom, const uint16_t pal[16], uint16_t *dst, int dx, int dy)
{
    if (zoom < 0 || zoom >= m->n_zoom) return false;
    const int s = m->size_px, total = s * s;
    const size_t tab = HEADER + 48u * m->n_apt + 32u * m->n_rwy;
    const uint8_t *p = m->file + u32(m->file + tab + 4u * zoom), *end = m->file + u32(m->file + tab + 4u * (zoom + 1));
    if (p > end || end > m->file + m->size) return false;
    const bool moved = dx || dy;
    if (moved) fill(dst, pal[0], total);
    int i = 0;
    while (p < end && i < total) {
        int v = *p >> 4, n = (*p & 15) + 1;
        p++;
        if (n == 16) {
            if (p >= end) break;
            n = 16 + *p++;
        }
        if (n > total - i) n = total - i;
        if (!moved) {
            fill(dst + i, pal[v], n);
            i += n;
            continue;
        }
        while (n > 0) {                      /* by rows, cut to the screen */
            int y = i / s, x = i % s, k = s - x < n ? s - x : n;
            int ty = y + dy, x0 = x + dx, x1 = x0 + k;
            if (x0 < 0) x0 = 0;
            if (x1 > s) x1 = s;
            if (ty >= 0 && ty < s && x1 > x0) fill(dst + ty * s + x0, pal[v], x1 - x0);
            i += k;
            n -= k;
        }
    }
    if (i < total && !moved) fill(dst + i, pal[0], total - i);
    return true;
}
