# Prompt for the next session

Paste everything below the line into a new Claude Code session on `johnnyvdberg/round-display`.

---

You are continuing work on `knob_starter/`, the ESP-IDF 5.4.1 + LVGL 9.6 firmware for the
Waveshare ESP32-S3-Knob-Touch-LCD-1.8. Read `README.md`, `homeassistant/README.md` and
`knob_starter/main/board_config.h` first. `main` is at 7e1941d. It has the Home Assistant link
(BLE through an ESPHome proxy), Wi-Fi setup by QR code, the device picker, the settings screen
and the web preview.

The board:
- ESP32-S3R8 (8 MB octal PSRAM, 16 MB flash, DIO);
- ST77916 360x360 display over QSPI with an LEDC backlight on GPIO47 and TE on GPIO48;
- CST816 touch (I2C 0x15, INT on GPIO9, not used yet; TP_RST on GPIO10, never driven);
- DRV2605 haptics (0x5A, EN on GPIO38);
- encoder on GPIO8/7, sampled by a 1 kHz esp_timer;
- battery on ADC GPIO1, an 800 mAh cell, no fuel gauge;
- SD card over SDMMC;
- on the UART_LINK revision, a second, classic ESP32 for Bluetooth audio, with its EN pin
  wired to S3 GPIO41 through R65.

Nothing since the LVGL 9.6 upgrade has run on the hardware yet.

## 1. Still to do

