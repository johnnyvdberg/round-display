/* radar_map.h — radar_map.bin (tools/make_radar_map.py): airports, runways, the centres the scope
 * can be put on (home first, then airports) and, for each centre, each zoom level's prebaked water.
 * The airports, runways and centres are copied out into PSRAM when the radar opens; the water is
 * unpacked straight from flash into the background when the zoom or the centre changes. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int32_t lat, lon;              /* microdegrees */
    int16_t elev_ft;
    uint16_t first_rwy;
    uint8_t n_rwy, kind;           /* RMAP_LARGE, RMAP_MEDIUM, RMAP_SMALL */
    char ident[4], iata[3], pad;   /* not 0-terminated when full */
    char name[24];
    uint8_t pad2[2];
} rmap_apt_t;

typedef struct {
    int32_t le_lat, le_lon, he_lat, he_lon;
    int16_t le_elev_ft;
    uint16_t length_ft;
    char le_id[4], he_id[4];
    uint8_t hard, width_m;
    uint16_t pad;
} rmap_rwy_t;

typedef struct {
    char ident[4];                 /* "HOME" for the first; not 0-terminated */
    int32_t lat, lon;              /* microdegrees: where its water was baked around */
    char name[20];                 /* 0-terminated unless full */
} rmap_centre_t;

enum { RMAP_LARGE, RMAP_MEDIUM, RMAP_SMALL };

typedef struct {
    const uint8_t *file;
    size_t size;
    int n_apt, n_rwy, n_zoom, size_px, per_double, radius_nm, n_centre;
    double lat, lon;               /* home, the first centre, as baked */
    float zoom_min_nm;
    rmap_apt_t *apt;               /* RADAR_CALLOC copies */
    rmap_rwy_t *rwy;
    rmap_centre_t *centre;
} rmap_t;

bool  rmap_load(rmap_t *m, const uint8_t *file, size_t size);   /* false: not a map, or no memory */
void  rmap_free(rmap_t *m);
float rmap_zoom_nm(const rmap_t *m, int zoom);   /* centre to edge of the screen */

/* the water around centre at zoom into dst (size_px x size_px, row by row): each pixel pal[index],
 * the picture moved by dx, dy pixels (a home away from where it was baked); what it doesn't cover
 * pal[0] */
bool  rmap_water(const rmap_t *m, int centre, int zoom, const uint16_t pal[16], uint16_t *dst, int dx, int dy);
