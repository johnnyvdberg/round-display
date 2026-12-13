# round-display

Tools and firmware for the **Waveshare ESP32-S3-Knob-Touch-LCD-1.8** (also sold as the Guition
JC3636K518C): a 360×360 round touch display on a rotary knob, with haptics. The board has **two
chips**: an ESP32-S3 (display, knob, touch, haptics, Wi-Fi) and a classic ESP32 co-processor
(Bluetooth speaker + BLE remote).

| folder | what |
|---|---|
| `flasher/` | `knob-flash`: fool-proof flasher for **both** chips, shipped as one binary per OS |
| `rev_probe/` | ESP-IDF app that works out your board revision, knob type and haptic wiring, without driving any pin |
| `knob_starter/` | ESP-IDF app: room summaries, a radial menu and a round LVGL dial controlling Home Assistant devices over Bluetooth, knob with haptic detents, touch, Wi-Fi setup by QR code |
| `homeassistant/` | how to connect the knob to Home Assistant: the integration, or the ESPHome proxy package and automation blueprint (see its README) |
| `custom_components/round_knob/` | the Home Assistant integration: Bluetooth discovery, UI setup, any proxy, battery and status entities, messages, firmware updates |
| `preview/` | `knob_starter`'s LVGL UI and radar in the browser (WebAssembly), with a 60 fps budget check for the S3 |
| `coproc_sleep/` | ESP-IDF app for the classic ESP32 co-processor: deep sleep forever (battery saver) |
| `tools/batt-sd.mjs` | summarises the battery log the knob keeps on its SD card |
| `firmware/` | factory images for both chips (restore); releases add the knob's own builds |
| `tests/` | host tests of the knob's logic and the blueprint's templates (CI runs them) |
| `docs/COMPARISON.md` | how this compares to other projects for this board, and what was borrowed |

## For users: no installs

1. Download the zip for your OS from **Releases** (`knob-flash-<version>-windows-x64.zip`,
   `-darwin-arm64`, `-linux-x64`, …) and unzip it.
2. Run `knob-flash`. On Windows double-click `knob-flash.exe`. On macOS, run
   `xattr -dr com.apple.quarantine .` in that folder once.
3. Pick **Run the revision probe** and follow it. Then pick **Flash knob_starter**.

The zip contains the program (with its UI compiled in), Espressif's standalone `esptool`, and all
firmware images. You don't need Python, Node or ESP-IDF.

After that, newer releases install over Wi-Fi: *menu → Settings → Update* (see
[Updates over Wi-Fi](#updates-over-wi-fi)). Do the first USB flash of a release with update
support even if the knob already runs knob_starter: it changes the flash layout. Your settings stay.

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
knob-flash monitor [--log f]   S3 serial output (optionally saved to a file)
knob-flash console             type commands to knob_starter ("help" lists them)
knob-flash run "<cmd>" ...     run console commands and exit (--script f: one per line)
knob-flash test [name]         end-to-end tests of knob_starter on the knob (a few minutes)
knob-flash coproc-sleep        park the ESP32 co-processor (deep sleep, ~µA instead of ~20-40 mA)
knob-flash backup <s3|esp32>
knob-flash verify <file|all>   check a backup (checksums of bootloader, partition table, apps),
                               then compare it with its chip by MD5; --offline or "all" skips the chip
```

## For developers

### Building the binaries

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
esptool come straight from their GitHub releases.

Push a tag (`git tag v1.0.0 && git push --tags`) to publish a GitHub Release with the zips.

To run from source without compiling, use `./flash.sh` (macOS/Linux) or `flash.cmd` (Windows). This needs Node 18+ and esptool.

### Firmware workflow

1. `knob-flash probe` (or `cd rev_probe && idf.py set-target esp32s3 build`, then `knob-flash build rev_probe`).
2. Paste the probe's block into `knob_starter/main/board_config.h`. It sets `BOARD_REV`, the knob mode and
   polarity, and the haptic enable/loop mode.
3. `cd knob_starter && idf.py set-target esp32s3 build`, then `knob-flash build knob_starter`.

The `knob_starter.bin` in the releases uses the safe defaults (`BOARD_REV_UART_LINK`, knob polarity learned
at boot, haptics open-loop). Rebuild it after pasting the probe output.

### Updates over Wi-Fi

*Settings → Update* restarts the knob into update mode, a mode of its own like the radar: no
Bluetooth and no Home Assistant screens, so the download has the RAM. It joins the saved Wi-Fi
network and reads `version.json` from the repository's latest release
(`https://github.com/<repo>/releases/latest/download/version.json`, `KNOB_OTA_REPO` in menuconfig,
this repository by default). If that release is newer, it offers **Install**. Exit, or 5 minutes
without a tap, restarts into normal mode.

The engine is ESP-IDF's own `esp_https_ota` (TLS with ESP-IDF's certificate bundle, image checks,
writing the other slot); `main/ota.c` adds what makes it hard to get wrong:

