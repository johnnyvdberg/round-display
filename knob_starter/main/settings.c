#include "settings.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "board_config.h"
#include "flash_safe.h"
#include "palette.h"

static settings_t s_set = { .name = "Knob", .haptics = true, .rooms = true, .sleep_s = BOARD_DISPLAY_SLEEP_S,
                           .brightness = (BOARD_BACKLIGHT_DUTY * 100 / 255 + 2) / 5 * 5, .rotation = BOARD_LCD_ROTATION,
                           .radar_layers = 0x33, .radar_flags = RADAR_SHOW_STATUS | RADAR_SHOW_ZOOM, .radar_limit = 3,
                           .radar_motion = 2 | RADAR_MOTION_FINE };
static uint32_t s_changes;
static SemaphoreHandle_t s_mux;

void settings_load(void)
{
    s_mux = xSemaphoreCreateMutex();
    feel_defaults(s_set.feel);
    nvs_handle_t h;
    if (nvs_open("knob", NVS_READONLY, &h) != ESP_OK) return;
    size_t n = sizeof s_set.name;
    char name[sizeof s_set.name];
    if (nvs_get_str(h, "name", name, &n) == ESP_OK && name[0]) strcpy(s_set.name, name);
    uint8_t u8;
    uint16_t u16;
    if (nvs_get_u8(h, "haptics", &u8) == ESP_OK) s_set.haptics = u8;
    if (nvs_get_u8(h, "rooms", &u8) == ESP_OK) s_set.rooms = u8;
    if (nvs_get_u8(h, "wake_home", &u8) == ESP_OK) s_set.wake_home = u8;
    if (nvs_get_u16(h, "sleep_s", &u16) == ESP_OK) s_set.sleep_s = u16;
    if (nvs_get_u8(h, "onboarded", &u8) == ESP_OK) s_set.onboarded = u8;
    if (nvs_get_u8(h, "deep_h", &u8) == ESP_OK) s_set.deep_h = u8;
    int32_t a, b;
    if (nvs_get_u8(h, "home_set", &u8) == ESP_OK && nvs_get_i32(h, "home_lat", &a) == ESP_OK &&
        nvs_get_i32(h, "home_lon", &b) == ESP_OK) {
        s_set.home_set = u8;
        s_set.home_lat = a;
        s_set.home_lon = b;
    }
    if (nvs_get_i32(h, "ha_lat", &a) == ESP_OK && nvs_get_i32(h, "ha_lon", &b) == ESP_OK) {
        s_set.ha_home = true;
        s_set.ha_lat = a;
        s_set.ha_lon = b;
    }
    n = sizeof s_set.radar_centre;
    if (nvs_get_str(h, "rad_ctr", s_set.radar_centre, &n) != ESP_OK) s_set.radar_centre[0] = 0;
    if (nvs_get_u8(h, "bright", &u8) == ESP_OK && u8 >= BRIGHTNESS_MIN && u8 <= 100) s_set.brightness = u8;
    if (nvs_get_u8(h, "rotation", &u8) == ESP_OK && u8 < 4) s_set.rotation = u8;
    if (nvs_get_u8(h, "rad_lay", &u8) == ESP_OK) s_set.radar_layers = u8;
    if (nvs_get_u8(h, "rad_flg", &u8) == ESP_OK) s_set.radar_flags = u8;
    if (nvs_get_u8(h, "rad_lim", &u8) == ESP_OK && u8 < 4) s_set.radar_limit = u8;
    if (nvs_get_u8(h, "rad_mot", &u8) == ESP_OK && (u8 & RADAR_MOTION_RATE) < 3) s_set.radar_motion = u8;
    if (nvs_get_u8(h, "palette", &u8) == ESP_OK && u8 < PALETTES) s_set.palette = u8;
    if (nvs_get_u8(h, "demo", &u8) == ESP_OK) s_set.demo = u8;
    for (int i = 0; i < FEEL_N; i++)
        if (nvs_get_u16(h, feel_params[i].key, &u16) == ESP_OK) s_set.feel[i] = (uint16_t)feel_clamp(i, u16);
    nvs_close(h);
}

settings_t settings_get(void)
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    settings_t s = s_set;
    xSemaphoreGive(s_mux);
    return s;
}

typedef struct { const settings_t *in; bool ok; } put_job_t;

