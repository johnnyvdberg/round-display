/*
 * knob_starter — minimal, structured base for the Waveshare ESP32-S3-Knob-Touch-LCD-1.8.
 *
 *   knob  ->  queue  ->  app task  ->  haptic tick (DRV2605)  +  LVGL dial update
 *   touch ->  LVGL   ->  tap toggles haptics
 *
 * The classic ESP32 co-processor is left alone: its Bluetooth speaker / BLE remote firmware
 * keeps running, and the UART link pins (39/40) are reserved in board_config.h.
 */
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "board_config.h"
#include "display.h"
#include "touch.h"
#include "haptic.h"
#include "knob.h"
#include "ui.h"
#include "audio.h"
#include "battery.h"
#include "sdcard.h"
#include "usbdisk.h"
#include "profile.h"
#include "nvs_flash.h"
#include "esp_timer.h"
#include "lvgl.h"

static const char *TAG = "app";

/* Acceleration: fast spins move the value faster. Tune to taste. */
static int accel(uint32_t dt_ms)
{
    if (dt_ms < 12) return 4;
    if (dt_ms < 30) return 2;
    return 1;
}

static void on_tap(void)                       /* runs in the LVGL task, lock already held */
{
    bool on = !haptic_enabled();
    haptic_set_enabled(on);
    if (on) haptic_play(HAPTIC_SOFT_BUMP);
    ui_set_status(on ? "haptics on" : "haptics off");
}

/* Demo stand-in for the thing the knob controls (a light, a fan...): its actual value follows
 * the commanded one at a fixed rate, so the dial shows both (bright = reached, dim = asked for).
 * Replace with the value your device reports: call ui_set_actual() when it changes. */
#define DEMO_FOLLOW_MS_PER_UNIT 60

static void demo_follow(int value, int *actual)
{
    static int64_t last_us;
    int64_t now = esp_timer_get_time();
    if (*actual == value) { last_us = now; return; }
    if (now - last_us < DEMO_FOLLOW_MS_PER_UNIT * 1000) return;
    last_us = now;
    *actual += value > *actual ? 1 : -1;
    if (display_lock(20)) { ui_set_actual(*actual); display_unlock(); }
}

static void apply_step(const knob_event_t *ev, int *value, bool *at_limit)
{
    int next = *value + ev->delta * accel(ev->dt_ms);
    if (next < UI_MIN) next = UI_MIN;
    if (next > UI_MAX) next = UI_MAX;

    if (next == *value) {
        /* Pushing against an end stop: one distinct bump, not one per detent. */
        if (!*at_limit) {
            haptic_play(HAPTIC_SHORT_DOUBLE);
            audio_beep(440, 60, 20);           /* no-op unless BOARD_REV_S3_I2S */
            *at_limit = true;
            if (display_lock(50)) { ui_flash_limit(); display_unlock(); }
        }
        return;
    }
    *at_limit = false;
    *value = next;
    haptic_play(ev->dt_ms < 30 ? HAPTIC_SHARP_TICK_60 : HAPTIC_SHARP_TICK);
    if (display_lock(50)) { ui_set_value(*value); display_unlock(); }
}

#if BOARD_SHOW_FPS
/* Once per second: refresh cycles/s, how much of the screen was sent, TE sync state. */
static void update_fps(void)
{
    static uint32_t last_f, last_p;
    static int64_t last_t;
    int64_t now = esp_timer_get_time();
    if (now - last_t < 1000000) return;
    uint32_t f, p;
    bool te;
    display_stats(&f, &p, &te);
    float secs = (now - last_t) / 1e6f;
    unsigned fps = (unsigned)((f - last_f) / secs + 0.5f);
    unsigned screens = (unsigned)((p - last_p) * 100.0f / (BOARD_LCD_H_RES * BOARD_LCD_V_RES) / secs + 0.5f);
    last_f = f; last_p = p; last_t = now;
    char txt[48];
    snprintf(txt, sizeof txt, "%u fps  %u%% scr/s%s", fps, screens, te ? "  TE" : "");
    if (display_lock(20)) { ui_set_fps(txt); display_unlock(); }
    ESP_LOGI(TAG, "%s", txt);
}
#endif

static int64_t s_asleep_since_us;          /* when the display went to sleep, 0 = awake */

static void sleep_display(void)
{
    display_sleep();
    s_asleep_since_us = esp_timer_get_time();
}

