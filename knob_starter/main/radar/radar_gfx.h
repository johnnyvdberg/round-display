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
enum { GFX_LIGHT, GFX_JET, GFX_HEAVY, GFX_HELI, GFX_KINDS };
void gfx_plane(uint8_t *a8, int kind, float deg);
