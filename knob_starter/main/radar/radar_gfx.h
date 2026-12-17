/* radar_gfx.h — the little the radar draws itself, into its background (RGB565 with the bytes
 * swapped, as the panel takes it): antialiased hairlines, thick lines, rings and dots, all
 * blended. Faster than LVGL's general drawing for a few thousand short path segments, and
 * testable on the host. Colours are 0xRRGGBB. */
#pragma once
#include <stdint.h>

typedef struct { uint16_t *px; int w, h; } gfx_t;

uint16_t gfx_565s(uint32_t rgb);                          /* swapped RGB565 */
uint32_t gfx_mix(uint32_t a, uint32_t b, int k);          /* a * (255 - k) + b * k */
void gfx_blend(gfx_t *g, int x, int y, uint32_t rgb, int alpha);
void gfx_line(gfx_t *g, float x0, float y0, float x1, float y1, uint32_t rgb, int alpha);   /* 1 px */
void gfx_thick(gfx_t *g, float x0, float y0, float x1, float y1, float w, uint32_t rgb, int alpha);   /* round ends */
void gfx_ring(gfx_t *g, float cx, float cy, float r, uint32_t rgb, int alpha);  /* 1 px */
void gfx_dot(gfx_t *g, float cx, float cy, float r, uint32_t rgb, int alpha);

/* the symbol of an aircraft of kind (GFX_HEAVY ...) pointing at deg (0 north), GFX_SPRITE x
 * GFX_SPRITE coverage (A8) */
#define GFX_SPRITE 16
enum {
    GFX_LIGHT,      /* a single-engined light aircraft, an ultralight */
    GFX_JET,        /* a narrowbody airliner: A320, 737, E190 */
    GFX_HEAVY,      /* a widebody twin (or trijet): 777, 787, A330, A350 */
    GFX_HELI,
    GFX_TWIN,       /* a light twin: King Air, Seneca, DA42 */
    GFX_TPROP,      /* a turboprop airliner: ATR, Dash 8, Saab 340 */
    GFX_BIZJET,     /* a business jet: Citation, Learjet, Gulfstream */
    GFX_REAR,       /* a jet with its engines by the tail: CRJ, ERJ 145, MD-80, Fokker 100 */
    GFX_QUAD,       /* four engines: 747, A380, A340, C-130, A400M */
    GFX_FIGHTER,    /* a fast jet: F-16, F-35, Typhoon, Hawk */
    GFX_GLIDER,
    GFX_BALLOON,
    GFX_DRONE,
    GFX_GROUND,     /* a vehicle on the airport */
    GFX_KINDS
};
void gfx_plane(uint8_t *a8, int kind, float deg);
/* the same symbol sampled 4 x 4 a pixel, a bit a sample: GFX_MASK rows of GFX_MASK bits (bit x
 * of row y), its centre between samples 31 and 32 */
#define GFX_MASK (GFX_SPRITE * 4)
void gfx_plane_mask(uint64_t *mask, int kind, float deg);
/* a size x size sprite (A8) from a mask, moved right by qx and down by qy quarter pixels (0-3):
 * aircraft between whole pixels. At size GFX_SPRITE and 0, 0 it is gfx_plane's */
void gfx_plane_from(uint8_t *a8, int size, const uint64_t *mask, int qx, int qy);