- **Two app slots** (`partitions.csv`): the update goes into the one not running. A power cut, a
  lost connection or Exit at any moment leaves the knob as it was. A broken download is tried
  again twice.
- **Checked before it can boot.** The image must be `knob_starter` for the ESP32-S3, carry the
  release's version, and have the size given in `version.json`. Once it is written, the slot is
  read back and its SHA-256 compared with the release's. Only then does it become the slot to boot.
- **Undone if it can't run.** The bootloader starts a new version on trial
  (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`). It is kept after 30 s of running, or when it restarts
  on purpose after 5 s (opening the radar, say). A crash, watchdog or reset before that, and the next
  start runs the previous version again. The update screen then says that release failed to
  start here, and doesn't install it by itself again.
- **Only forward.** A dev build (anything but a `vX.Y.Z` tag, as `git describe` makes) can take
  the latest release. A knob running something newer than the latest release is left alone.
- **Not on a low battery** unless USB power is in.
- The download URL names the release's tag, not "latest", so a release published mid-download
  can't mix in. The request buffer fits GitHub's long signed download URLs.

**Publishing:** push a tag `vX.Y.Z`, or *Actions → build → Run workflow* on main with the version.
With Run workflow, don't push changes to `.github/workflows/` to main while it builds: GitHub then
refuses the workflow's own token the tag (the release job says so).
CI builds with that version (`KNOB_VERSION`), refuses a tag that isn't one, and adds
`knob_starter_app.bin` and `version.json` to the release. The repository must be public.

**Over USB:** knob-flash writes the app and also resets `otadata`, so the knob boots what was
flashed, whichever slot ran before. The console's `ota` shows both slots, their versions and
states; `ota check` and `ota install` restart into update mode (`install`: no question asked if
the release is newer).

An `sdkconfig` from before this change keeps rollback off; the build stops and asks you to delete
it.

### Display (ST77916) settings in `board_config.h`

| setting | default | what it does |
|---|---|---|
| `BOARD_LCD_TE_SYNC` | 1 | Starts every frame at the panel's V-blank pulse on GPIO48 (TEON 35h), so no tear line. Turns itself off with a log warning if no pulses arrive. |
| `BOARD_DISPLAY_SLEEP_S` | 30 | Backlight off + panel DISPOFF/SLPIN (~8 mA → ~0.03 mA for the panel) after this many idle seconds. Turning the knob or touching wakes it, and that first input only wakes. 0 = never. |
| `BOARD_LCD_EVEN_ALIGN` | 1 | Even-coordinate rounder from the vendor demo. The datasheet has no such rule, so try 0 and keep it if nothing glitches (it sends a bit less data). |
| `BOARD_SHOW_FPS` | 1 | Builds in the fps counter: `fps`, `% of the screen sent per second` and `TE`, on screen and once a second in the log, while *Settings → Debug → FPS counter* or *Stress test* is on (both off at every start). |

The init table also sets COLMOD to RGB565 explicitly; the panel's power-on default is 18-bit.
The QSPI clock stays at 40 MHz. The datasheet's 16 ns minimum write cycle caps it at about 62.5 MHz,
and the S3 can only divide 80 MHz, so 40 MHz is the fastest legal setting.

### Battery

The board has no fuel-gauge chip and no current sensor, only a voltage divider into the S3 ADC
(GPIO1). Voltage alone is a poor guide: it sags under load, stays high for half an hour after
charging, and hardly moves between 20 and 80 %. So `batt_est.c` doesn't read the % off the voltage,
nor count down from guessed currents. It runs a small Kalman filter over a model of the cell:
- **Charge, relaxation, curve offset:** the voltage is explained as rest voltage at the present charge
  + how far this cell sits from the curve − the sag under load − what is still relaxing. A finished
  charge pins the charge at 100 %, so the voltage settling afterwards isn't read as charge gone.
- **It learns the real draw:** the average current with the screen on and off, and the cell's
  resistance, are part of the state, corrected by every reading. Starting from the guesses in
  `board_config.h` they converge in about a day of normal use and are kept in NVS (no card needed).
- **Chargers:** USB from the S3's USB link; a wall charger (no data) from the voltage rising far
  above what discharging explains. Full when the charge voltage levels off at the top.
- **What's shown:** no jitter, and on battery it only goes down (except in the first 20 minutes after a start).
- **Warnings:** a low warning at 10 %, and the screen is forced off below 3.40 V at rest.
- **See it working:** the console's `info` shows the estimate ± its uncertainty, the learned currents
  and resistance, and how far the last reading was from the model.
- **Tested against a simulated cell** (`make -C tests/host sim`): other capacity, currents, resistance
  and curve than assumed, surface charge, ADC noise and glitches, starting on battery, on USB or on a
  wall charger. Across 21 cell/usage combinations the shown % stays within 6 % of the truth (rms
  0.5–2.7 %) and never goes up on battery, where the previous method was off by 6–9 % (up to 31 %
  after starting on USB) and moved up and down hundreds of times.

**It learns your cell from an SD card** (`BOARD_BATT_LEARN 1`, the default). Insert a FAT32 microSD card:
- Every discharge (unplug → plug in, or empty) is logged once a minute to `/battlog/sNNNN.csv`; `sessions.csv` lists them.
- After each discharge that started full, it refits the screen-on/screen-off currents (least squares) and the
  voltage → % curve for **your** cell (monotonic fit, blended with what it learnt before), and stores the model in NVS.
  `model.txt` on the card shows the current fit. A few full discharges get the curve to within ~2 %.
- Without a card it runs on the generic curve. Nothing leaves the device.

`node tools/batt-sd.mjs /path/to/card/battlog` summarises the sessions and the learnt model.
For an absolute reference, measure the battery with a multimeter once and set `BOARD_BATT_CAL = multimeter / shown`.

### Home Assistant

The knob controls Home Assistant devices (lights and their scenes, covers, fans, media players, climate, numbers)
over Bluetooth LE through an ESPHome Bluetooth proxy, grouped by their Home Assistant areas.
Setup is done from your phone: the knob shows a QR code for its own Wi-Fi on first boot, or later
from *menu → Settings → Wi-Fi & setup*, and then opens a setup page. See
[`homeassistant/README.md`](homeassistant/README.md).

On the knob (the screens carry no gesture hints; this is the whole vocabulary):
- **Home:** a summary of one room: its temperature if it has a thermostat (else how many devices
  are on) and a line per kind of device. No screen shows the room's name. Waking the screen
  comes back to the screen it showed (the menu, if open, is closed).
  **Turn:** the next room. **Tap:** the room's last-used device.
- **Device:** the dial. **Turn:** set it. **Tap:** back to the room.
- **Curtains** (a room's covers): one ring each, nested, the first outermost; a ring is lit as far
  as its cover is open. **Turn left:** all of them to the next more open preset (Closed →
  Default → Open), **right:** the next more closed one; the presets show in the gap at the
  bottom. **Tap a ring:** the knob moves that cover alone (left opens); **tap the middle:** back to
  all of them, and again to the room. The presets and the names come from Home Assistant.
  Nothing goes to Home Assistant until the knob rests for 0.4 s: a quick turn through Default to
  Open sends Open only.
- **Lights** (a room's lights, a Hue room for example): one ring, the room's brightness, lit from
  the left. **Turn:** dim or brighten all of them together; all the way left turns them off.
  **Tap the ring:** scenes. **Turn** one detent per scene, from Off (left) to the room's scenes,
  shown in the gap at the bottom; **tap the ring** again for brightness. **Tap the middle:** back
  to the room. The scenes are the room's `scene` entities in Home Assistant.
- **Energy** (in the menu, when Home Assistant sends energy sensors): three pages. **Turn**
  between them: the power flowing between the grid, solar, the battery and the house (dots run the
  way it goes, faster the more there is, like Home Assistant's energy page), what the house uses
  now, and what it used today; on the last two the ring shows where it came from. With a gas
  meter, a fourth page: gas today, the ring full at an average day this month. **Tap:** back
  to the room.
- **Long press** anywhere: the radial menu, the room's devices around the edge (7 at most) and
  Settings at the bottom. A room's lights are one item, *Lights*, and its covers one, *Curtains*. Keep the finger down, slide onto an item (a tick for each one, the
  middle shows its value) and let go. Let go in the middle to close it.
- **Radar** (in the menu, last before Settings): local air traffic. See [Radar](#radar) below.
- **Settings:** Wi-Fi & setup, display (brightness and rotation: tap one, turn the knob), USB drive, haptics, update, and
  *Debug* (fps counter, full-screen stress test, touch log; all off at every start). Turn the knob to light a row (it
  scrolls to the middle) and tap it; a finger scrolls the list too.
- **Status line** at the bottom: the Bluetooth icon (teal when Home Assistant is connected, grey
  when not, hidden when no proxy was ever paired) and the battery. Before Home Assistant sends a
  device list, the knob shows two demo rooms.
- **Look:** the housing is bright red, so the screen is black with warm whites and one cool
  accent, teal (`#5FD4CC`), the red's complement. Type is Jost, a geometric sans, light for the
  numbers; icons are Material Symbols Rounded. Both are converted in `main/fonts/`
  (`make_fonts.sh`, licences in `fonts/README.md`).

Wi-Fi is on only while the setup screen is open (10 minutes at most without a request). The setup
page needs the one-time token from the QR code, so only someone who can see the screen can change
settings. Done (or Skip) on that screen restarts the knob: once Wi-Fi has run,
lwIP's task (`tiT`) can't be stopped, and a restart gives its RAM back (settings are already in
flash). Leaving the screen from the console (`open home`, `wifi off`) doesn't restart, so tests can
cycle Wi-Fi.

### Radar

The Radar menu item restarts the knob into the radar, an app of its own; **Exit** (in its layer
menu) restarts it back. While it runs, the knob runs nothing else: no Bluetooth link to Home
Assistant (the radar doesn't use it), no Home Assistant screens. Its map, aircraft and screens are
allocated in PSRAM when it opens and are gone when it exits; it fetches nothing in the background,
and nothing at all while the screen is off. A crash in the radar boots back into normal mode.

Try it without a knob in the web preview (`preview/`): **Radar** opens the same screen. Its
**Traffic** select picks simulated traffic (the default), adsb.lol (through `preview/serve.py`: a
page can't read the feed directly) or airplanes.live (with an API key).

- **Scope:** centred on home or an airport, north up, at true range and bearing from the centre
  (azimuthal equidistant). Water is tinted, with the coast drawn along it; range rings and a
  compass round the edge. The range is at the top (with the airport's code when centred on one),
  the aircraft count and the age of the last answer at the bottom.
- **Turn:** zoom, 2.5 to 160 NM from the centre to the edge, four detents a doubling. The range
  shows big for a moment.
- **Aircraft:** symbols for light aircraft (and gliders, balloons, drones), airliners, heavies and
  helicopters, by the ADS-B emitter category, or the type when there is none. Teal: landing on
  or leaving a runway; warm white: below 10,000 ft; grey: above; coral: an emergency squawk
  (7500, 7600, 7700) or status; faint: on the ground. Dimmed after 20 s without a position, gone
  after 60 s. The last five positions trail as dots. A label (callsign, then hundreds of feet,
  climbing ↑ or descending ↓, and ground speed: `KLM1234` / `035↓ 168`) goes where it covers
  nothing else; the rest go without.
- **Tap an aircraft:** a card on the other half of the screen (callsign, type, operator; feet,
  knots, NM away) and its path. **Tap the card:** details: altitude, vertical speed, ground
  speed, airspeed and Mach, track, heading, the wind there (as reported, or from airspeed and
  heading against ground speed and track), squawk, range and bearing from you, how long ago.
  **Tap:** back. **Tap elsewhere:** the card goes.
- **Tap an airport** (its dot or its name; an aircraft within reach wins): a card with its code,
  name and distance from you, its runways, and the ones in use as seen from the traffic
  ("Landing 24 · Taking off 24"). When the map was baked around it, **Centre here** moves the
  scope there, as the list below does. **Tap the card:** it goes.
- **Long press:** the radar's ring, worked like the knob's own menu: keep the finger down and
  slide onto a segment (it lights, the middle says what it is), lift to pick it; lift in the
  middle for nothing. Exit at the bottom, then clockwise Layers, Position and Settings, each
  opening a ring of its own, worked by taps (or a hold and slide); a tap in the middle closes it.
  The knob doesn't zoom while a ring is open.
  - **Layers:** Airports (runways and names), Approaches (the runways in use, a 10 NM line out
    along the final approach), Paths (every aircraft's last 8 minutes), Vectors (where each will
    be in a minute), Labels. The ones that are on are tinted.
  - **Position:** Home and the airports the map was baked around (below); the one in use is
    tinted.
  - **Settings:** Status (the aircraft count and the age of the last answer at the bottom; an
    error or a stale feed shows whatever this says), FPS (frames a second under the range),
    Zoom (the range, big, for a moment while the knob zooms), and the aircraft limit: a tap
    goes 50, 100, 200, All. Past the limit the knob leaves out aircraft on the ground first,
    then light aircraft, helicopters, jets and heavies, the farthest first in each; the selected
    one, an emergency and traffic landing or taking off always stay. The status then says
    "50 of 61 aircraft".
  - Layers and settings are kept across restarts.
- **Centre:** home, Rotterdam The Hague, Schiphol, Antwerp, Eindhoven, Brussels, Ostend-Bruges, or
  London Heathrow, Gatwick, Stansted, Luton, City and Southend, from the Position ring. The scope,
  the feed's area and the water move there (each centre has its own baked
  water, so north stays up and ranges stay true); aircraft, their paths and the runways in use
  carry over. Home stays a dot where it is, and "from you" stays from home. The knob remembers the
  centre for next time.
- **Movement** between answers is dead reckoning: along the aircraft's turn at its reported turn
  rate (or the one from its last two tracks), at its ground speed. A new position isn't jumped
  to: over 8 s the aircraft goes from the path it was drawn on (as it moved then, straight on or
  round its turn) onto the new one, so neither where it is nor how fast it goes ever jumps. Each
  position's age counts from when the server made the answer (its `now`, put on the knob's clock
  by the quickest answer so far), not from when it came: answers take 0.1 to 2 s, never the same,
  which used to move every aircraft back and forth a little at every poll. The same report again
  moves nothing.
- **Tuned on real traffic:** `python3 tools/radar_record.py DIR` records adsb.lol answers at the
  knob's pace (every 10 s, backing off on a refusal); `make -C tests/host motion REC=DIR` replays
  them through the parser and model at 30 frames a second and scores what is drawn against the
  fixes that came later: the error, the correction at each fix, the drawn speed's wobble and the
  pixel steps backwards (`make ... motion-old` the same for the model as committed). On 12
  minutes around Abbenbroek (1,458 fixes), 5 NM range: the drawn speed's change in a second went
  from 1.4 px/s (p99) and 385 px/s at worst to 0.4 and 6, the median error from 1.0 px to 0.3.
- **Runways in use** are worked out from the traffic: an aircraft lined up within 15° of a
  runway, on its extended centreline (a funnel widening from 0.4 NM), within 12 NM, low enough for
  a ~3° path and not climbing is landing on it; one climbing out along it is leaving it. A
  runway stays in use for 10 minutes after its last one.
- **Home:** Home Assistant's `zone.home`, which the blueprint sends with each sync (`H <lat>
  <lon>`; older knobs skip the line). The setup page (*Radar*) can set another place instead.
- **Data:** traffic from [adsb.lol](https://adsb.lol/) (`/v2/point`, every 10 s, backing off to 10 min after a refusal (HTTP 429, honouring Retry-After), out to a little
  past the edge, public, no key), or [airplanes.live](https://airplanes.live/) when that fails
  twice (it now asks for an API key, which the knob doesn't have). The radar joins the saved Wi-Fi network itself (set it up on the setup screen first).
- **Memory:** in PSRAM: the background picture (360 x 360 RGB565, 253 KB), up to 600 aircraft with
  their paths (~330 KB), the answer (up to 1.5 MB, usually 100-400 KB), the 144 pre-rotated
  symbols, the airport, runway and centre tables, the fetch task's stack and mbedTLS's buffers
  (`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC`; nothing else uses TLS). Internal RAM keeps what the
  screen needs fast: LVGL's draw buffers.
- **Drawing:** the background (water, rings, compass, runways, approaches, paths, history dots)
  is a picture drawn by `radar_gfx.c` on a zoom, a layer change or an answer. Over it, one object
  draws the aircraft. A 50 ms timer moves them and invalidates only the small boxes of those that
  moved a whole pixel or turned to the next of 36 pre-rotated symbols, so a frame redraws a few
  small areas, not the scope. See "Speed and memory" for what keeps that true in busy traffic.

**The map** (`main/radar/radar_map.bin`, ~1.5 MB in flash) is made by `tools/make_radar_map.py`
for home, Abbenbroek by default, and the airports in `--centres` (the list above): airports and
runways from OurAirports (public domain), large and medium ones within 175 NM of any centre and
small fields near home or within 60 NM of an airport centre; and the water (sea, rivers, lakes,
docks) from [OpenFreeMap](https://openfreemap.org/)'s vector tiles of OpenStreetMap. Each zoom
level takes the tiles of the matching tile zoom, so its water is already simplified for its
scale; the bake fetches about 500 tiles (kept for the next run) and takes a few minutes. The water
isn't drawn on the knob: for each centre, each of the 25 zoom levels is a picture baked by the
tool in that centre's own projection, generalized for its scale (specks of water and land under 12
pixels left out, strips of land and channels under a pixel wide closed or dropped, so the delta
stays legible), with 4 shades of water and of coast, run-length coded (about 130 KB a centre).
Airport names longer than the map's 24 bytes lose "Airport", "International" and the like, then
whole words from the end. On
the knob a zoom or a new centre unpacks one into the background. For another home or other
airports, run the tool with `--lat` and `--lon` and `--centres EHAM,EGLL=Heathrow,...`
(`--preview DIR` writes every level as a PNG) and build again; a home away from the map's moves
the water with it, and far away there is none.

Map data © [OpenMapTiles](https://openmaptiles.org/) ©
[OpenStreetMap](https://www.openstreetmap.org/copyright) contributors (ODbL), served by
OpenFreeMap, shown on the radar's loading screen; airports from
[OurAirports](https://ourairports.com/data/).

### USB drive mode (SD card on your computer)

`BOARD_USB_DISK 1` (default) lets the knob show its SD card to a computer as a USB stick, so you can read the
battery logs or drop files on it without taking the card out. It's in *menu → Settings → USB drive*, or hook it to your own button:

```c
static void usb_btn_cb(lv_event_t *e) { ui_open_usb_drive(); }
lv_obj_add_event_cb(btn, usb_btn_cb, LV_EVENT_CLICKED, NULL);
```

`ui_open_usb_drive()` switches over and shows a screen with the state and a **Done** button. Eject the drive on the
computer, then tap Done; the knob restarts. `usbdisk.h` has the bare API (start, state, finish) for your own screen.

- The card belongs to the firmware or to the computer, never both: battery logging stops while it's on the computer.
  The card is passed through as raw sectors and is **never formatted**.
- The S3 has one USB port. While the drive is shown, its USB-Serial/JTAG console is off, so `knob-flash` and
  `monitor` can't see the S3 until Done. To flash anyway, hold BOOT while plugging in.
- No drive on the computer? Flip the USB-C plug (it selects the chip). Full-speed USB, about 1 MB/s.
- Try the screen in the browser: `preview/`, **USB drive** button.

### What the SD card is for

A FAT32 microSD card is optional; everything runs without one. With one in:
- **Battery learning** (`/battlog/`): discharge logs and the fitted model for your cell (see Battery).
- **Display profiling** (`/profile/`, `BOARD_PROFILE 1`): per-frame timing for calibrating the web preview (below).
- **Your own files:** `sdcard.h` mounts the card at `/sdcard`, so plain `fopen`/`fprintf` work. Good uses are
  settings or presets as text files, images and fonts for LVGL (enable an LVGL file system driver such as
  `LV_USE_FS_STDIO` and load from `/sdcard`), and event logs. Open, append, close: a pulled card or flat battery then
  costs at most the last line.
- **Getting files on and off:** USB drive mode (above), or take the card out.

### Serial console and end-to-end tests (`BOARD_CONSOLE`)

knob_starter has a command line on its USB port (`main/console.c`, on unless `BOARD_CONSOLE 0`;
4 KB stack in internal RAM; measured peak 3.4 KB, see `tasks`). It acts like a person and reports what the firmware sees:

- **input:** `knob 5`, `knob -3 40` (detents, ms apart), `tap [x y]`, `press [x y] [ms]` (800 ms
  opens the menu), `hold` (the same without waiting), `swipe x1 y1 x2 y2 [ms]`, `wake`, `sleep`;
- **screens:** `open home|menu|energy|covers|lights|device N|settings|wifi|radar` (`radar`
  restarts into it), `view`;
- **radar:** `radar` (loading or scope, zoom, range, centre, aircraft, age of the last poll, what
  is selected, what is open over the scope, the layers, where Centre here is, the loading rows),
  `radar ac` and `radar apt` (the aircraft and the airport names on the scope, with where they
  are drawn, so a script can tap them);
- **state:** `info`, `settings`, `mem` (internal/DMA/PSRAM heap, LVGL stack left), `tasks`;
- **profiling:** `top [ms]` (CPU % per task), `perf [ms]` (fps, pixels, LVGL/app/idle CPU),
  `stress on|off`, `refr [full] [n]` (time one redraw), `bench <n> <command>`, and `lvprof start|stop`
  (LVGL's built-in profiler, when built with `CONFIG_LV_USE_PROFILER_BUILTIN`; see "Speed and memory");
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
the Layers ring; redraw cost (`refr full`, `perf` with traffic moving close in); sleep and wake;
and Exit, which restarts back. Any panic, assert or watchdog in the log fails the test that was
running, and a reboot during the suite fails it too (the radar's own restarts excepted). Tests
that need Home Assistant data are skipped without it, and the radar's without Wi-Fi or traffic. `--verbose` shows a failed test's commands and answers,
`--json f` saves the results.

### Display profiling (`BOARD_PROFILE`)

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

### Power

`power.c` and the "power" section of `board_config.h`. Each step has its own switch, so it can be
measured on its own and turned off if it breaks something.

| switch | default | what it does |
|---|---|---|
| `BOARD_PM_ENABLE` | 1 | Dynamic frequency: 240 MHz only inside `lv_timer_handler()`, `BOARD_PM_MIN_MHZ` (80) otherwise. |
| `BOARD_PM_LIGHT_SLEEP` | 1 | Screen off: automatic light sleep whenever every task waits. The 1 kHz knob timer stops; a level change on GPIO8/7 wakes the chip. |
| `BOARD_TOUCH_INT_WAKE` | 1 | Screen off: wake on the CST816's INT line (GPIO9) instead of polling it over I2C every 100 ms. Its deep-sleep command isn't used: leaving it needs TP_RST, which we don't drive. |
| `BOARD_SLEEP_POLL_MS` | 60000 | Screen off: the app task otherwise only wakes for the knob, touch, a line from Home Assistant or the link going up or down, and every 100 ms while something waits to be sent. |
| `BOARD_BATT_REST_SAMPLE_S` | 60 | Screen off: battery reading interval (was 10 s). |
| `BOARD_BLE_SLEEP_LATENCY` | 9 | Screen off: BLE slave latency on the 0.5–1 s interval, so the radio wakes about every 10 s while Home Assistant pushes nothing (22 s supervision timeout). |
| `BOARD_BACKLIGHT_DUTY` / `BOARD_DIM_AFTER_S` | 200 / 15 | Dimmer default backlight, and a dim step (`BOARD_BACKLIGHT_DIM_DUTY`) before the screen turns off. |
| `BOARD_COPRO_EN_DRIVE` | 0 | Hold the classic ESP32 in reset with GPIO41 (→ R65 → ESP32_EN). Only if `rev_probe` printed `GPIO41 -> ESP32_EN: connected`; it then also prints the line to paste. While held, the ESP32 can't be flashed. `knob-flash coproc-sleep` gets the same saving without the wiring. |
| `BOARD_HAPTIC_EN_DRIVE` | from `rev_probe` | If set, the DRV2605 is also shut down (EN low) while the screen is off; otherwise it idles in standby (~4 µA) as before. |

In `sdkconfig.defaults`: `CONFIG_PM_ENABLE`, `CONFIG_FREERTOS_USE_TICKLESS_IDLE`, and BLE controller
modem sleep with the **main crystal** as its sleep clock (kept powered in light sleep). The board has
no 32 kHz crystal (GPIO15/16 are LCD data lines), and the internal RC is too inaccurate for a BLE
connection. `CONFIG_USJ_NO_AUTO_LS_ON_CONNECTION` keeps light sleep off while a computer is on the
S3's USB port, so the console and `knob-flash monitor` keep working; on battery it doesn't block.
USB drive mode holds its own lock. While the screen is off, the backlight's LEDC channel is stopped
(output low, timer paused) and the panel's TE interrupt is off.

**Panel in light sleep.** `CONFIG_PM_SLP_DISABLE_GPIO` turns every pad off in light sleep, which left
the panel's CS and reset lines floating. After a restart out of light sleep the panel was once
found back in its power-on state: white noise on screen, touch still working. The LCD's CS and
reset now stay driven in sleep (`gpio_sleep_sel_dis`), and the firmware reads the panel's status
registers back at start and on wake (no polling while the screen is on). If the init table has been
lost (signal mode or power mode register wrong), it sends it again and logs `panel lost its
settings`. `lcd regs` shows the count; the e2e suite tests it with `lcd swreset`.

**Deep sleep** (setup page, "Deep sleep after", default never): after that many hours with the screen
off, the knob deep-sleeps with EXT1 wake on the knob lines. Home Assistant shows it unavailable until
it is turned; it then boots, reconnects and sends `sync`.

The SD card stays mounted while asleep: battery learning appends a line every minute during a
discharge, and the SDMMC host already stops the card clock when idle.

**Measuring.** USB meter on the battery lead (not on USB: USB power keeps light sleep off), screen
off, BLE connected, for a few minutes per step. Then turn switches on one at a time in this order:
`BOARD_COPRO_EN_DRIVE` (or `coproc-sleep`), `BOARD_PM_ENABLE`, `BOARD_PM_LIGHT_SLEEP`,
`BOARD_TOUCH_INT_WAKE`, `BOARD_BLE_SLEEP_LATENCY`. The boot log prints the power configuration
(`power:` lines), and the first screen-off says whether touch wake was armed. Put the results into
`BOARD_BATT_MA_SCREEN_ON/OFF`.

### Speed and memory: cache, flash mode, LVGL in IRAM

Measured with the serial console (`knob-flash run "refr full 5" "perf 3000" "stress on" ...`):

| | before | now |
|---|---|---|
| Home, full redraw (`refr full`) | ~42 ms | 16 ms |
| Energy, full redraw | ~47 ms | 23 ms |
| Full-screen animation (`stress on`) | 20 fps | 45 fps |
| Energy flow page | 23–25 fps, ~60 % of a core | 29 fps (its 30 fps tick), 34 % |
| Internal RAM free at home / Wi-Fi setup open | ~60 KB / ~12 KB | ~75 KB / ~13 KB |

What did it, in order of effect (LVGL's own profiler, `CONFIG_LV_USE_PROFILER_BUILTIN` and the
`lvprof start|stop` console command, showed time spread thinly over every widget drawn, with gaps
between calls: code waiting on flash):

- **32 KB instruction cache** (`CONFIG_ESP32S3_INSTRUCTION_CACHE_32KB`, default 16). LVGL's
  per-widget code (events, style lookups, layers) didn't fit in 16 KB. Costs 16 KB of internal RAM.
- **Quad I/O flash** (`CONFIG_ESPTOOLPY_FLASHMODE_QIO`; the vendor demo uses DIO). The W25Q128 does
  QIO, and each cache refill then takes half as long. The image header still says `dio`: the
  bootloader switches. A flash chip without QIO would not boot; USB download mode still reflashes.
- **Less LVGL in IRAM.** `LV_ATTRIBUTE_FAST_MEM_USE_IRAM` puts ~110 KB of LVGL into IRAM and the
  link fails (`dangerous relocation: j: cannot encode xt_debugexception`, a branch-range limit in
  the exception vectors). `main/lvgl_fast.lf` maps only the per-pixel loops (~14 KB): the
  solid-colour RGB565_SWAPPED blender, fill, line, arc, border and masks. Image blenders, glyph
  drawing and `lv_area` helpers used to be there too (~34 KB in all); with the bigger cache they are
  as fast from flash, and the 20 KB is heap again. All of `lvgl_fast.lf` off: full-screen redraws
  get ~50 % slower. Switch: `BOARD_LVGL_FAST_IRAM` in menuconfig ("knob_starter").
- **V-blank wait only for small frames** (`BOARD_LCD_TE_MAX_PX`, a third of the screen). Syncing to
  TE avoids tearing only if the frame is sent within one panel refresh; a full frame takes longer
  than that, so it now starts at once instead of waiting up to 16 ms.
- **Energy flow page**: draws only the paths and dots that touch the area LVGL is redrawing (each
  moving dot is its own small area).

Not used: `CONFIG_{FREERTOS,HEAP,RINGBUF}_PLACE_FUNCTIONS_INTO_FLASH` would free another 16.5 KB,
but the BT controller's IRAM interrupt calls into them while NVS writes have the flash cache off.
`BT_CTRL_RUN_IN_FLASH_ONLY` doesn't exist for the S3 in IDF 5.4. Rendering on both cores
(`LV_USE_OS` + `LV_DRAW_SW_DRAW_UNIT_CNT 2`) would speed up full-screen frames further but puts an
8 KB draw-thread stack per core in internal RAM, which the Wi-Fi setup page can't spare.

The two draw buffers are `BOARD_LCD_BUF_LINES` (36) lines each, in internal DMA RAM. The boot log and
the fps line print the internal RAM left (`int free/min`); keep the minimum above ~10 KB with the
Wi-Fi setup page open (`knob-flash test wifi`) before raising it.

**Stacks in PSRAM.** Any flash access, an NVS read included, turns the cache off, and a task whose
stack is in PSRAM can't run then: ESP-IDF asserts. The app and LVGL tasks keep internal stacks.
The setup page's web server (12 KB) and DNS server (4 KB) run on PSRAM stacks, which saves 12 KB of
internal RAM while the page is open; so does the radar's fetch task. Code those tasks call that
touches flash (`settings_put`, the saved network, the trusted proxies) goes through
`flash_safe_run()` (`main/flash_safe.h`). On an internal stack it runs straight away; otherwise a
short-lived helper task with an internal stack runs it. The functions that touch flash do this
themselves, so a new caller can't get it wrong. `wifi selftest` (part of `knob-flash test`) sends
the page's requests to the knob itself. It checks that both stacks are in PSRAM and that the NVS
work was handed off. A handler that touched flash itself would restart the knob there.

**The radar** follows LVGL's own advice on what costs: redraw only what changed, keep the number
of dirty areas small, and draw nothing that can't be seen. `make -C tests/host ui` runs its screen
with LVGL on the PC and counts what each frame hands the display, with traffic moving:

| per frame, 3 s of traffic | before | now |
|---|---|---|
| 20 NM, 40 aircraft | 2.4 % of the screen | 2.4 % |
| 2.5 NM, 80 aircraft (a busy airport close in) | 49 %, 25 of 60 frames the whole screen | 15 %, none |
| 2.5 NM, 150 aircraft | 100 %, every frame | 25 %, none |
| a ring or details open | the boxes under it, every frame | nothing (1 frame a second: the age) |

- **Dirty areas:** LVGL keeps 32 a frame and past that redraws the whole screen. Each moving
  aircraft used to add two (where it was, where it is): 16 of them moving in one tick was enough.
  Now each adds one (both boxes as one), and the tick hands LVGL at most 28: boxes merge when
  that is no bigger (LVGL's own rule), and past 28 a box goes into the one it grows least.
- **Nothing under an overlay:** while the details or a ring is open,
  the scope stops moving aircraft; they move on from where they are when it closes.
- **Opaque cards:** the aircraft and airport cards and the rings are fully opaque
  (they were 94-95 %, which looked the same), so LVGL starts drawing at them and skips the scope
  under them.
- **No needless redraw:** a tap that changes no selection no longer redraws the background
  picture; airport positions are worked out once a zoom or centre, not in every draw call.

To compare render times, build with `BOARD_PROFILE 1` (a per-frame CSV on the SD card and a
`profile:` log line with pixels, flushes, CPU and bus time per frame), or time one redraw with the
console's `refr [full] [n]`.

### Co-processor

The classic ESP32 runs Waveshare's Bluetooth speaker / BLE remote firmware, estimated at 20–40 mA all
the time. If you don't need that, `knob-flash coproc-sleep` replaces it with `coproc_sleep` (or, on boards
where R65 is fitted, see `BOARD_COPRO_EN_DRIVE` under Power). That app
puts the chip's shared pins into a harmless state and deep-sleeps until the next reset. The flasher backs
up the chip first, and the stock firmware comes back with *Restore ESP32 co-processor*.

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