1. **Hardware bring-up of the HA work** (I'll report results; help me debug from the logs):
   - flash and complete first-boot onboarding through the SoftAP QR code;
   - check the LAN QR code and its token;
   - install the `homeassistant/knob_proxy.yaml` package on my ESPHome BLE proxy;
   - turn on "Allow the device to perform Home Assistant actions";
   - import the blueprint and confirm "sync", "set" and live state updates work for each
     domain (light, cover, fan, media_player volume, climate, number);
   - check that a second phone can't connect over BLE once the proxy is paired;
   - check the BLE reconnect after a proxy reboot.
2. **Rebuild the stale `dist/` zips** with `release.mjs`; the flasher tests must stay 23/23.
3. **Measure, then do the power work in section 2.** Replace the estimated
   `BOARD_BATT_MA_SCREEN_ON/OFF` with measured values, from a USB power meter or from
   `tools/batt-curve.mjs` on a discharge log.
4. **Do the memory work in section 3** so LVGL's drawing code runs from IRAM again. Compare
   with `BOARD_PROFILE 1` CSVs taken before and after.
5. Update the web preview's timing model with the new profile CSVs, then republish the preview
   artifact.

Work on a branch, build with `idf.py build`, and keep the build free of warnings from our
code. Don't push to `main` until I say so.

## 2. Power: where the current goes and what to change

Measure each step on its own (USB meter on the battery lead, or the discharge log). Put each
change behind a `board_config.h` switch so it can be turned off if it breaks something.

1. **The classic ESP32 co-processor (UART_LINK revision).** This is probably the biggest
   saving: it runs its own radio for Bluetooth audio even when nothing plays. While audio isn't
   used, hold it in reset with GPIO41 (ESP32_EN through R65). Before driving GPIO41, confirm
   the board revision with `rev_probe` and check R65's polarity on the schematic. GPIO41 is in
   the RESERVED list on purpose, so add an explicit `BOARD_COPRO_EN_DRIVE` switch rather than
   removing the protection.
2. **Automatic light sleep while the screen is off.** Configure:
   - `CONFIG_PM_ENABLE=y`, `CONFIG_FREERTOS_USE_TICKLESS_IDLE=y`;
   - `esp_pm_configure` with max 240 MHz, min 40 or 80 MHz, and light_sleep_enable while the
     screen is asleep;
   - while the screen is on, hold an `ESP_PM_CPU_FREQ_MAX` lock, plus a `NO_LIGHT_SLEEP` lock
     only while LVGL animates.

   Things that currently block it:
   - **The 1 kHz knob timer.** While asleep, stop it. Use GPIO edge wake on GPIO8/7
     (`gpio_wakeup_enable` + `esp_sleep_enable_gpio_wakeup`), then restart the timer on wake.
     The first detent already only wakes the screen, so missing it doesn't matter.
   - **Touch polling.** While asleep, stop the 20 ms LVGL indev read and wake on CST816 INT
     (GPIO9, low-level wake). Check that the CST816 still pulses INT in its auto-sleep. Don't
     use its deep-sleep command: waking from it needs TP_RST (GPIO10), which we don't drive.
   - **app_task polling every 100 ms.** While asleep, block on the knob queue and link rx with
     a long timeout (seconds) instead.
   - **The USB-Serial-JTAG console** keeps the USB PHY clocked. Release builds should use
     `CONFIG_USJ_ENABLE_USB_SERIAL_JTAG=n`, or at least not block light sleep. USB drive mode
     must hold a `NO_LIGHT_SLEEP` lock.
   - **The LEDC backlight** is off while asleep anyway. Make sure it is set to 0 duty and the
     channel stopped, not just dimmed.
3. **BLE in light sleep:**
   - check whether the board has a 32 kHz crystal (schematic: XTAL_32K_P/N on GPIO15/16, which
     here are LCD data lines, so probably not);
   - without one, set `CONFIG_BT_CTRL_MODEM_SLEEP=y` with the low-power clock on main XTAL or
     the internal 136 kHz RC, and test that the 0.5–1 s connection interval holds;
   - keep slave latency in mind: `link_set_awake(false)` can add latency (e.g. 4) so the radio
     wakes about every 2–4 s while HA pushes nothing.
4. **Peripherals while asleep:**
   - DRV2605: MODE_STANDBY (0x40), and pull EN low if `BOARD_HAPTIC_EN_DRIVE`.
   - ST77916: already in DISPOFF + SLPIN.
   - SD card: unmount it and put its pins in a defined state, but only if no batlearn or
     profile write is pending.
   - PCM5100A on S3_I2S boards: stop I2S.
   - ADC: sample every 60 s while asleep instead of every 10 s.
5. **While the screen is on:**
   - lower the CPU to 160 MHz while nothing animates (DFS does this with the PM locks above);
   - frame on demand only: LVGL already skips refresh when nothing is invalid, so check the
     stripe dial doesn't keep invalidating;
   - offer a dimmer default backlight and an "auto-dim after N s" step before full sleep.
6. **Deep sleep for long idle (optional).** After hours of no use, go to deep sleep with EXT1
   wake on the knob pins. This drops the BLE link: HA shows the knob unavailable until a turn
   wakes it, and after wake it sends "sync". Make it a setting.

Expected result: a baseline (screen off, BLE connected) dominated by the co-processor and an
S3 that never sleeps should drop to a few mA. Report the before and after numbers per step.

## 3. Memory: get LVGL back into IRAM ("fast mode")

The facts from the last build (`idf.py size`):
- DIRAM: 139 KB used, **202 KB free**;
- the IRAM segment's 16 KB is full, and 85 KB of IRAM code sits in DIRAM;
- LVGL is about 340 KB of flash code.

Turning on `LV_ATTRIBUTE_FAST_MEM_USE_IRAM` added about 110 KB of IRAM. The link then failed
with `dangerous relocation: j: cannot encode xt_debugexception`. That is a **branch-range
problem**: the vector table's `j` reaches only about ±128 KB, and the extra code pushed the
target out of range. It is not a lack of RAM, so the fix is to put less, better-chosen code
into IRAM, and to free IRAM elsewhere.

Order of attack:
1. **Hot paths only.**
   - Leave `LV_ATTRIBUTE_FAST_MEM_USE_IRAM` off.
   - Add a linker fragment (`knob_starter/main/lvgl_fast.lf`, referenced through `LDFRAGMENTS`
     in `main/CMakeLists.txt`). It places only the software-render inner loops into
     `iram0_text`:
     - `liblvgl__lvgl.a`: `lv_draw_sw_blend*`;
     - `lv_draw_sw_blend_to_rgb565*`;
     - `lv_draw_sw_fill`, `lv_draw_sw_mask*`;
     - `lv_draw_sw_letter`, `lv_draw_sw_img`;
     - `lv_draw_sw_border`, `lv_draw_sw_arc`.
   - Find the real hot list from the `BOARD_PROFILE` CSV plus `perf`-style sampling, or with
     `esp_cpu` cycle counts around `lv_refr_now`.
   - Aim for 30–50 KB. Check with `idf.py size-files` and confirm it links.
2. **Free IRAM for it:**
   - `CONFIG_FREERTOS_PLACE_FUNCTIONS_INTO_FLASH=y`;
   - `CONFIG_RINGBUF_PLACE_FUNCTIONS_INTO_FLASH=y`;
   - `CONFIG_HEAP_PLACE_FUNCTION_INTO_FLASH=y`;
   - `CONFIG_ESP_EVENT_POST_FROM_IRAM_ISR=n`;
   - `CONFIG_SPI_MASTER_ISR_IN_IRAM=n` (check that the QSPI flush still works with flash
     writes going on, e.g. batlearn on the SD card does none, but NVS writes do);
   - `CONFIG_ESP_WIFI_*_IRAM_OPT`: already off;
   - `CONFIG_BT_CTRL_RUN_IN_FLASH_ONLY=y`, if 5.4 offers it for the S3;
   - `CONFIG_LOG_*` in flash.

   Measure DIRAM after each step.
3. **Free internal DRAM** so the draw buffers can grow. The two buffers are each
   360 × 36 × 2 B ≈ 26 KB, internal DMA. Larger buffers mean fewer flushes per frame.
   - NimBLE is already in PSRAM, and `SPIRAM_TRY_ALLOCATE_WIFI_LWIP` is on.
   - Lower `CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM` and `CONFIG_ESP_WIFI_DYNAMIC_TX_BUFFER_NUM`,
     because Wi-Fi only serves the setup page.
   - Move task stacks that never touch flash-disabling code into PSRAM: the HTTP server, DNS
     and app task stacks (`xTaskCreateWithCaps`, `CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY`).
   - Keep the LVGL task and the flush buffers internal.
4. **If it still won't link** with a useful amount in IRAM:
   - LVGL's own `LV_ATTRIBUTE_FAST_MEM` can be redefined in `lv_conf` to
     `__attribute__((section(".iram1.lvfast")))` and mapped with a fragment, so only the
     functions marked as fast go in;
   - or place IRAM code after the vectors so the `j` stays in range.
5. **Verify:**
   - build both `BOARD_PROFILE` settings;
   - on hardware, compare the profile CSVs for the stripe dial, the picker and the stress test
     (render µs per frame, fps);
   - check Wi-Fi setup and BLE still work, and that flash writes (NVS, OTA if added) don't
     crash code that should now be in IRAM, i.e. no `Cache disabled but cached memory region
     accessed`.

Report: IRAM/DIRAM before and after, the render time per frame before and after, and which
functions ended up in IRAM.
