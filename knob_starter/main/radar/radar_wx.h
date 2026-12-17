/* radar_wx.h — the knob's rain radar: RainViewer's newest radar picture (rainviewer.com, free, no
 * key, credited on the scope) for the area the scope shows, as a grid radar_wxmap.c draws.
 *
 * One task of its own (low priority, core 0, stack in PSRAM), and only while the Weather layer is
 * on and the screen is: it asks which pictures there are every 5 minutes (a new one comes every
 * 10), then fetches the tiles the scope needs (1 to 9 PNGs of a few KB, over one kept-alive
 * connection), decodes them (stb_image) and hands the grid over. A zoom or a new centre fetches
 * only the tiles it hasn't got. Nothing at all while the layer is off: not even the memory. */
#pragma once
#include <stdbool.h>
#include "radar_wxmap.h"

/* in the task, no lock held: a new picture (the receiver takes a reference: wx_ref), or none
 * (g NULL) and why */
typedef void (*radar_wx_cb_t)(wx_grid_t *g, const char *why);

bool radar_wx_start(radar_wx_cb_t ready);    /* once, in radar mode */
/* what the scope shows now: centre, range centre to edge; on: the layer is on */
void radar_wx_want(bool on, double lat, double lon, float range_nm);
