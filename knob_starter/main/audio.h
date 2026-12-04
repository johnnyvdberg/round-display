/* audio.h — S3-side audio out (PCM5100A DAC, 3.5 mm jack). Only on BOARD_REV_S3_I2S boards.
 * On BOARD_REV_UART_LINK boards the DAC belongs to the classic ESP32 (Bluetooth speaker) and
 * these functions are no-ops, so application code can call them unconditionally. */
#pragma once
#include <stdint.h>
#include "esp_err.h"

esp_err_t audio_init(void);
void      audio_beep(uint16_t hz, uint16_t ms, uint8_t volume_pct);   /* non-blocking */
