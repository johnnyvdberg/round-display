/* radar_web.h — the radar in the web preview, fed with real ADS-B answers by the page or with
 * made-up traffic (radar_web.c) */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool   radar_web_start(const uint8_t *map, size_t size, bool simulated, uint32_t now_ms);   /* loading, then the scope */
void   radar_web_frame(uint32_t now_ms);                       /* simulated: an answer every 3 s */
void   radar_web_area(double *lat, double *lon, int *radius_nm);   /* what to ask the feed for */
bool   radar_web_body(const char *json, size_t len, uint32_t now_ms, const char *source);   /* an answer */
void   radar_web_failed(const char *why);                      /* a poll that didn't work */
bool   radar_web_knob(int delta);                              /* moved */
bool   radar_web_exit(void);                                   /* Exit was picked */
size_t radar_web_describe(char *buf, size_t n, int what);
/* the rain radar, fetched by the page: the tiles to fetch for the picture of `time` (false: none,
 * or the layer is off; out: zoom, the top left tile, across, down), then a grid to fill
 * (RGBA staging for one tile, NULL: none free yet), tiles copied from the last one or put from
 * the staging, and done: handed over, or why not */
bool     radar_web_wx_need(uint32_t time, int32_t *out);
uint8_t *radar_web_wx_begin(uint32_t time, int z, int tx0, int ty0, int nx, int ny);
bool     radar_web_wx_copy(int tx, int ty);
bool     radar_web_wx_put(int tx, int ty);
void     radar_web_wx_done(const char *why);
