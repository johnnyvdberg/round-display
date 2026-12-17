# Development

Building, testing and debugging the firmware. Releases and updates: [updates.md](updates.md); speed and memory: [performance.md](performance.md).

## Building

Everything builds on one Linux machine. CI (`.github/workflows/build.yml`) runs the tests and a
firmware build on every push. Binaries are not committed: a tag (`v1.2.0`) builds them and
publishes a GitHub Release with the firmware images, the flasher zips, the web preview
(`knob-preview.html`) and the Home Assistant files.

`knob_starter` builds every run. `rev_probe` and `coproc_sleep` build only when their folder (or
the CI itself) changed since the push's previous commit, the pull request's base, or for a
release the previous release (`.github/images.sh`). A release they didn't change in carries the
previous release's image again; anything else that isn't built uses the copy in `firmware/`.

**Tests** (no hardware needed):

```
make -C tests/host                 # app logic, device list parser, line splitter, update versions
                                   # and release checks (ASan + UBSan)
make -C tests/host ui              # the radar screen with LVGL: taps, cards, redraw cost (needs
                                   # an LVGL v9.6.0 checkout: preview/.lvgl, or LVGL_DIR=...)
python3 tests/blueprint_test.py    # the blueprint's templates against a mock Home Assistant
python3 tests/integration_test.py  # the integration's lines against the blueprint's
pip install pytest-homeassistant-custom-component && pytest tests/ha   # the integration in Home Assistant
cd flasher && npm test             # the flasher against a simulated board
```

**Firmware** (ESP-IDF 5.4.1, LVGL 9.6, `esp_lcd_sh8601` 1.0.1):

```
cd knob_starter && idf.py set-target esp32s3 build    # likewise rev_probe (esp32s3), coproc_sleep (esp32)
cd build && esptool.py --chip esp32s3 merge_bin -o ../../firmware/knob_starter.bin @flash_args
```

Builds also work offline with plain `cmake -G Ninja` + `IDF_COMPONENT_MANAGER=0`, given local copies of the
components passed as `EXTRA_COMPONENT_DIRS`.

