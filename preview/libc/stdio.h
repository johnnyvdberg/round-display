#pragma once
#include <stddef.h>
#include <stdarg.h>
/* LVGL uses its own lv_snprintf (LV_SPRINTF_CUSTOM 0); printf only appears in disabled code. */
int printf(const char *fmt, ...);
int snprintf(char *buf, size_t n, const char *fmt, ...);   /* lv_vsnprintf underneath */
int vsnprintf(char *buf, size_t n, const char *fmt, va_list va);
