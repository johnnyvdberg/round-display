/* lv_conf.h for the radar screen's host tests (make -C tests/host ui): LVGL 9.6.0 with the C
 * library, as on the knob (sdkconfig: CLIB, no OS, 16 ms refresh, no image cache). */
#ifndef LV_CONF_H
#define LV_CONF_H
#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_RGB565
#define LV_USE_STDLIB_MALLOC    LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING    LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF   LV_STDLIB_CLIB
#define LV_USE_OS               LV_OS_NONE
#define LV_DEF_REFR_PERIOD      16
#define LV_CACHE_DEF_SIZE       0
#define LV_USE_LOG              0
#endif
