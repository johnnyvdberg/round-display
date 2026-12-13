/* palette.h — the screen's colours, one palette of a few, chosen in Settings > Display.
 *
 * The housing is bright red, so every palette keeps the screen black with warm whites and greys,
 * and differs in its one accent, the colour of trouble and limits (limit), and the radar's water.
 * ui.c and the radar read the colours when they build a screen, so a new palette shows once
 * they are built again: the knob restarts to apply it (palette_set before ui_create).
 * The Radar cover's picture is kept as colour roles and coloured for the palette here. */
#pragma once
#include <stdint.h>
#include "lvgl.h"

typedef struct {
    const char *name;
    uint32_t accent;       /* lit stripes, the chosen item, values that are on */
    uint32_t on_acc;       /* text on the accent */
    uint32_t intense;      /* the accent at full saturation */
    uint32_t limit;        /* heating, an end-stop, trouble */
    uint32_t text, muted, faint;
    uint32_t line;         /* dividers */
    uint32_t off;          /* unlit stripes */
    uint32_t seg;          /* menu segments */
    uint32_t button;
    uint32_t water, coast; /* the radar's map (land is black) */
    uint32_t ring;         /* the radar's range rings and compass */
    uint32_t rwy, rwy_soft;   /* runways, airports */
} palette_t;

#define PALETTES 5
extern const palette_t palette_all[PALETTES];

void palette_set(int i);                 /* out of range: the first */
int  palette_index(void);
const palette_t *pal(void);
uint32_t pal_mix(uint32_t a, uint32_t b, int a_255);   /* a over b, a_255 of a */

/* The Radar cover's picture in this palette: 360 x 360, made on first use and again after a
 * palette_set. NULL without the memory for it. */
const lv_image_dsc_t *palette_radar_cover(void);
void palette_radar_cover_free(void);     /* once nothing shows it (the radar, after opening) */
