# LVGL preview in the browser

`knob_starter`'s real UI and app logic (`ui.c`, `app.c`, `targets.c`) and its radar (`radar/`) running on LVGL 9.6 in WebAssembly, with a
model of what each frame costs on the ESP32-S3 so you can check a UI change against **60 fps**
before you flash it.

Open `web/index.html` over HTTP (`./serve.py`, which also relays the radar's traffic, or
`python3 -m http.server` in `web/`), or open `build/knob-preview.html` straight from disk after a
build (the wasm and the radar map are inlined).

- **Turn the knob:** drag the bezel ring, scroll, or use the arrow keys. On the room summary it
  goes through the rooms; on a device, same acceleration, end stops and limit flash as `main.c`.
- **Touch:** tap the screen to open the room's device, and again to go back. Hold it and the radial
  menu opens under the pointer: slide onto a device and let go, or onto Settings at the bottom
  (Wi-Fi & setup, display, USB drive, haptics, update, Debug). **Settings** and **Wake** do that for you.
- **Home Assistant via proxy:** connects a simulated Home Assistant with eleven devices in three
  rooms (a Hue living room with three lights and the scenes Relax, Read, Concentrate and
  Nightlight, a thermostat, three curtains with Open / Default / Closed presets, a blind, a
  speaker, a fan) that move at their own pace, so both dial values show. Open the lights or the
  curtains from the hold menu. It also has solar panels, a battery and a gas meter, for the Energy pages (menu,
  next to Settings).
- **Wi-Fi setup:** the first-boot QR screens. *Phone: save Wi-Fi* does what the setup page does.
- **Radar:** *Radar* in the hold menu (or the **Radar** button) opens the firmware's radar screen
  (`radar_web.c` does `radar.c`'s part) with the real `radar_map.bin`, around Abbenbroek. Turn to zoom, tap an
  aircraft or an airport's name, tap the card for more, hold and slide for the ring (**Layers**,
  **Position**: home or an airport, **Settings**: status, fps, zoom label, aircraft limit, and **Exit**). As the knob restarts into the radar and out of it, the page starts a new
  instance both ways, and loads the map only then.

  The **Traffic** select under the knob picks where the aircraft come from (changing it opens the
  radar again):
  - **Simulated** (the default; `radar_sim.c`): around whatever the scope is centred on, arrivals on
    a 3 degree final and departures on the runway most into a south-westerly wind at each large or
    medium airport, so the runways in use show; airliners and heavies at cruise, light aircraft and
    helicopters low down.
  - **adsb.lol**: real traffic, asked for every 10 s (less often after a failure) for the area on the scope, like the knob. adsb.lol
    sends no CORS headers, so a page can't read it itself: run `./serve.py` and open
    http://127.0.0.1:8000/ (it serves `web/` and relays the feed from `/feed`).
  - **airplanes.live**: real traffic straight from the page, with your API key (entered next to the
    select, kept in the browser's local storage).
  The radar's **Weather** layer (its Layers ring) shows RainViewer's real rain radar whatever the
  Traffic select says: the page fetches the tiles the scope needs (RainViewer allows it) and hands
  them to the firmware's own `radar_wxmap.c`.
- **Car states:** from the browser console, `haLines('K locked 0\nK door_fl 1')` sends lines as if
  Home Assistant did (the protocol's `K` and `T` lines), to see the car pages and cover in any state.
- **Redrawn areas** flash pink with *Show redrawn areas* (off by default): what LVGL invalidated and the device would send over QSPI.

## Same rendering as the device

The display driver in `port.c` copies `display.c`: 360×360 RGB565, two draw buffers of 36 lines,
the even-coordinate rounder, 16 ms refresh period, touch read every 20 ms. `lv_conf.h` mirrors
`knob_starter/sdkconfig.defaults`. So LVGL invalidates, splits and renders the same areas it does on the
S3, and the pixel and flush counts are the device's.

## The 60 fps estimate

Each refresh cycle on the device starts at the panel's V-blank (TE sync, ~60 Hz) and its pixels go
out over QSPI at 40 MHz × 4 lines = 20 MB/s:

    cycle ≈ pixels × 0.1 µs + flush calls × ~50 µs      full screen: 13.5 ms of 16.7 ms

A cycle over 16.7 ms misses a V-blank and that frame runs at 30 fps. Rendering overlaps the transfer
(two buffers), so the bus is the limit for fills, labels and arcs. **Not modelled:** CPU-heavy drawing
(shadows, opacity, gradients, image zoom/rotate), which can be slower than the bus on the S3. The
"render in this browser" number is a relative hint only.

**Calibrate it with your knob:** build the firmware with `BOARD_PROFILE 1`, copy
`profile/pNNNN.csv` off the SD card and load it with **Load device profile CSV**. The page fits
`render = a + b·pixels` and `bus = c·pixels + d·flushes` to the measured cycles and estimates each
cycle as `max(render, bus) + min(render, bus) / flushes` (the two draw buffers overlap rendering and
transfer). The fit is kept in the browser's local storage until you reset it.

What keeps a UI at 60 fps on this panel:
- Redraw small areas. A changing label redraws only its box; a moving full-screen background is the
  worst case (the stress test, ~13.5 ms: fits, with ~3 ms spare).
- Avoid animating many separate small areas at once: each flush costs command overhead.
- Keep shadows, opacity and gradients on static objects.

## Building

Needs only `clang` and `wasm-ld` with the wasm32 target (Ubuntu: `apt install clang lld`). No Emscripten.
`libc/` is the little C library it needs (`libm.c`: the radar's maths; `snprintf` formats `%f`
itself, as LVGL's own formatter doesn't without `LV_USE_FLOAT`, which the device doesn't set).
The build also writes `web/radar_map.bin`, and inlines it in `build/knob-preview.html`.

    ./build.sh                    # fetches LVGL v9.6.0 into .lvgl/ on the first run
    LVGL_DIR=/path/to/lvgl ./build.sh

`libc/` is a tiny freestanding libc: LVGL uses its own allocator, string functions and printf here
(the device uses the C library: `LV_USE_CLIB_*`). The device renders `RGB565_SWAPPED` for the
panel and the preview plain `RGB565` for the canvas: same pixels, other byte order. Rebuild after
changing `ui.c`. `web/knob.wasm` is not committed: build it, or take `knob-preview.html` from a
GitHub Release (tags build it).