**Flasher** (one zip per OS, each with the program, Espressif's standalone esptool, pinned to v5.7.0, and `firmware/`):

```
cd flasher
bun install                                            # skip if offline; then add --no-ink
node scripts/release.mjs --targets "linux-x64 linux-arm64 windows-x64 darwin-x64 darwin-arm64"
node --test test/flasher.test.mjs                      # end-to-end tests on a simulated board
KNOB_CLI_BIN=../dist/linux-x64/knob-flash node --test test/flasher.test.mjs   # same, against the binary
```

`--no-ink` builds the plain-text UI only (no npm packages needed). The Bun cross-compile runtimes and
esptool come straight from their GitHub releases. The macOS builds need an ad-hoc signature or Apple
Silicon kills them: on a Mac `codesign` makes it, elsewhere
[rcodesign](https://github.com/indygreg/apple-platform-rs/releases) (on the PATH, or `RCODESIGN=`), as CI
does. Without either, the macOS zips come out unsigned, with a warning (and CI fails).

To run from source without compiling, use `./flash.sh` (macOS/Linux) or `flash.cmd` (Windows). This needs Node 18+ and esptool.

## Firmware workflow

1. `knob-flash probe` (or `cd rev_probe && idf.py set-target esp32s3 build`, then `knob-flash build rev_probe`).
2. Paste the probe's block into `knob_starter/main/board_config.h`. It sets `BOARD_REV`, the knob mode and
   polarity, and the haptic enable/loop mode.
3. `cd knob_starter && idf.py set-target esp32s3 build`, then `knob-flash build knob_starter`.

The `knob_starter.bin` in the releases uses the safe defaults (`BOARD_REV_UART_LINK`, knob polarity learned
at boot, haptics open-loop). Rebuild it after pasting the probe output.

## Display settings (`board_config.h`)

| setting | default | what it does |
|---|---|---|
| `BOARD_LCD_TE_SYNC` | 1 | Starts every frame at the panel's V-blank pulse on GPIO48 (TEON 35h), so no tear line. Turns itself off with a log warning if no pulses arrive. |
| `BOARD_DISPLAY_SLEEP_S` | 30 | Backlight off + panel DISPOFF/SLPIN (~8 mA → ~0.03 mA for the panel) after this many idle seconds. Turning the knob or touching wakes it, and that first input only wakes. 0 = never. |
| `BOARD_LCD_EVEN_ALIGN` | 1 | Even-coordinate rounder from the vendor demo. The datasheet has no such rule, so try 0 and keep it if nothing glitches (it sends a bit less data). |
| `BOARD_SHOW_FPS` | 1 | Builds in the fps counter: `fps`, frame time (average, worst), LVGL load, `% of the screen sent per second` and `TE` ([reading it](performance.md#reading-the-fps-counter)), on screen and once a second in the log, while *Settings → Debug → FPS counter* or *Stress test* is on (both off at every start). |

The init table also sets COLMOD to RGB565 explicitly; the panel's power-on default is 18-bit.
The QSPI clock stays at 40 MHz. The datasheet's 16 ns minimum write cycle caps it at about 62.5 MHz,
and the S3 can only divide 80 MHz, so 40 MHz is the fastest legal setting.

## Serial console and end-to-end tests (`BOARD_CONSOLE`)

knob_starter has a command line on its USB port (`main/console.c`, on unless `BOARD_CONSOLE 0`;
4 KB stack in internal RAM; measured peak 3.4 KB, see `tasks`). It acts like a person and reports what the firmware sees:

- **input:** `knob 5`, `knob -3 40` (detents, ms apart), `tap [x y]`, `press [x y] [ms]` (800 ms
  opens the menu), `hold` (the same without waiting), `swipe x1 y1 x2 y2 [ms]`, `wake`, `sleep`;
- **screens:** `open home|menu|energy|covers|lights|device N|settings|wifi|radar` (`radar`
  restarts into it), `view`;
- **radar:** `radar` (loading or scope, zoom, range, centre, aircraft, age of the last poll, what
  is selected, what is open over the scope, the layers, where Centre here is, the loading rows),
  `radar ac` and `radar apt` (the aircraft and the airport names on the scope, with where they
  are drawn, so a script can tap them), `radar set [what value]` (a layer or setting as its ring
  sets it, and saved: `weather off`, `fine on`, `motion 20`, `limit 100`; alone: all of them; `blit off`, not saved: LVGL draws the symbols, to
  compare),
  `radar help`;
- **state:** `info`, `settings`, `mem` (internal/DMA/PSRAM heap, LVGL stack left), `tasks`;
- **profiling:** `top [ms]` (CPU % per task), `perf [ms]` (fps, pixels, frame time, LVGL load, LVGL/app/idle CPU),
  `stress on|off`, `refr [full] [n]` (time one redraw), `bench <n> <command>`, and `lvprof start|stop`
  (LVGL's built-in profiler, when built with `CONFIG_LV_USE_PROFILER_BUILTIN`; see [performance.md](performance.md));
  in the radar, `radar prof [reset|on|off|watch s]` (where its time goes, by section), `radar zoom [n] [ms]`
  (zoom detents timed) and `radar bg` (see [performance.md](performance.md#profiling-the-radar));
- **Wi-Fi:** `wifi status|setup|on|off|tcp|selftest` (`tcp` lists the open sockets; `selftest`
  sends the setup page's own requests to the knob itself and reports where its server's stack is);
- **SD card:** `sd info`, `sd mount [1|4]` (retry, 1- or 4-bit bus), `sd pins` (each line's level),
  `sd probe` (start the card step by step at 400 kHz, printing each answer and the card state),
  `sd read [KB] [MB]` (raw read speed), `sd write [MB]` (writes, reads back and deletes a test
  file), `sd tail` (reads the last sectors), `sd last` (the last USB drive session: reads, writes,
  errors and timings, kept through the restart);
- **LCD:** `lcd regs` (the panel's status registers and how often it was repaired), `lcd init`,
  `lcd reset` (reset pin, then init), `lcd swreset` (panel back to defaults; the next wake repairs it),
  `lcd lightsleep <ms>` (light sleep with the screen off; USB normally prevents it);
- **debugging:** `touchlog on` (every touch reading and menu hover change), `log <tag> <level>`.

Every command ends with `@ok <command> <ms>` or `@err <command>: <reason>`, so scripts can wait
for it. `knob-flash run "open energy" "perf 3000"` runs a few; `knob-flash run --script f.txt`
runs a file.

`knob-flash test` runs `flasher/lib/e2e.mjs` on the knob: menu long press (nothing lit under a
centred finger), the energy pages looping, settings and Wi-Fi screens, three Wi-Fi rounds (setup
page server listening, port and RAM given back), the stress test's frame rate, sleep/wake,
haptics, and settings surviving a flash. Then the radar: the menu item restarts the knob into
it (the suite waits for it to come back, the USB port may go away meanwhile) and checks the map
and memory; Wi-Fi and polls; the knob's zoom and its ends; tapping an aircraft, its card and
details; tapping an airport and Centre here, the centre saved, and back home through Position;
the Layers ring; the Weather layer (a RainViewer picture within 30 s, its credit); a zoom detent as quick with the
rain as without (`radar zoom`); redraw cost (`refr full`, `perf` with traffic moving close in); sleep and wake;
and Exit, which restarts back. Any panic, assert or watchdog in the log fails the test that was
running, and a reboot during the suite fails it too (the radar's own restarts excepted). Tests
that need Home Assistant data are skipped without it, and the radar's without Wi-Fi or traffic. `--verbose` shows a failed test's commands and answers,
`--json f` saves the results.

## Display profiling (`BOARD_PROFILE`)

Set `BOARD_PROFILE 1` in `board_config.h` to time every LVGL refresh cycle on the device. `display.c` measures:
- **render CPU:** `lv_timer_handler` time minus the waits;
- **waits:** for a free draw buffer, and for the panel's TE line;
- **bus time:** of each QSPI chunk, from the DMA-done interrupt.

Once a second `profile.c` logs a summary line to the console and appends the cycles to
`/sdcard/profile/pNNNN.csv` (one file per boot, `t_ms,px,flushes,cpu_us,wait_us,te_us,bus_us,frame_us,scene`).

To calibrate the preview with it:
1. Use the knob for a minute, and run *Settings → Debug → Stress test* so there are full-screen cycles too.
2. Copy the CSV off with USB drive mode.
3. In the web preview, use **Load device profile CSV**. The 60 fps estimate then uses your knob's measured render and
   bus times instead of the bus-only model.

Profiling costs a few µs per cycle; leave it off in normal builds.

## Board revisions

Sources disagree about GPIO39/40/41. Your schematic (and the Bluetooth firmware on the ESP32) use 39/40 as
a UART link to the co-processor. The vendor audio demo and RostiMelk/knob use them as I2S to the PCM5100A
DAC. `rev_probe` measures which one your board has, using inputs and weak pulls only. `board_config.h`
then guards those pins at compile time for the selected revision.

## Hardware notes

- **Display:** ST77916, 360×360, QSPI (CS 14, CLK 13, D0–D3 15–18, RST 21, backlight 47).
- **Touch:** CST816 at 0x15. **Haptics:** DRV2605 at 0x5A. Both on I2C (SDA 11, SCL 12).
- **Knob:** A = 8, B = 7. One line pulses per direction (not quadrature). The same two lines also go to the ESP32.
- **PDM mic:** 45/46. **SD card:** CMD 3, CLK 4, D0–D3 = 5/6/42/2. **Battery ADC:** 1 (×2 divider).
