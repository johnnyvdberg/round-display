/*
 * coproc_sleep — firmware for the classic ESP32 co-processor (ESP32-U4WDH) on the
 * Waveshare ESP32-S3-Knob-Touch-LCD-1.8: put every shared line in a harmless state and
 * deep-sleep until the next reset or power cycle. Replaces the stock Bluetooth speaker / BLE
 * remote firmware (TAIJI_KNOB_32) to save an estimated 20-40 mA.
 *
 * - No wake source is configured, so it never wakes by itself. A reset (power cycle, or
 *   esptool via the USB-serial chip's DTR/RTS when you flash it) starts it again, and it is
 *   back asleep within ~0.1 s (+ the 300 ms log window below).
 * - Wi-Fi and Bluetooth are never initialised (and BT is compiled out).
 * - Lines shared with the rest of the board become inputs without pulls, so the chip neither
 *   drives nor biases them. Pins left alone on purpose: strapping pins (0, 2, 4, 5, 12, 15)
 *   and the in-package flash pins (6-11, 16, 17).
 *
 * Restore the stock firmware any time with knob-flash ("Restore ESP32 co-processor").
 */
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_sleep.h"
#include "esp_log.h"

static const char *TAG = "coproc_sleep";

/* Lines on the co-processor that connect to other parts of the board (from the schematic):
 *   18/23  UART link to the ESP32-S3
 *   19/22  knob encoder (EC2_A / EC2_B), shared with the S3's GPIO8/7
 *   21     ESP32_IO21
 *   25/26/27  I2S to the PCM5100A DAC (BCK / DIN / LRCK)
 *   32     XSMT (DAC soft-mute)                                                      */
static const gpio_num_t k_digital[] = { GPIO_NUM_18, GPIO_NUM_19, GPIO_NUM_21, GPIO_NUM_22, GPIO_NUM_23 };
static const gpio_num_t k_rtc[]     = { GPIO_NUM_25, GPIO_NUM_26, GPIO_NUM_27, GPIO_NUM_32 };

void app_main(void)
{
    ESP_LOGI(TAG, "co-processor parked: deep sleep until reset (restore stock fw with knob-flash)");
    vTaskDelay(pdMS_TO_TICKS(300));      /* let the log line out over the USB-serial chip */

    for (size_t i = 0; i < sizeof k_digital / sizeof k_digital[0]; i++) {
        gpio_reset_pin(k_digital[i]);
        gpio_set_direction(k_digital[i], GPIO_MODE_INPUT);
        gpio_set_pull_mode(k_digital[i], GPIO_FLOATING);
    }
    for (size_t i = 0; i < sizeof k_rtc / sizeof k_rtc[0]; i++) {
        rtc_gpio_isolate(k_rtc[i]);      /* disconnect the pad: no drive, no pull, no leakage */
    }

    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    /* With no wake sources, ESP-IDF powers down everything it can by itself (RTC memories,
     * and RTC peripherals unless the pad isolation above needs them). */
    esp_deep_sleep_start();
}
