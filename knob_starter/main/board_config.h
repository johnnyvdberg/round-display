/*
 * board_config.h — single source of truth for the ESP32-S3-Knob-Touch-LCD-1.8 pins.
 *
 * Run rev_probe first and paste its "board_config.h" block over the PROBE section.
 * Every pin the firmware touches is listed here. Pins in the RESERVED list are
 * checked at compile time: if any BOARD_* pin collides with one, the build fails.
 */
#pragma once

/* ======================= PROBE section (paste rev_probe output) ======================= */
#define KNOB_MODE_BIDI  0   /* one line pulses per direction (what the vendor demo decodes) */
#define KNOB_MODE_QUAD  1   /* classic A/B quadrature                                       */

/* Board revision. Two layouts are documented for GPIO39/40/41:
 *   BOARD_REV_UART_LINK : 39/40 = UART link to the classic ESP32, 41 = ESP32_EN via R65
 *                         (your schematic; ESP32 does the Bluetooth audio). DEFAULT: drives nothing.
 *   BOARD_REV_S3_I2S    : 39/40/41 = I2S BCLK/WS/DOUT from the S3 to the PCM5100A DAC
 *                         (vendor 07_Audio_Test, RostiMelk/knob). Only select this if rev_probe
 *                         reported GPIO39/40/41 as silent high-impedance lines. */
#define BOARD_REV_UART_LINK  1
#define BOARD_REV_S3_I2S     2

#ifndef BOARD_REV                    /* can also be set with -DBOARD_REV=... */
#define BOARD_REV                    BOARD_REV_UART_LINK
#endif
#define BOARD_HAPTIC_EN_DRIVE        0   /* 1 only if the probe said GPIO38 is DRV2605 EN      */
#define BOARD_HAPTIC_CLOSED_LOOP     0   /* 0 = ERM open loop (vendor demos), 1 = ERM closed loop
                                            with RATED_V/OD_CLAMP from RostiMelk/knob          */
#define BOARD_KNOB_MODE              KNOB_MODE_BIDI
#define BOARD_KNOB_INVERT            0   /* 1 if clockwise should count down                   */
#define BOARD_KNOB_STEPS_PER_DETENT  4   /* QUAD mode only                                     */
#define BOARD_KNOB_DEBOUNCE_MS       2   /* stable samples needed (1 sample = 1 ms)            */
#define BOARD_KNOB_IDLE_LEVEL        -1  /* -1 = learn at boot; 0/1 = forced (from rev_probe)   */
/* ===================================================================================== */

/* LCD: 360x360 round, ST77916 controller over QSPI (driven with the SH8601 QSPI driver) */
#define BOARD_LCD_HOST          SPI2_HOST
#define BOARD_LCD_H_RES         360
#define BOARD_LCD_V_RES         360
#define BOARD_LCD_PIN_CS        14
#define BOARD_LCD_PIN_PCLK      13
#define BOARD_LCD_PIN_D0        15
#define BOARD_LCD_PIN_D1        16
#define BOARD_LCD_PIN_D2        17
#define BOARD_LCD_PIN_D3        18
#define BOARD_LCD_PIN_RST       21
#define BOARD_LCD_PIN_BL        47      /* backlight, LEDC PWM                                */
#define BOARD_LCD_PIN_TE        48      /* panel's tearing-effect OUTPUT: we only read it.
                                           Deliberately not in BOARD_ASSERT_FREE (reserved
                                           against any output use). */
#define BOARD_LCD_TE_SYNC       1       /* start each frame at the panel's V-blank (no tearing);
                                           falls back automatically if no TE pulses arrive */
#define BOARD_LCD_EVEN_ALIGN    1       /* widen dirty areas to even coordinates. The ST77916
                                           datasheet states no such rule (it comes from SH8601
                                           AMOLED examples): try 0, keep 1 if artefacts appear */
#define BOARD_SHOW_FPS          1       /* fps + flushed-pixel counter on screen and in the log */
/* 1: time every LVGL refresh cycle (CPU render, waits, QSPI transfer) and write it to
 * /sdcard/profile/pNNNN.csv once a second (profile.h). Copy the CSV off with USB drive mode and
 * load it in the web preview to calibrate its timing model. Costs a few us per cycle. */
#define BOARD_PROFILE           0
#define BOARD_DISPLAY_SLEEP_S   30      /* default screen timeout (the setup page changes it): panel + backlight sleep after this many idle seconds;
                                           0 = never. Wake: turn the knob or touch the screen */

/* I2C bus shared by touch and haptic (5.1 kOhm pull-ups on board) */
#define BOARD_I2C_PORT          I2C_NUM_0
#define BOARD_I2C_PIN_SDA       11
#define BOARD_I2C_PIN_SCL       12
#define BOARD_I2C_HZ            300000

#define BOARD_TOUCH_ADDR        0x15    /* CST816 */
#define BOARD_TOUCH_PIN_INT     9       /* input; polled mode used, not configured     */
/* GPIO10 = TP_RST: not driven by the vendor demos either. Reserved. */

#define BOARD_HAPTIC_ADDR       0x5A    /* DRV2605(L) */
#define BOARD_HAPTIC_PIN_EN     38      /* only touched when BOARD_HAPTIC_EN_DRIVE == 1 */

/* Rotary knob (also wired to the classic ESP32 as EC2_A/EC2_B; both chips only read it) */
#define BOARD_KNOB_PIN_A        8
#define BOARD_KNOB_PIN_B        7

