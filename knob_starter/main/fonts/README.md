# Fonts

LVGL fonts (4 bpp, uncompressed) made with `lv_font_conv` by `make_fonts.sh`. Run it again
after changing a size or a character range; it downloads the sources from npm.

| File | Source | Size | Used for |
|---|---|---|---|
| `jost_14.c` | Jost Regular | 14 | room names (spaced capitals), menu labels, status line |
| `jost_16.c` | Jost Regular | 16 | home rows, state lines, settings, setup texts |
| `jost_20.c` | Jost Regular | 20 | device name on the dial |
| `jost_medium_14.c` | Jost Medium | 14 | the menu label under the finger |
| `jost_light_26.c` | Jost Light | 26 | units next to the big numbers |
| `jost_light_44.c` | Jost Light | 44 | value in the middle of the menu |
| `jost_light_84.c` | Jost Light | 84 | the big numbers (digits, `.`, `-`, `°`, "Off") |
| `jost_light_64.c` | Jost Light | 64 | the car's battery under its picture (digits, `-`) |
| `icons_16.c` | Material Symbols Rounded 400 | 16 | Bluetooth, battery, charging |
| `icons_26.c` | Material Symbols Rounded 300 | 26 | menu icons, the chargers' bell |
| `icons_56.c` | Material Symbols Rounded 200 | 56 | USB drive screen, Wi-Fi, the car's lock |

The text fonts cover Latin-1 and Latin Extended-A (`jost_14`, `jost_16`, `jost_20`), so
device and room names from Home Assistant in most European languages show correctly.

## Licences

- **Jost** by indestructible type*, SIL Open Font License 1.1: `LICENSE-Jost.txt`.
- **Material Symbols** by Google, Apache License 2.0 from Google; the @fontsource package
  used here ships it under the SIL Open Font License 1.1: `LICENSE-MaterialSymbols.txt`.

Both allow embedding in firmware. The converted files are bitmaps of the originals and keep
their licences.
