#include "settings.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "board_config.h"

static settings_t s_set = { .name = "Knob", .haptics = true, .sleep_s = BOARD_DISPLAY_SLEEP_S,
                           .brightness = (BOARD_BACKLIGHT_DUTY * 100 / 255 + 2) / 5 * 5, .rotation = BOARD_LCD_ROTATION };
static uint32_t s_changes;
static SemaphoreHandle_t s_mux;

void settings_load(void)
{
    s_mux = xSemaphoreCreateMutex();
    nvs_handle_t h;
    if (nvs_open("knob", NVS_READONLY, &h) != ESP_OK) return;
    size_t n = sizeof s_set.name;
    char name[sizeof s_set.name];
    if (nvs_get_str(h, "name", name, &n) == ESP_OK && name[0]) strcpy(s_set.name, name);
    uint8_t u8;
    uint16_t u16;
    if (nvs_get_u8(h, "haptics", &u8) == ESP_OK) s_set.haptics = u8;
    if (nvs_get_u16(h, "sleep_s", &u16) == ESP_OK) s_set.sleep_s = u16;
    if (nvs_get_u8(h, "onboarded", &u8) == ESP_OK) s_set.onboarded = u8;
    if (nvs_get_u8(h, "deep_h", &u8) == ESP_OK) s_set.deep_h = u8;
    if (nvs_get_u8(h, "bright", &u8) == ESP_OK && u8 >= BRIGHTNESS_MIN && u8 <= 100) s_set.brightness = u8;
    if (nvs_get_u8(h, "rotation", &u8) == ESP_OK && u8 < 4) s_set.rotation = u8;
    nvs_close(h);
}

settings_t settings_get(void)
{
    xSemaphoreTake(s_mux, portMAX_DELAY);
    settings_t s = s_set;
    xSemaphoreGive(s_mux);
    return s;
}

void settings_put(const settings_t *in)
{
    settings_t s = *in;
    s.name[sizeof s.name - 1] = 0;
    if (s.brightness < BRIGHTNESS_MIN) s.brightness = BRIGHTNESS_MIN;
    if (s.brightness > 100) s.brightness = 100;
    s.rotation &= 3;
    if (!s.name[0]) strcpy(s.name, "Knob");
    xSemaphoreTake(s_mux, portMAX_DELAY);
    if (strcmp(s.name, s_set.name)) s_changes |= SET_CHG_NAME;
    if (s.haptics != s_set.haptics) s_changes |= SET_CHG_HAPTICS;
    if (s.sleep_s != s_set.sleep_s) s_changes |= SET_CHG_SLEEP;
    if (s.deep_h != s_set.deep_h) s_changes |= SET_CHG_DEEP;
    if (s.brightness != s_set.brightness || s.rotation != s_set.rotation) s_changes |= SET_CHG_DISPLAY;
    s_set = s;
    nvs_handle_t h;
    if (nvs_open("knob", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "name", s.name);
        nvs_set_u8(h, "haptics", s.haptics);
        nvs_set_u16(h, "sleep_s", s.sleep_s);
        nvs_set_u8(h, "onboarded", s.onboarded);
        nvs_set_u8(h, "deep_h", s.deep_h);
        nvs_set_u8(h, "bright", s.brightness);
        nvs_set_u8(h, "rotation", s.rotation);
        nvs_commit(h);
        nvs_close(h);
    }
    xSemaphoreGive(s_mux);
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
