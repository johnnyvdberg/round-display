# How this repo compares to other projects for this board

Compared against the Waveshare demo package, [RostiMelk/knob](https://github.com/RostiMelk/knob)
(ESP-IDF, the most complete open-source firmware), [Sandjab/Waveshare-Knob](https://github.com/Sandjab/Waveshare-Knob)
(PlatformIO + PowerShell flashing) and the ESPHome configs for the identical Guition JC3636K518C.
Read in December 2026.

## Flashing

| | Waveshare | RostiMelk `flash.sh` | Sandjab `build.ps1` | **this repo `knob-flash`** |
|---|---|---|---|---|
| Install needed | Flash Download Tool (Windows) | ESP-IDF | PlatformIO + Python | **none** (single binary, esptool bundled) |
| OS | Windows | macOS / Linux | Windows | Windows / macOS / Linux, x64 + ARM |
| Which chip is connected | user picks in a dialog | `chip_id` grep, S3 only | USB VID:PID | `flash-id` read-only identify + USB ID filter |
| Wrong USB-C orientation | not handled | "flip and re-run" | "flip the cable" | guided flip, keeps polling, **no re-run** |
| Flash the co-processor | yes, manually | no | no | yes, gated + confirmation |
| Backup before write | no | no | no | **full-flash backup per chip MAC, mandatory** |
| Image matches chip | no | n/a (builds itself) | no | **header check: chip id, complete vs app-only, size** |
| Verification | tool default | idf.py default | esptool default | requires MD5 "Hash of data verified" for every region |
| Unrelated serial devices | — | probes every `/dev/cu.usb*` | — | only known USB IDs unless `--all-ports` |
| Linux permissions | — | — | — | detects and prints the `dialout` fix |
| Serial monitor | separate tool | idf.py monitor | PlatformIO | built in, never toggles DTR/RTS |
| Tests | — | — | — | 20 end-to-end tests on a simulated board, also run against the compiled binary |

## Firmware baseline

| topic | Waveshare demo | RostiMelk/knob | **this repo** |
|---|---|---|---|
| Board revisions | two silently conflicting layouts (audio demo vs schematic) | assumes S3 drives the DAC on 39/40/41 | `rev_probe` measures it; `BOARD_REV` switch; compile-time pin guard per revision |
| Knob decoding | "bidi switch", 3 ms poll, counts on rising edge | same idea, 3 ms poll, atomic step counter | 1 ms poll, counts at pulse **end for either polarity** (rest level learned or from probe), plus a quadrature mode; queue with `dt` for acceleration |
| Haptics | ERM open loop, effects played straight from callers | device reset, ERM closed loop (RATED_V 0x53, OD_CLAMP 0x89), unsynchronised I2C writes from any task | device reset, open loop (vendor) or closed loop (RostiMelk values) via `BOARD_HAPTIC_CLOSED_LOOP`; one task owns I2C, 1-slot mailbox coalesces fast spins, auto standby |
| HAPTIC_EN (GPIO38) | never driven | never driven | probe determines wiring with pulls only; driven only if proven safe |
| Display | SH8601 driver + ST77916 init, LVGL 8 | `esp_lcd_st77916`, 50 MHz, LVGL 9 + esp_lvgl_port | SH8601 driver + vendor init (known good), LVGL 9.6; **backlight held off until the first frame** (RostiMelk's "power-up noise" gotcha) |
| Audio | demo on 39/40/41 | 39/40/41 → PCM5100A | `audio.c` only on `BOARD_REV_S3_I2S`, no-op otherwise |

## What we took from the others

- **RostiMelk:** DRV2605 device reset at init, closed-loop ERM preset, the "panel RAM holds noise at power-up" fix, and confirmation that the knob is per-direction pulses (not quadrature).
- **Sandjab:** VID:PID detection (`303A:1001` = S3, `1A86:7523` = CH340 on the co-processor side), and the note that a port error right after flashing is normal USB re-enumeration.
- **Home Assistant community:** flipping the USB-C plug selects the chip (CH445P analog switch).

## Still worth borrowing later

- RostiMelk's `esp_lcd_st77916` + 50 MHz QSPI + LVGL 9 port (faster) once the base works on your board.
- RostiMelk's `esp_event` bus between modules, if the app grows.
