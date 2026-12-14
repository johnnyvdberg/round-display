/* console.h — commands over the USB serial port for tests and profiling (console.c).
 * BOARD_CONSOLE 0 in board_config.h leaves it out. */
#pragma once
#include <stdbool.h>
#include "esp_err.h"

/* Internal RAM: commands open Wi-Fi and read NVS, which run with the flash cache off, so the
 * stack can't be in PSRAM. Measured peak with every command and the test suite: 3.4 KB
 * (newlib's printf is most of it). Check "tasks" (console stack_free) after adding a command. */
#define CONSOLE_STACK_BYTES (4 * 1024)

typedef struct {
    void (*wake)(void);    /* screen on, as a knob turn does (app task's wake path) */
    void (*sleep)(void);   /* screen off now */
    unsigned (*app_stack_left)(void);   /* bytes of the app task's stack never used */
} console_hooks_t;

esp_err_t console_start(const console_hooks_t *hooks);

/* The touch log ("touchlog on|off", Settings > Debug): every touch reading and menu hover
 * change in the log. on < 0: just read it. Returns the state. */
bool console_touchlog(int on);
