/* radar_photo.h — a photo of the selected aircraft for its card: planespotters.net's thumbnail (by
 * the aircraft's ICAO address, else its registration), fetched only when an aircraft is tapped.
 *
 * Nothing of it runs in the UI's task. One task of its own (lowest priority, on the core LVGL
 * doesn't use, stack in PSRAM) asks, downloads, decodes (the thumbnails are progressive JPEGs:
 * stb_image), shrinks the picture to the card's size and keeps it on the SD card as ready RGB565,
 * so a photo seen before comes back as one small file read, with no network and no decoding. A
 * few recent ones stay in PSRAM too (all of them without a card). Then `ready` gets it, and takes
 * the display lock only for a copy. Aircraft without a photo are remembered until the radar exits.
 *
 * Planespotters asks for the photographer's name next to the photo: `credit`. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define PHOTO_W  100              /* the card's picture, at most: a thumbnail (200 x 133) halved */
#define PHOTO_H   67
#define PHOTO_CREDIT 40           /* bytes, the 0 included */

/* in the photo task, no lock held: hex's picture, w x h RGB565 (big-endian, as the panel), or
 * none (px NULL, w = h = 0): it has none, or it couldn't be had */
typedef void (*radar_photo_cb_t)(uint32_t hex, const uint16_t *px, int w, int h, const char *credit);

bool radar_photo_start(radar_photo_cb_t ready);   /* once, in radar mode */
/* the aircraft now selected (0: none): the newest wins, the one before is given up */
void radar_photo_want(uint32_t hex, const char *reg);