/* Battery icon + percentage, low / critical handling. Called every loop. */
static void update_battery(void)
{
    int64_t asleep_since_us = s_asleep_since_us;
    static int64_t last_ui_us;
    static bool warned_low;
    int64_t now = esp_timer_get_time();
    uint32_t asleep_ms = asleep_since_us ? (uint32_t)((now - asleep_since_us) / 1000) : 0;
    battery_update(asleep_ms);
    battery_t b = battery_get();
    if (!b.valid) return;

    if (b.low && !warned_low) {
        warned_low = true;
        haptic_play(HAPTIC_DOUBLE_CLICK);
        if (display_lock(20)) { ui_set_status("battery low"); display_unlock(); }
    }
    if (!b.low) warned_low = false;
    if (b.critical && !display_is_asleep()) {
        ESP_LOGW(TAG, "battery critical (%d mV at rest): screen off", b.mv_rest);
        sleep_display();
    }

    if (display_is_asleep() || now - last_ui_us < 5000000) return;
    last_ui_us = now;
    char txt[32];
    if (b.usb) {
        snprintf(txt, sizeof txt, LV_SYMBOL_CHARGE " %s", b.charging ? "charging" : (b.soc >= 100 ? "full" : "USB"));
    } else {
        const char *sym = b.soc > 80 ? LV_SYMBOL_BATTERY_FULL : b.soc > 55 ? LV_SYMBOL_BATTERY_3 :
                          b.soc > 30 ? LV_SYMBOL_BATTERY_2 : b.soc > 10 ? LV_SYMBOL_BATTERY_1 : LV_SYMBOL_BATTERY_EMPTY;
        snprintf(txt, sizeof txt, "%s %d%%", sym, b.soc);
    }
    if (display_lock(20)) { ui_set_battery(txt); display_unlock(); }
}

static void app_task(void *arg)
{
    QueueHandle_t q = knob_queue();
    int value = UI_MIN, actual = UI_MIN;
    bool at_limit = false;
    int64_t last_knob_us = esp_timer_get_time();
    for (;;) {
        knob_event_t ev;
        /* 10 ms while the demo value is moving on screen, so it moves smoothly; else 100 ms. */
        bool moving = actual != value && !display_is_asleep();
        bool got = xQueueReceive(q, &ev, pdMS_TO_TICKS(moving ? 10 : 100)) == pdTRUE;
        usbdisk_service();                     /* USB drive mode switch-over, if requested */
        update_battery();
        profile_service();                     /* BOARD_PROFILE: CSV to the SD card */

        if (display_is_asleep()) {
            uint16_t x, y;
            if ((got || touch_read(&x, &y)) && !battery_get().critical) {
                /* The first detent or touch only wakes the screen; it doesn't change the value. */
                display_wake();
                s_asleep_since_us = 0;
                haptic_play(HAPTIC_SOFT_BUMP);
                last_knob_us = esp_timer_get_time();
                if (got) xQueueReset(q);
            }
            continue;
        }
        if (got) {
            last_knob_us = esp_timer_get_time();
            apply_step(&ev, &value, &at_limit);
        }
        demo_follow(value, &actual);
#if BOARD_SHOW_FPS
        update_fps();
#endif
#if BOARD_DISPLAY_SLEEP_S > 0
        uint32_t touch_idle_ms = 0;
        bool animating = false;
        if (display_lock(20)) {
            touch_idle_ms = lv_display_get_inactive_time(lv_display_get_default());
            animating = ui_stress_running();
            display_unlock();
        }
        uint32_t knob_idle_ms = (uint32_t)((esp_timer_get_time() - last_knob_us) / 1000);
        uint32_t idle = knob_idle_ms < touch_idle_ms ? knob_idle_ms : touch_idle_ms;
        if (!animating && idle > BOARD_DISPLAY_SLEEP_S * 1000u) sleep_display();
#endif
    }
}

void app_main(void)
{
    /* CST816 NACKs while asleep; the I2C driver would log every polled read. */
    esp_log_level_set("i2c.master", ESP_LOG_NONE);

    i2c_master_bus_handle_t bus;
    const i2c_master_bus_config_t bc = {
        .i2c_port = BOARD_I2C_PORT,
        .sda_io_num = BOARD_I2C_PIN_SDA,
        .scl_io_num = BOARD_I2C_PIN_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bc, &bus));

    if (haptic_init(bus) != ESP_OK) {
        ESP_LOGW(TAG, "running without haptics (run rev_probe to see why)");
    }
    touch_init(bus);
    /* NVS holds the learned battery model; the SD card holds the discharge logs. */
    esp_err_t nv = nvs_flash_init();
    if (nv == ESP_ERR_NVS_NO_FREE_PAGES || nv == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    sdcard_mount();                            /* optional: learning is off without a card */
    if (battery_init() != ESP_OK) ESP_LOGW(TAG, "battery ADC init failed");
    if (BOARD_HAS_S3_AUDIO && audio_init() != ESP_OK) ESP_LOGW(TAG, "audio init failed");
    ESP_ERROR_CHECK(display_start());
    ESP_ERROR_CHECK(knob_start());

    if (display_lock(-1)) {
        ui_create(on_tap);
        ui_set_status(haptic_ready() ? "tap: haptics  hold: stress test" : "no haptic driver");
        display_unlock();
    }
    display_show(255);                         /* no power-up noise flash */
    xTaskCreate(app_task, "app", 4096, NULL, 4, NULL);
}
