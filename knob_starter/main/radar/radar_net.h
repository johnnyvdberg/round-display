/* radar_net.h — the radar's own Wi-Fi (the saved home network, station only) and its polls of a
 * public ADS-B feed: airplanes.live, or adsb.lol when that fails. One task, its stack in PSRAM,
 * asks every RADAR_POLL_MS over one kept-alive HTTPS connection; nothing runs in the background
 * outside the radar, and nothing at all while the screen is off (radar_net_pause). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RADAR_POLL_MS   3000      /* airplanes.live asks for at most one a second */
#define RADAR_BODY_MAX  (1536 * 1024)

typedef struct {
    /* a response, in the task (no lock held); now_ms when it arrived */
    void (*body)(const char *json, size_t len, uint32_t now_ms, const char *source);
    void (*failed)(const char *why);                      /* a poll that didn't work */
    void (*wifi)(int state, const char *text);            /* RADAR_WAIT ... (radar_ui.h) */
} radar_net_cb_t;

bool radar_net_start(const radar_net_cb_t *cb);   /* false: no network saved, or no memory */
void radar_net_area(double lat, double lon, float radius_nm);   /* what to ask for */
void radar_net_pause(bool pause);                  /* screen off: Wi-Fi off, no polls */
