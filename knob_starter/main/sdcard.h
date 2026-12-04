/* sdcard.h — mount the TF card (SDMMC, 4-bit) at /sdcard. Optional: everything works without it. */
#pragma once
#include <stdbool.h>
#include "esp_err.h"

#define SDCARD_MOUNT "/sdcard"

esp_err_t sdcard_mount(void);
bool      sdcard_ok(void);
