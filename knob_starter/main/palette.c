#include "palette.h"
#include <string.h>
#include "radar/radar_mem.h"

const palette_t palette_all[PALETTES] = {
    /* the complement of the red: teal */
    { "Teal",   0x5FD4CC, 0x04110F, 0x00FFE6, 0xFF7A5C, 0xF5F1EC, 0x9C978F, 0x5C5853, 0x1F1D1B, 0x262422,
      0x151413, 0x1C1B19, 0x0B1A1E, 0x3A5456, 0x2E2C29, 0x8F8A83, 0x5A5650 },
    /* next to the red, like a dashboard: amber, and red for heat and limits */
    { "Brass",  0xF2B54A, 0x1A1102, 0xFFC94A, 0xFF4B3A, 0xF6F0E6, 0xA39A8A, 0x5E574C, 0x201D18, 0x28241D,
      0x16140F, 0x1F1C17, 0x17130B, 0x5A4D32, 0x2F2B24, 0x958D7E, 0x5C564B },
    /* the red's neighbour, orange, and amber for limits */
    { "Ember",  0xFF6A3D, 0x1A0602, 0xFF8A50, 0xFFC247, 0xF7EFE8, 0xA39087, 0x5E514B, 0x221B18, 0x2A201C,
      0x17120F, 0x201916, 0x1A0F0B, 0x5C3A2E, 0x302824, 0x968880, 0x5C524D },
    /* the housing's own red, and yellow for limits */
    { "Signal", 0xFF3B30, 0xFFFFFF, 0xFF5A4F, 0xFFD23F, 0xF4F4F2, 0x9A9A98, 0x5A5A58, 0x1E1E1E, 0x242424,
      0x141414, 0x1C1C1C, 0x1A0B0B, 0x5A2C2A, 0x2C2C2C, 0x8E8E8C, 0x585856 },
    /* white: the red of the housing the only colour, and red for limits */
    { "Ice",    0xE9F1F2, 0x0D1314, 0xFFFFFF, 0xFF5A4A, 0xF5F1EC, 0x8E9899, 0x545C5D, 0x1C1F20, 0x222627,
      0x131516, 0x1A1D1E, 0x0F1517, 0x46535A, 0x2A2D2E, 0x8C9496, 0x565C5E },
};

static int s_pal;
extern const uint8_t radar_cover_roles[];
#define COVER_S 360

static lv_image_dsc_t s_cover;
static uint16_t *s_cover_px;
static int s_cover_pal = -1;


void palette_set(int i)
{
    i = i >= 0 && i < PALETTES ? i : 0;
    if (i == s_pal) return;
    s_pal = i;
    if (s_cover_px) palette_radar_cover();   /* again, in the new colours, if it was made */
}

int palette_index(void) { return s_pal; }
const palette_t *pal(void) { return &palette_all[s_pal]; }

uint32_t pal_mix(uint32_t a, uint32_t b, int a_255)
{
    uint32_t out = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        int x = (a >> sh) & 0xFF, y = (b >> sh) & 0xFF;
        out |= (uint32_t)((x * a_255 + y * (255 - a_255) + 127) / 255) << sh;
    }
    return out;
}

/* ---------------------------------------------------------- the radar's cover ----
 * images/radar_cover.c holds a role per pixel (tools/make_radar_cover.py): the water as the map
 * keeps it (cover 0-3 * 4 + coast 0-3), and over it a ring, an airport or home, a third, two
 * thirds or all of it: role = water * 10 + over, over 0 = nothing, else 1 + kind * 3 + level - 1. */
static uint16_t rgb565s(uint32_t c)
{
    uint16_t v = (uint16_t)(((c >> 19) & 0x1F) << 11 | ((c >> 10) & 0x3F) << 5 | ((c >> 3) & 0x1F));
    return (uint16_t)(v >> 8 | v << 8);
}

const lv_image_dsc_t *palette_radar_cover(void)
{
    if (!s_cover_px) {
        if (s_cover_pal == -2) return NULL;  /* no memory last time: not again */
        s_cover_px = RADAR_CALLOC(COVER_S * COVER_S, sizeof *s_cover_px);
        if (!s_cover_px) { s_cover_pal = -2; return NULL; }
        s_cover_pal = -1;
    }
    if (s_cover_pal == s_pal) return &s_cover;
    const palette_t *p = pal();
    uint16_t lut[160];
    uint32_t over[3] = { p->ring, p->rwy, p->accent };
    for (int r = 0; r < 160; r++) {
        int w = r / 10, o = r % 10;
        uint32_t c = pal_mix(p->coast, pal_mix(p->water, 0x000000, (w / 4) * 255 / 3), (w % 4) * 255 / 3);
        if (o) c = pal_mix(over[(o - 1) / 3], c, ((o - 1) % 3 + 1) * 255 / 3);
        lut[r] = rgb565s(c);
    }
    for (int i = 0; i < COVER_S * COVER_S; i++) {
        uint8_t r = radar_cover_roles[i];
        s_cover_px[i] = lut[r < 160 ? r : 0];
    }
    s_cover = (lv_image_dsc_t){
        .header.magic = LV_IMAGE_HEADER_MAGIC,
        .header.cf = LV_COLOR_FORMAT_RGB565_SWAPPED,
        .header.w = COVER_S,
        .header.h = COVER_S,
        .header.stride = COVER_S * 2,
        .data_size = COVER_S * COVER_S * 2,
        .data = (const uint8_t *)s_cover_px,
    };
    s_cover_pal = s_pal;
    return &s_cover;
}

void palette_radar_cover_free(void)
{
    RADAR_FREE(s_cover_px);
    s_cover_px = NULL;
    s_cover_pal = -1;
}
