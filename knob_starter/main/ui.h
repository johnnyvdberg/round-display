/* ui.h — round "value dial" screen. Call ui_* only while holding display_lock(). */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define UI_MIN 0
#define UI_MAX 100

void ui_create(void (*on_tap)(void));
void ui_set_value(int v);
void ui_flash_limit(void);
void ui_set_status(const char *text);
void ui_set_fps(const char *text);
bool ui_stress_running(void);
void ui_set_battery(const char *text);