static void put_job(void *arg)                 /* touches flash: via flash_safe_run() */
{
    put_job_t *j = arg;
    settings_t s = *j->in;
    s.name[sizeof s.name - 1] = 0;
    if (s.brightness < BRIGHTNESS_MIN) s.brightness = BRIGHTNESS_MIN;
    if (s.brightness > 100) s.brightness = 100;
    s.rotation &= 3;
    if (!s.name[0]) strcpy(s.name, "Knob");
    for (int i = 0; i < FEEL_N; i++) s.feel[i] = (uint16_t)feel_clamp(i, s.feel[i]);
    xSemaphoreTake(s_mux, portMAX_DELAY);
    if (strcmp(s.name, s_set.name)) s_changes |= SET_CHG_NAME;
    if (s.haptics != s_set.haptics) s_changes |= SET_CHG_HAPTICS;
    if (s.sleep_s != s_set.sleep_s) s_changes |= SET_CHG_SLEEP;
    if (s.deep_h != s_set.deep_h) s_changes |= SET_CHG_DEEP;
    if (s.brightness != s_set.brightness || s.rotation != s_set.rotation) s_changes |= SET_CHG_DISPLAY;
    if (memcmp(s.feel, s_set.feel, sizeof s.feel)) s_changes |= SET_CHG_FEEL;
    s_set = s;
    nvs_handle_t h;
    esp_err_t e = nvs_open("knob", NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_str(h, "name", s.name);
        if (e == ESP_OK) e = nvs_set_u8(h, "haptics", s.haptics);
        if (e == ESP_OK) e = nvs_set_u8(h, "rooms", s.rooms);
        if (e == ESP_OK) e = nvs_set_u8(h, "wake_home", s.wake_home);
        if (e == ESP_OK) e = nvs_set_u16(h, "sleep_s", s.sleep_s);
        if (e == ESP_OK) e = nvs_set_u8(h, "onboarded", s.onboarded);
        if (e == ESP_OK) e = nvs_set_u8(h, "deep_h", s.deep_h);
        if (e == ESP_OK) e = nvs_set_u8(h, "home_set", s.home_set);
        if (e == ESP_OK) e = nvs_set_i32(h, "home_lat", s.home_lat);
        if (e == ESP_OK) e = nvs_set_i32(h, "home_lon", s.home_lon);
        s.radar_centre[sizeof s.radar_centre - 1] = 0;
        if (e == ESP_OK) e = nvs_set_str(h, "rad_ctr", s.radar_centre);
        if (e == ESP_OK && s.ha_home) e = nvs_set_i32(h, "ha_lat", s.ha_lat);
        if (e == ESP_OK && s.ha_home) e = nvs_set_i32(h, "ha_lon", s.ha_lon);
        if (e == ESP_OK) e = nvs_set_u8(h, "bright", s.brightness);
        if (e == ESP_OK) e = nvs_set_u8(h, "rotation", s.rotation);
        if (e == ESP_OK) e = nvs_set_u8(h, "rad_lay", s.radar_layers);
        if (e == ESP_OK) e = nvs_set_u8(h, "rad_flg", s.radar_flags);
        if (e == ESP_OK) e = nvs_set_u8(h, "rad_lim", s.radar_limit);
        if (e == ESP_OK) e = nvs_set_u8(h, "rad_mot", s.radar_motion);
        if (e == ESP_OK) e = nvs_set_u8(h, "palette", s.palette);
        if (e == ESP_OK) e = nvs_set_u8(h, "demo", s.demo);
        for (int i = 0; i < FEEL_N && e == ESP_OK; i++) e = nvs_set_u16(h, feel_params[i].key, s.feel[i]);
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    xSemaphoreGive(s_mux);
    j->ok = e == ESP_OK;
}

bool settings_put(const settings_t *in)
{
    put_job_t j = { .in = in, .ok = false };
    return flash_safe_run(put_job, &j) && j.ok;
}

void settings_request(uint32_t req)
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_changes |= req;
    xSemaphoreGive(s_mux);
}

uint32_t settings_take_changes(void)
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    uint32_t c = s_changes;
    s_changes = 0;
    xSemaphoreGive(s_mux);
    return c;
}

void settings_ha_home(double lat, double lon)
{
    settings_t s = settings_get();
    int32_t a = (int32_t)lround(lat * 1e6), b = (int32_t)lround(lon * 1e6);
    if (s.ha_home && labs((long)(a - s.ha_lat)) < 100 && labs((long)(b - s.ha_lon)) < 150) return;   /* every sync sends it */
    s.ha_home = true;
    s.ha_lat = a;
    s.ha_lon = b;
    settings_put(&s);
}

bool settings_radar_home(double *lat, double *lon)
{
    settings_t s = settings_get();
    if (!s.home_set && !s.ha_home) return false;
    *lat = (s.home_set ? s.home_lat : s.ha_lat) / 1e6;
    *lon = (s.home_set ? s.home_lon : s.ha_lon) / 1e6;
    return true;
}

void settings_radar_prefs(uint8_t layers, uint8_t flags, uint8_t limit, uint8_t motion)
{
    settings_t s = settings_get();
    if (s.radar_layers == layers && s.radar_flags == flags && s.radar_limit == limit && s.radar_motion == motion) return;
    s.radar_motion = motion;
    s.radar_layers = layers;
    s.radar_flags = flags;
    s.radar_limit = limit;
    settings_put(&s);
}

void settings_radar_centre(const char *ident)
{
    settings_t s = settings_get();
    if (!strncmp(s.radar_centre, ident, sizeof s.radar_centre - 1)) return;
    snprintf(s.radar_centre, sizeof s.radar_centre, "%s", ident);
    settings_put(&s);
}

/* ------------------------------------------------------------ device list ---- */
typedef struct { const char *buf; size_t n; bool ok; } list_job_t;

static void list_job(void *arg)              /* touches flash: via flash_safe_run() */
{
    list_job_t *j = arg;
    nvs_handle_t h;
    esp_err_t e = nvs_open("list", NVS_READWRITE, &h);
    if (e != ESP_OK) { j->ok = false; return; }
    /* the old one goes first: never two in NVS at once (a power cut between: none, the demo) */
    e = nvs_erase_key(h, "lines");
    if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
    if (e == ESP_OK && j->n) e = nvs_set_blob(h, "lines", j->buf, j->n);
    nvs_commit(h);
    nvs_close(h);
    j->ok = e == ESP_OK;
}

bool settings_list_save(const char *buf, size_t n)
{
    list_job_t j = { buf, n, false };
    return flash_safe_run(list_job, &j) && j.ok;
}

size_t settings_list_load(char *buf, size_t cap)
{
    nvs_handle_t h;
    if (nvs_open("list", NVS_READONLY, &h) != ESP_OK) return 0;
    size_t n = cap;
    if (nvs_get_blob(h, "lines", buf, &n) != ESP_OK) n = 0;
    nvs_close(h);
    return n;
}
