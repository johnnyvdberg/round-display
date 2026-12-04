# round-display

Tools and firmware for the **Waveshare ESP32-S3-Knob-Touch-LCD-1.8** (also sold as the Guition
JC3636K518C): a 360×360 round touch display on a rotary knob, with haptics. The board has **two
chips**: an ESP32-S3 (display, knob, touch, haptics, Wi-Fi) and a classic ESP32 co-processor
(Bluetooth speaker + BLE remote).

| folder | what |
|---|---|
| `flasher/` | `knob-flash`: fool-proof flasher for **both** chips, shipped as one binary per OS |
| `rev_probe/` | ESP-IDF app that works out your board revision, knob type and haptic wiring, without driving any pin |
| `knob_starter/` | ESP-IDF base app: round LVGL dial, knob with haptic detents, touch |
| `firmware/` | factory images for both chips (restore) |
| `docs/COMPARISON.md` | how this compares to other projects for this board, and what was borrowed |

## For users: no installs

1. Download the zip for your OS from **Releases** (`knob-flash-<version>-windows-x64.zip`,
   `-darwin-arm64`, `-linux-x64`, …) and unzip it.
2. Run `knob-flash`. On Windows double-click `knob-flash.exe`. On macOS, run
   `xattr -dr com.apple.quarantine .` in that folder once.
3. Pick **Run the revision probe** and follow it. Then pick **Flash knob_starter**.

The zip contains the program (with its UI compiled in), Espressif's standalone `esptool`, and all
firmware images. You don't need Python, Node or ESP-IDF.

### What makes it fool-proof

- **The chip is identified before anything else**, read-only. The knob has one USB-C port, and the plug's
  orientation selects the chip (a CH445P switch). When the wrong chip answers, the tool says
  *"flip the plug"* and waits. You don't need to re-run it.
- **Images are checked against the chip**: chip ID in the header, complete image vs app-only, size vs flash.
  An ESP32 image can't reach the S3, and an app-only `.bin` is refused.
- **A full backup of each chip (by MAC address) is made before its first write**, in `backups/`.
  "Restore a backup" puts it back.
- **Every write must be verified by esptool's MD5 check**, or it counts as a failure.
- **`--dry-run`** identifies and checks everything, prints the commands, and writes nothing.
- It only probes known USB serial IDs, so it won't reset your Arduino or 3D printer. Use `--all-ports` to override.
- It explains the common failures: hold BOOT, port busy, Linux `dialout` group, wrong cable.

```
knob-flash                     menu
knob-flash identify            both chips + MACs (one plug flip)
knob-flash probe               flash rev_probe and show its report
knob-flash starter             flash knob_starter
knob-flash image s3 <file>     complete image (factory/backup); add --erase for a clean slate
knob-flash build <idf-dir>     an ESP-IDF build (uses build/flasher_args.json)
knob-flash monitor             S3 serial output
knob-flash backup <s3|esp32>
```

## For developers

### Building the binaries

CI (`.github/workflows/build.yml`) does everything on each push:

- runs the flasher tests;
- builds `rev_probe` and `knob_starter` with ESP-IDF 5.4 and merges them into `firmware/*.bin`;
- compiles `knob-flash` with `bun build --compile` for linux-x64/arm64, windows-x64 and darwin-x64/arm64,
  bundles the matching standalone esptool, and zips each target.

Push a tag (`git tag v1.0.0 && git push --tags`) to publish a GitHub Release with the zips.

Locally:

```
cd flasher
bun install
node scripts/release.mjs --targets linux-x64           # or: --offline (no Ink, no esptool download)
node --test test/flasher.test.mjs                      # 20 end-to-end tests on a simulated board
KNOB_CLI_BIN=../dist/linux-x64/knob-flash node --test test/flasher.test.mjs   # same, against the binary
```

To run from source without compiling, use `./flash.sh` (macOS/Linux) or `flash.cmd` (Windows). This needs Node 18+ and esptool.

### Firmware workflow

1. `knob-flash probe` (or `cd rev_probe && idf.py set-target esp32s3 build`, then `knob-flash build rev_probe`).
2. Paste the probe's block into `knob_starter/main/board_config.h`. It sets `BOARD_REV`, the knob mode and
   polarity, and the haptic enable/loop mode.
3. `cd knob_starter && idf.py set-target esp32s3 build`, then `knob-flash build knob_starter`.

The prebuilt `knob_starter.bin` uses the safe defaults (`BOARD_REV_UART_LINK`, knob polarity learned
at boot, haptics open-loop). Rebuild it after pasting the probe output.

### Display (ST77916) settings in `board_config.h`

| setting | default | what it does |
|---|---|---|
| `BOARD_LCD_TE_SYNC` | 1 | Starts every frame at the panel's V-blank pulse on GPIO48 (TEON 35h), so no tear line. Turns itself off with a log warning if no pulses arrive. |
| `BOARD_DISPLAY_SLEEP_S` | 30 | Backlight off + panel DISPOFF/SLPIN (~8 mA → ~0.03 mA for the panel) after this many idle seconds. Turning the knob or touching wakes it, and that first input only wakes. 0 = never. |
| `BOARD_LCD_EVEN_ALIGN` | 1 | Even-coordinate rounder from the vendor demo. The datasheet has no such rule, so try 0 and keep it if nothing glitches (it sends a bit less data). |
| `BOARD_SHOW_FPS` | 1 | Shows `fps`, `% of the screen sent per second` and `TE` on screen and in the log. **Long-press** the screen for a full-screen stress test. |

The init table also sets COLMOD to RGB565 explicitly; the panel's power-on default is 18-bit.
The QSPI clock stays at 40 MHz. The datasheet's 16 ns minimum write cycle caps it at about 62.5 MHz,
and the S3 can only divide 80 MHz, so 40 MHz is the fastest legal setting.

### Board revisions

Sources disagree about GPIO39/40/41. Your schematic (and the Bluetooth firmware on the ESP32) use 39/40 as
a UART link to the co-processor. The vendor audio demo and RostiMelk/knob use them as I2S to the PCM5100A
DAC. `rev_probe` measures which one your board has, using inputs and weak pulls only. `board_config.h`
then guards those pins at compile time for the selected revision.

### Hardware notes

- **Display:** ST77916, 360×360, QSPI (CS 14, CLK 13, D0–D3 15–18, RST 21, backlight 47).
- **Touch:** CST816 at 0x15. **Haptics:** DRV2605 at 0x5A. Both on I2C (SDA 11, SCL 12).
- **Knob:** A = 8, B = 7. One line pulses per direction (not quadrature). The same two lines also go to the ESP32.
- **PDM mic:** 45/46. **SD card:** CMD 3, CLK 4, D0–D3 = 5/6/42/2. **Battery ADC:** 1 (×2 divider).

## Status

- **Tested:**
  - the flasher (simulated board, including the compiled Linux binary);
  - knob decoders and probe analysis (host unit tests);
  - firmware syntax (stub headers).
- **Not yet tested:**
  - the firmware on a real board, or a real ESP-IDF build (CI does the first real build);
  - the Ink UI rendering;
  - the Windows/macOS binaries (built and smoke-tested by CI).
