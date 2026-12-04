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

static void app_task(void *arg)
{
    QueueHandle_t q = knob_queue();
    int value = UI_MIN;
    bool at_limit = false;
    for (;;) {
        knob_event_t ev;
        if (xQueueReceive(q, &ev, portMAX_DELAY) != pdTRUE) continue;

        int next = value + ev.delta * accel(ev.dt_ms);
        if (next < UI_MIN) next = UI_MIN;
        if (next > UI_MAX) next = UI_MAX;

        if (next == value) {
            /* Pushing against an end stop: one distinct bump, not one per detent. */
            if (!at_limit) {
                haptic_play(HAPTIC_SHORT_DOUBLE);
                audio_beep(440, 60, 20);       /* no-op unless BOARD_REV_S3_I2S */
                at_limit = true;
                if (display_lock(50)) { ui_flash_limit(); display_unlock(); }
            }
            continue;
        }
        at_limit = false;
        value = next;
        haptic_play(ev.dt_ms < 30 ? HAPTIC_SHARP_TICK_60 : HAPTIC_SHARP_TICK);
        if (display_lock(50)) { ui_set_value(value); display_unlock(); }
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
    if (BOARD_HAS_S3_AUDIO && audio_init() != ESP_OK) ESP_LOGW(TAG, "audio init failed");
    ESP_ERROR_CHECK(display_start());
    ESP_ERROR_CHECK(knob_start());

    if (display_lock(-1)) {
        ui_create(on_tap);
        ui_set_status(haptic_ready() ? "tap: haptics on/off" : "no haptic driver");
        display_unlock();
    }
    display_show(255);                         /* no power-up noise flash */
    xTaskCreate(app_task, "app", 4096, NULL, 4, NULL);
}
