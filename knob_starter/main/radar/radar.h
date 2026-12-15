/* radar.h — the radar, an app of its own: the Radar menu item restarts the knob into it, and
 * Exit restarts it back. In between the knob runs only the radar: no Bluetooth link, no Home
 * Assistant screens; Wi-Fi joins the saved network and polls a public ADS-B feed (radar_net.h).
 * Its map, model and screens are allocated in PSRAM when it starts, and nothing of it exists in
 * the knob's normal mode. A crash in the radar boots back into normal mode. */
#pragma once
#include <stdbool.h>
#include <stddef.h>

bool radar_boot_requested(void);   /* at boot: the radar was asked for (asks once) */
void radar_request(void);          /* restart into the radar */
void radar_loading(void);          /* in radar mode, first: the map's picture, so the backlight can
                                      come on with it while radar_start() loads the rest */
void radar_start(void);            /* in radar mode, after display_start(); no lock held */
bool radar_knob(int delta);        /* zoom; false at the end of the range */
/* Settings > FPS in the radar's ring: wanted, and the text (display lock held) */
bool radar_fps_wanted(void);
void radar_fps(const char *text);
/* the fps text's radar line: backgrounds drawn on core 0 per second, their average and worst
 * time since the last call (once a second, from main.c) */
void radar_perf_text(char *buf, size_t n);
void radar_sleep(void);            /* the screen went off: no Wi-Fi, no polls */
void radar_wake(void);             /* back on: the scope as it was, polls again */
bool radar_active(void);
bool radar_came_back(void);        /* at boot: the radar's Exit restarted the knob (after radar_boot_requested) */
const char *radar_console(int argc, char **argv);   /* the console's radar command: NULL or an error */
