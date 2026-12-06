/* touch.h — CST816 capacitive touch on the shared I2C bus (polled, like the vendor demo). */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

esp_err_t touch_init(i2c_master_bus_handle_t bus);
/* true while a finger is down; x/y in panel pixels (0..359) */
bool touch_read(uint16_t *x, uint16_t *y);
/* INT pulses low while touched (power.c wake source); false if the CST816 didn't ACK */
bool touch_enable_int(void);
