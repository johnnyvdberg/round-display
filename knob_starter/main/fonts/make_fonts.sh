#!/bin/sh
# Regenerates the LVGL fonts in this folder. Needs node (npx) and network access to npm.
#   Jost                      @fontsource/jost 5.3.1                       SIL OFL 1.1
#   Material Symbols Rounded  @fontsource/material-symbols-rounded 5.3.12  SIL OFL 1.1 (as packaged)
set -e
cd "$(dirname "$0")"
OUT=$(pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
(cd "$TMP" && npm pack --silent @fontsource/jost@5.3.1 @fontsource/material-symbols-rounded@5.3.12 >/dev/null \
  && for f in *.tgz; do mkdir -p "${f%.tgz}" && tar -xzf "$f" -C "${f%.tgz}"; done)
J=$(echo "$TMP"/fontsource-jost-*/package/files)
M=$(echo "$TMP"/fontsource-material-symbols-rounded-*/package/files)

gen() {  # name size --font file -r ranges ...
  name=$1; size=$2; shift 2
  (cd "$TMP" && npx --yes lv_font_conv@1.5.3 --bpp 4 --size "$size" --format lvgl --no-compress \
    --lv-include lvgl.h --lv-font-name "$name" -o "$name.c" "$@")
  # keep the file names, not this machine's paths, in the header
  sed -e "s#$J/##g" -e "s#$M/##g" "$TMP/$name.c" > "$OUT/$name.c"
}

TEXT=0x20-0x7E,0xA0-0xFF,0x2013,0x2014,0x2022,0x2026,0x2212
for s in 14 16 20; do
  gen jost_$s $s --font "$J/jost-latin-400-normal.woff" -r $TEXT --font "$J/jost-latin-ext-400-normal.woff" -r 0x100-0x17F \
    --font "$M/material-symbols-rounded-latin-400-normal.woff" -r 0xe941=\>0x2192   # arrow_right_alt as the arrow
done
# the radar's labels: arrows (climbing, descending) from Material Symbols, put at U+2191, U+2193
gen jost_12 12 --font "$J/jost-latin-400-normal.woff" -r 0x20-0x7E,0xA9,0xB0,0xB7 \
  --font "$M/material-symbols-rounded-latin-500-normal.woff" -r 0xe5d8=\>0x2191,0xe5db=\>0x2193
gen jost_medium_14 14 --font "$J/jost-latin-500-normal.woff" -r 0x20-0x7E,0xB0
gen jost_light_26 26 --font "$J/jost-latin-300-normal.woff" -r 0x20-0x7E,0xA0-0xFF
gen jost_light_44 44 --font "$J/jost-latin-300-normal.woff" -r 0x20-0x7E,0xB0,0xB3
gen jost_light_84 84 --font "$J/jost-latin-300-normal.woff" -r 0x30-0x39,0x2E,0x2D,0x20,0xB0,0x4F,0x66
# the car's battery under its picture: digits and "-"
gen jost_light_64 64 --font "$J/jost-latin-300-normal.woff" -r 0x30-0x39,0x2D,0x20

# icons: bluetooth, battery_full, battery_charging_full, bolt, usb, wifi; the car's row: lock,
#        lock_open, device_thermostat, visibility (sentry), warning, ev_station (chargers)
gen icons_16 16 --font "$M/material-symbols-rounded-latin-400-normal.woff" -r 0xe1a7,0xe1a4,0xe1a3,0xea0b,0xe1e0,0xe63e \
  -r 0xe897,0xe898,0xe1ff,0xe8f4,0xe002,0xe56d
# menu: lightbulb, blinds, roller_shades, mode_fan, speaker, thermostat, settings, tune, home,
#       volume_up, power_settings_new, toggle_on; energy: bolt, solar_power, electric_meter,
#       battery_full; radar: radar, flight, flight_land, route, navigation, label, logout,
#       my_location, layers, info, speed, zoom_in; car: electric_car, notifications_active,
#       notifications_off, lock, lock_open (the doors' page); icons_56: usb, wifi, lock, lock_open
gen icons_26 26 --font "$M/material-symbols-rounded-latin-300-normal.woff" \
  -r 0xe0f0,0xe286,0xec12,0xf168,0xe32d,0xf076,0xe8b8,0xe429,0xe88a,0xe050,0xe8ac,0xe9f6,0xea0b,0xec0f,0xec1b,0xe1a4 \
  -r 0xf04e,0xe539,0xe904,0xeacd,0xe55d,0xe55c,0xe892,0xe9ba,0xe53b,0xe88e,0xe9e4,0xe8ff,0xeb1c,0xe7f7,0xe7f6 \
  -r 0xe897,0xe898
gen icons_56 56 --font "$M/material-symbols-rounded-latin-200-normal.woff" -r 0xe1e0,0xe63e,0xe897,0xe898
