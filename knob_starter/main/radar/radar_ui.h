/* radar_ui.h — the radar's screens: loading, the scope (water, rings, runways, approaches and
 * paths in a background picture, the aircraft drawn over it), an aircraft's card and details, and
 * the radar's ring menu (a long press: Layers, Position, Settings, Exit), each of the first three
 * opening a ring of its own. Every call with the display lock held. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "radar_map.h"
#include "radar_model.h"
#include "radar_wxmap.h"

enum { RADAR_ROW_WIFI, RADAR_ROW_MAP, RADAR_ROW_TRAFFIC, RADAR_ROWS };
enum { RADAR_WAIT, RADAR_BUSY, RADAR_OK, RADAR_FAILED };

/* What the radar's Layers and Settings rings set; kept by the caller (radar_ui_prefs) */
#define RADAR_LIMITS 4            /* aircraft shown at most: 50, 100, 200, all */
typedef struct {
    uint8_t layers;               /* bit per layer: airports, approaches, paths, vectors, labels, weather */
    bool status;                  /* the status line: aircraft and the age of the last poll */
    bool fps;                     /* frames a second (radar_ui_fps) */
    bool zoom;                    /* the range, big, on a zoom */
    uint8_t limit;                /* 0..RADAR_LIMITS-1; past it the smallest and farthest go first */
    uint8_t motion;               /* aircraft moved 20, 30 or 60 times a second (0..RADAR_MOTIONS-1) */
    bool fine;                    /* at quarter pixels, their symbols in 5 degree steps (else whole
                                   * pixels, 10 degrees) */
} radar_prefs_t;
#define RADAR_MOTIONS 3

typedef struct {
    void (*exit)(void);           /* Exit in the ring menu */
    void (*zoomed)(float range_nm);   /* the zoom changed: the next poll can ask for that much */
    void (*centred)(int centre);      /* a new centre (rmap_t.centre): put the model on it */
    void (*prefs)(const radar_prefs_t *p);   /* a layer or setting changed: keep it */
    /* the aircraft selected (0: none): its photo, if it has one, to radar_ui_photo (may be NULL) */
    void (*photo)(uint32_t hex, const char *reg);
    /* a background is ready to be drawn: radar_ui_bg_work in a task of its own, then
     * radar_ui_bg_swap. NULL: drawn at once, under the lock (the host) */
    void (*bg)(void);
    /* what the scope shows (its centre, centre to edge), for the rain radar; on: the Weather
     * layer is (radar_ui_wx brings the picture). May be NULL */
    void (*wx)(bool on, double lat, double lon, float range_nm);
} radar_ui_cb_t;

void radar_ui_prefs(const radar_prefs_t *p);   /* before radar_ui_open: the kept ones */
bool radar_ui_fps_wanted(void);                /* Settings > FPS is on */
void radar_ui_fps(const char *text);

void radar_ui_loading(const radar_ui_cb_t *cb);   /* the cover's picture until radar_ui_open */
/* a status row (Wi-Fi, Map, Traffic); a failure before the first poll brings them up over the scope */
void radar_ui_row(int row, int state, const char *text);
/* the scope, once map and model are loaded (shown at once, waiting for the first poll);
 * the model is centred on map centre `centre` already, and home is at lat, lon */
bool radar_ui_open(const rmap_t *map, rm_t *model, int zoom, int centre, double lat, double lon);
void radar_ui_close(void);
bool radar_ui_knob(int delta);              /* zoom (not while a ring is open): moved */
void radar_ui_polled(bool ok, const char *why);                  /* after a poll went into the model */
/* the background (water, rings, runways, paths), drawn off the lock from a snapshot the UI took:
 * no lock held, draw the newest one into the back buffer (false: none waiting) ... */
bool radar_ui_bg_work(void);
/* ... then with the display lock held, show it (unless something newer was drawn since) */
void radar_ui_bg_swap(void);
/* the selected aircraft's photo, w x h RGB565 big-endian (radar_photo.h; copied), or none (px
 * NULL): for the card if hex is still the one selected */
void radar_ui_photo(uint32_t hex, const uint16_t *px, int w, int h, const char *credit);
/* the rain radar's picture for the Weather layer (the UI takes a reference and gives up the one
 * it had), or none (g NULL) and why it failed: the status line says it */
void radar_ui_wx(wx_grid_t *g, const char *why);
float radar_ui_range(void);
/* for the serial console: the state (screen, zoom, centre, what is open, the loading rows), or
 * the aircraft or airport names on the scope with where they are drawn; text into buf */
enum { RADAR_DESCRIBE_STATE, RADAR_DESCRIBE_AIRCRAFT, RADAR_DESCRIBE_AIRPORTS };
/* for the serial console, display lock held: a layer or setting as its ring would set it (and
 * saved, as there): airports, approaches, paths, vectors, labels, weather, status, fps, zoom,
 * fine "on" or "off"; motion 20, 30 or 60; limit 50, 100, 200 or 0 (all). NULL when done, else
 * what is wrong */
const char *radar_ui_set(const char *what, const char *value);
/* for the serial console, display lock held: the layers and settings, as radar_ui_set names them */
size_t radar_ui_settings_text(char *buf, size_t n);
size_t radar_ui_describe(char *buf, size_t n, int what);                                       /* NM, centre to edge */
int  radar_ui_zoom(void);
