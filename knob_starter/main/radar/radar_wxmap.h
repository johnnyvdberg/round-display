/* radar_wxmap.h — rain on the scope: RainViewer's radar picture (Web Mercator tiles, 256 px, tile
 * zoom 0 to 7 on its free plan) kept as one indexed grid of up to 3 x 3 tiles, and drawn into the
 * radar's background in the scope's own projection (azimuthal equidistant, radar_geo.h).
 *
 * No network here: radar_wx.c (the knob) and the web preview fetch and decode the tiles and hand
 * them in as RGBA. A grid is filled once, then only read, by the UI and the background task (on
 * the knob from another core): whoever draws from it holds a reference, and the fetcher fills
 * only a grid nobody holds. */
#pragma once
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include "radar_geo.h"
#include "radar_gfx.h"

#define WX_TILE   256
#define WX_ZMAX   7               /* RainViewer's free plan: tiles up to zoom 7 (~0.4 NM a pixel here) */
#define WX_SIDE   3               /* tiles a side, at most: the scope's diameter is under 2 tiles */
#define WX_W      (WX_SIDE * WX_TILE)
#define WX_COLORS 256             /* index 0: no rain */

typedef struct {
    atomic_int refs;              /* holders (wx_ref, wx_unref): filled only at 0 */
    uint32_t time;                /* the radar picture's time, Unix s; 0: empty */
    int z, tx0, ty0, nx, ny;      /* tile zoom, the top left tile, tiles across and down */
    bool have[WX_SIDE * WX_SIDE]; /* tile (i, j) at [j * WX_SIDE + i] is in */
    int n_pal;
    uint32_t rgba[WX_COLORS];     /* the colours as the tiles had them, 0xAABBGGRR */
    uint32_t pre[WX_COLORS];      /* premultiplied, for drawing, same layout */
    uint8_t px[WX_W * WX_W];      /* indices, WX_W a row */
} wx_grid_t;

/* the tile zoom whose pixel is nearest the scope's at range_nm (centre to edge), around lat */
int  wx_zoom(float range_nm, double lat);
/* the tiles of zoom z that the scope shows, centred at lat, lon out to range_nm: at most
 * WX_SIDE a side (the middle ones, past that) */
void wx_span(double lat, double lon, float range_nm, int z, int *tx0, int *ty0, int *nx, int *ny);
/* g holds the picture of `time` at zoom z for every one of these tiles */
bool wx_covers(const wx_grid_t *g, uint32_t time, int z, int tx0, int ty0, int nx, int ny);
/* has g tile tx, ty of `time` at zoom z */
bool wx_has(const wx_grid_t *g, uint32_t time, int z, int tx, int ty);

/* empty g for these tiles: no rain until wx_put or wx_copy */
void wx_begin(wx_grid_t *g, uint32_t time, int z, int tx0, int ty0, int nx, int ny);
/* tile tx, ty as RGBA (WX_TILE x WX_TILE, 4 bytes a pixel), its colours indexed (past
 * WX_COLORS of them, the nearest); false if it isn't one of g's */
bool wx_put(wx_grid_t *g, int tx, int ty, const uint8_t *rgba, int w, int h);
/* tile tx, ty from another grid of the same picture and zoom (wx_has): no fetch */
bool wx_copy(wx_grid_t *g, const wx_grid_t *from, int tx, int ty);

/* draw g into the background, the scope centred on c at ppn px a NM, the rain at opacity
 * (0-255); inside the round screen only. Smooth (bilinear) where a grid pixel is bigger than
 * the screen's */
void wx_draw(gfx_t *dst, const wx_grid_t *g, const geo_home_t *c, float ppn, int opacity);

static inline wx_grid_t *wx_ref(wx_grid_t *g)
{
    if (g) atomic_fetch_add(&g->refs, 1);
    return g;
}
static inline void wx_unref(wx_grid_t *g)
{
    if (g) atomic_fetch_sub(&g->refs, 1);
}