#define BOARD_BATT_ADC_PIN      1       /* ADC1_CH0, x2 divider */

/* Battery (see battery.h). Voltage-only estimate: there is no fuel-gauge chip. */
#define BOARD_BATT_MAH            800     /* 3.7 V 102035 cell in the battery versions        */
#define BOARD_BATT_DIVIDER        2.0f    /* resistor divider ratio (vendor demo uses x2)     */
#define BOARD_BATT_CAL            1.000f  /* multimeter volts / reported volts, set once      */
#define BOARD_BATT_RINT_MOHM      150     /* cell + wiring resistance, for load-sag correction */
#define BOARD_BATT_MA_SCREEN_ON   90      /* ESTIMATED average draw; replace with the value    */
#define BOARD_BATT_MA_SCREEN_OFF  45      /*   tools/batt-curve.mjs prints from a discharge log */
#define BOARD_BATT_LEARN          1       /* log every discharge to the SD card and learn from it */
#define BOARD_USB_DISK            1       /* "USB drive" mode: the SD card as a USB stick (usbdisk.h) */

/* TF card (SDMMC 4-bit, pins from the vendor 02_SD_Card demo). GPIO3 is also a strapping pin
 * (JTAG source); used as SD CMD exactly like the vendor demo. */
#define BOARD_SD_PIN_CLK        4
#define BOARD_SD_PIN_CMD        3
#define BOARD_SD_PIN_D0         5
#define BOARD_SD_PIN_D1         6
#define BOARD_SD_PIN_D2         42
#define BOARD_SD_PIN_D3         2

#if BOARD_REV == BOARD_REV_S3_I2S
#define BOARD_HAS_S3_AUDIO      1
#define BOARD_I2S_PIN_BCLK      39
#define BOARD_I2S_PIN_WS        40
#define BOARD_I2S_PIN_DOUT      41
#else
#define BOARD_HAS_S3_AUDIO      0
#endif

/* ============================== RESERVED: never configure ============================== */
/* 19/20 USB, 26-37 flash + octal PSRAM, 43/44 console UART, 45/46 PDM mic (strapping pins),
 * 48 LCD_TE, 10 TP_RST.
 * UART_LINK rev only: 39/40 UART link to the classic ESP32, 41 -> ESP32_EN through R65. */
#define BOARD_PIN_IS_RESERVED_COMMON(p) \
    ((p) == 19 || (p) == 20 || ((p) >= 26 && (p) <= 37) || (p) == 43 || (p) == 44 || \
     (p) == 45 || (p) == 46 || (p) == 48 || (p) == 10)
#if BOARD_REV == BOARD_REV_S3_I2S
#define BOARD_PIN_IS_RESERVED(p) BOARD_PIN_IS_RESERVED_COMMON(p)
#else
#define BOARD_PIN_IS_RESERVED(p) (BOARD_PIN_IS_RESERVED_COMMON(p) || (p) == 39 || (p) == 40 || (p) == 41)
#endif
#if BOARD_REV != BOARD_REV_UART_LINK && BOARD_REV != BOARD_REV_S3_I2S
#error "BOARD_REV must be BOARD_REV_UART_LINK or BOARD_REV_S3_I2S"
#endif

#define BOARD_ASSERT_FREE(p) _Static_assert(!BOARD_PIN_IS_RESERVED(p), "pin " #p " is reserved on this board")
BOARD_ASSERT_FREE(BOARD_LCD_PIN_CS);
BOARD_ASSERT_FREE(BOARD_LCD_PIN_PCLK);
BOARD_ASSERT_FREE(BOARD_LCD_PIN_D0);
BOARD_ASSERT_FREE(BOARD_LCD_PIN_D1);
BOARD_ASSERT_FREE(BOARD_LCD_PIN_D2);
BOARD_ASSERT_FREE(BOARD_LCD_PIN_D3);
BOARD_ASSERT_FREE(BOARD_LCD_PIN_RST);
BOARD_ASSERT_FREE(BOARD_LCD_PIN_BL);
BOARD_ASSERT_FREE(BOARD_I2C_PIN_SDA);
BOARD_ASSERT_FREE(BOARD_I2C_PIN_SCL);
BOARD_ASSERT_FREE(BOARD_TOUCH_PIN_INT);
BOARD_ASSERT_FREE(BOARD_HAPTIC_PIN_EN);
BOARD_ASSERT_FREE(BOARD_KNOB_PIN_A);
BOARD_ASSERT_FREE(BOARD_KNOB_PIN_B);
BOARD_ASSERT_FREE(BOARD_BATT_ADC_PIN);
BOARD_ASSERT_FREE(BOARD_SD_PIN_CLK);
BOARD_ASSERT_FREE(BOARD_SD_PIN_CMD);
BOARD_ASSERT_FREE(BOARD_SD_PIN_D0);
BOARD_ASSERT_FREE(BOARD_SD_PIN_D1);
BOARD_ASSERT_FREE(BOARD_SD_PIN_D2);
BOARD_ASSERT_FREE(BOARD_SD_PIN_D3);
#if BOARD_HAS_S3_AUDIO
BOARD_ASSERT_FREE(BOARD_I2S_PIN_BCLK);
BOARD_ASSERT_FREE(BOARD_I2S_PIN_WS);
BOARD_ASSERT_FREE(BOARD_I2S_PIN_DOUT);
#endif
