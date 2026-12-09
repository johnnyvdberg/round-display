/* console.h — commands over the USB serial port for tests and profiling (console.c).
 * BOARD_CONSOLE 0 in board_config.h leaves it out. */
#pragma once
#include "esp_err.h"

/* Internal RAM: commands open Wi-Fi and read NVS, which run with the flash cache off, so the
 * stack can't be in PSRAM. Measured peak with every command and the test suite: 3.4 KB
 * (newlib's printf is most of it). Check "tasks" (console stack_free) after adding a command. */
#define CONSOLE_STACK_BYTES (4 * 1024)

typedef struct {
    void (*wake)(void);    /* screen on, as a knob turn does (app task's wake path) */
    void (*sleep)(void);   /* screen off now */
} console_hooks_t;

esp_err_t console_start(const console_hooks_t *hooks);
