/* sdcard.h — mount the TF card (SDMMC, 4-bit) at /sdcard. Optional: everything works without it. */
#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "sdmmc_cmd.h"

#define SDCARD_MOUNT "/sdcard"

esp_err_t sdcard_mount(void);
bool      sdcard_ok(void);
void      sdcard_set_width(int width);      /* 1 or 4 (default), for the next mount */
sdmmc_card_t *sdcard_card(void);           /* the mounted card (NULL: none), for diagnostics */

/* USB drive mode (usbdisk.c) only. Release: unmount /sdcard and free the SDMMC host; the card
 * pointer from sdcard_open_raw() replaces it. Open raw: bring the card up again with no file
 * system on top (NULL on failure). There is no way back except a restart. */
esp_err_t     sdcard_release(void);
sdmmc_card_t *sdcard_open_raw(void);
