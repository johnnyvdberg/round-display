/* radar_sim.h — the radar in the web preview, with simulated traffic (radar_sim.c) */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool   radar_sim_start(uint32_t now_ms, const uint8_t *map, size_t size);   /* the loading screen, then the scope */
void   radar_sim_frame(uint32_t now_ms);                                    /* Wi-Fi, then a poll every 3 s */
bool   radar_sim_knob(int delta);                                           /* moved */
bool   radar_sim_exit(void);                                                /* Exit was picked */
size_t radar_sim_describe(char *buf, size_t n, int what);
