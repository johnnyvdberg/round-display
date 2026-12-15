/* radar_net.h — the radar's own Wi-Fi (the saved home network, station only) and its polls of a
 * public ADS-B feed: adsb.lol, or airplanes.live when that fails. One task on core 0 (LVGL draws
 * on core 1), its stack in PSRAM,
 * asks every RADAR_POLL_MS (or less often: see below) over one kept-alive HTTPS connection; nothing runs in the background
 * outside the radar, and nothing at all while the screen is off (radar_net_pause). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A public, free service: ask gently. Positions are dead-reckoned between answers (radar_model.h),
 * so 10 s looks as smooth as 3 s. A refusal (HTTP 429), a server error or no answer backs off,
 * doubling from RADAR_BACKOFF_MS to RADAR_BACKOFF_MAX_MS, or longer if the feed says so
 * (Retry-After). Never sooner than RADAR_POLL_MS after the last ask, a wake included. */
#define RADAR_POLL_MS        10000
#define RADAR_BACKOFF_MS     30000
#define RADAR_BACKOFF_MAX_MS (10 * 60000)
#define RADAR_BODY_MAX  (1536 * 1024)

typedef struct {
    /* a response, in the task (no lock held); now_ms when it arrived */
    /* an answer; first_ms: when its first byte came (esp_timer ms) */
    void (*body)(const char *json, size_t len, uint32_t first_ms, const char *source);
    void (*failed)(const char *why);                      /* a poll that didn't work */
    void (*wifi)(int state, const char *text);            /* RADAR_WAIT ... (radar_ui.h) */
} radar_net_cb_t;

/* Joins Wi-Fi at once (the last access point's channel first, if it is remembered); the first
 * ask waits for radar_net_area. Call it early: the join runs while the map is built. */
bool radar_net_start(const radar_net_cb_t *cb);   /* false: no network saved, or no memory */
void radar_net_area(double lat, double lon, float radius_nm);   /* what to ask for; the first one starts the asking */
void radar_net_pause(bool pause);                  /* screen off: Wi-Fi off, no polls */
/* for other fetches (radar_photo.c): Wi-Fi is up and the screen on, waiting up to wait_ms for it */
bool radar_net_online(uint32_t wait_ms);
