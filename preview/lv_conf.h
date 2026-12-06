/*
 * lv_conf.h — LVGL v9.6.0 configuration for the web preview (preview/build.sh).
 *
 * Only what differs from LVGL's defaults (lv_conf_internal.h fills in the rest). Matches
 * knob_starter/sdkconfig.defaults where it matters for rendering: 16-bit colour, 16 ms refresh,
 * Montserrat 16 + 48. The device renders RGB565_SWAPPED for the panel; the preview renders plain
 * RGB565 for the canvas. The pixels are the same, only the byte order differs.
 */
#ifndef LV_CONF_H
#define LV_CONF_H

#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_RGB565

/* freestanding wasm: LVGL's own heap and string functions (device: C library, CLIB) */
#define LV_USE_STDLIB_MALLOC    LV_STDLIB_BUILTIN
#define LV_USE_STDLIB_STRING    LV_STDLIB_BUILTIN
#define LV_USE_STDLIB_SPRINTF   LV_STDLIB_BUILTIN
#define LV_MEM_SIZE             (256U * 1024U)

#define LV_DEF_REFR_PERIOD      16      /* = CONFIG_LV_DEF_REFR_PERIOD */
#define LV_USE_OS               LV_OS_NONE

#define LV_USE_LOG              0
#define LV_USE_ASSERT_NULL          0
#define LV_USE_ASSERT_MALLOC        0
#define LV_USE_ASSERT_STYLE         0
#define LV_USE_ASSERT_MEM_INTEGRITY 0
#define LV_USE_ASSERT_OBJ           0

#define LV_FONT_MONTSERRAT_14   1
#define LV_FONT_MONTSERRAT_16   1
#define LV_FONT_MONTSERRAT_48   1

#define LV_USE_QRCODE           1       /* = CONFIG_LV_USE_QRCODE (Wi-Fi setup screen) */

#endif /*LV_CONF_H*/
