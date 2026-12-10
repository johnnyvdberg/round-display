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
