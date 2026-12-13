/* backlight_off.c — the backlight off from the first instructions after a reset.
 *
 * From reset until display_start() claims it (the bootloader loads the app, then the app
 * starts its drivers), the backlight pin is an unconfigured pad and the backlight lights up a panel that is
 * still in reset: a white flash at every power-up and restart. The bootloader drives it low
 * first thing; the app keeps it low (power_init) until the first frame is on the glass. */
#include <stdint.h>
#include "esp_log.h"
#include "esp_rom_gpio.h"
#include "hal/gpio_ll.h"
#include "soc/gpio_struct.h"

#define PIN_BL 47                     /* BOARD_LCD_PIN_BL (main/board_config.h) */

void bootloader_hooks_include(void) {}

void bootloader_before_init(void)
{
    gpio_ll_input_enable(&GPIO, PIN_BL);
    int was = gpio_ll_get_level(&GPIO, PIN_BL);
    esp_rom_gpio_pad_select_gpio(PIN_BL);
    gpio_ll_set_level(&GPIO, PIN_BL, 0);
    gpio_ll_output_enable(&GPIO, PIN_BL);
    ESP_LOGI("backlight", "pin %d was %s at reset: held low", PIN_BL, was ? "high" : "low");
}
