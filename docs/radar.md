# Radar

The Radar cover on home (or the menu item) restarts the knob into the radar, an app of its own;
**Exit** (in its layer menu) restarts it back, onto the Radar cover. It opens on the cover's
picture and shows the scope as soon as the map is in, the status line saying what it is doing
(*Joining Wi-Fi*, *Asking for traffic*) until the first answer; the Wi-Fi, Map and Traffic rows come up only when one of them fails before then (after
it, trouble shows in the status line). While it runs, the knob runs nothing else: no Bluetooth link to Home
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
- **Aircraft:** fourteen symbols, by the ICAO type designator when it is one the radar knows,
  else by the ADS-B emitter category, else by speed and height: light aircraft, light twins
  (King Air, Seneca), turboprop airliners (ATR, Dash 8; engines ahead of a straight wing),
  business jets and rear-engined jets (CRJ, ERJ 145, MD-80, Fokker; a T-tail), narrowbodies,
  widebody twins, four-engined aircraft (747, A380, A340, C-130), fast jets (F-16, F-35,
  Typhoon; a delta), helicopters, gliders, balloons, drones and vehicles on the airport. Teal: landing on
  or leaving a runway; warm white: below 10,000 ft; grey: above; coral: an emergency squawk
  (7500, 7600, 7700) or status; faint: on the ground. Dimmed after 20 s without a position, gone
  after 60 s. The last five positions trail as dots. A label (callsign, then hundreds of feet,
  climbing ↑ or descending ↓, and ground speed: `KLM1234` / `035↓ 168`) goes where it covers
  nothing else; the rest go without.
- **Tap an aircraft:** a card on the other half of the screen (callsign and registration, the type
  spelt out, operator; feet and knots) and its path. The feed sends only the type's ICAO
  designator (`B738`); the card names it ("Boeing 737-800") from a table of ~370 types in
  `radar_types.c`, and shows the designator only for one it doesn't know. The operator, which
  that feed doesn't send either, comes from the callsign: three letters and a flight number
  (`KLM43Y`) are an airline's ICAO designator, named from ~190 airlines, cargo, business and air
  force operators in `radar_airlines.c` (registrations used as callsigns, `PHBXA`, aren't taken
  for one). With Wi-Fi, a photo
  of the aircraft comes beside the names a moment later, with its photographer (see *Photos*). **Tap the card:** details: altitude, vertical speed, ground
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
    be in a minute), Labels, Weather (the rain radar, below). The ones that are on are tinted.
  - **Position:** Home and the airports the map was baked around (below); the one in use is
    tinted.
  - **Settings:** Status (the aircraft count and the age of the last answer at the bottom; an
    error or a stale feed shows whatever this says), FPS (under the range: frames a second, frame time, LVGL load, and the background drawn on core 0;
    see [reading it](performance.md#reading-the-fps-counter)),
    Zoom (the range, big, for a moment while the knob zooms), and the aircraft limit: a tap
    goes 50, 100, 200, All. Past the limit the knob leaves out aircraft on the ground first,
    then light aircraft, helicopters, jets and heavies, the farthest first in each; the selected
    one, an emergency and traffic landing or taking off always stay. The status then says
    "50 of 61 aircraft". Then two for how smoothly aircraft move: **Motion**, a tap goes 20, 30,
    60 moves a second (the scope's timer; the display sends at most 60 frames a second), and
    **Fine**: aircraft drawn at quarter pixels, their symbols turning in 5 degree steps (off:
    whole pixels, 10 degrees). At 20 NM an airliner crosses a pixel about once a second, so with
    Fine off it steps; with it on it glides. Both cost drawing time (see
    [performance.md](performance.md#the-radar)); the knob starts at 60 and Fine.
  - Layers and settings are kept across restarts.
- **Centre:** home, Rotterdam The Hague, Schiphol, Antwerp, Eindhoven, Brussels, Ostend-Bruges, or
  London Heathrow, Gatwick, Stansted, Luton, City and Southend, from the Position ring. The scope,
  the feed's area and the water move there (each centre has its own baked
  water, so north stays up and ranges stay true); aircraft, their paths and the runways in use
  carry over. Home stays a dot where it is, and "from you" stays from home. The knob remembers the
  centre for next time.
- **Weather** (the Layers ring): rain and snow from [RainViewer](https://www.rainviewer.com/)'s
  radar mosaic, under the aircraft, runways and rings, over the water. Blue to yellow and red for
  rain, light to heavy; beige for snow. The line over the status says whose it is and how old
  ("RainViewer · 7 min": a new picture comes every 10 minutes, a few minutes after its time), or
  why there is none. `radar_wx.c` asks RainViewer which pictures there are every 5 minutes, then
  fetches the newest one's tiles the scope needs: 256 px PNGs in Web Mercator, at the tile zoom
  whose pixel is nearest the screen's (zoom 7 at most on RainViewer's free plan, about 0.4 NM a
  pixel here, so close in a pixel of rain covers several of the screen's: they are blended,
  not blocky), 1 to 9 tiles of a few KB over one kept-alive connection. stb_image decodes them,
  their colours go into one indexed grid (`radar_wxmap.c`, up to 3 x 3 tiles), and the
  background draws it in the scope's own projection: worked out exactly every 8 pixels, linear
  between, inside the round screen only. It is most of a background's work, so a zoom or a new
  centre, drawn at once, leaves it out: the background task draws it all again straight after,
  and the rain follows a moment later. The task keeps its water and rain while they stay the
  same (the rain changes every 10 minutes, the paths every poll): a poll copies them and draws
  only its paths, rings and runways over them. A zoom or a new centre fetches only tiles it hasn't
  got. Nothing at all while the layer is off (not even the memory) or the screen is; after a
  failure it waits a minute, doubling to 10. In the web preview the page fetches the same tiles
  (RainViewer sends CORS headers).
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
- **Photos** (`radar_photo.c`): when an aircraft is tapped, and only then, its photo is asked of
  [planespotters.net](https://www.planespotters.net/)'s API (by ICAO address, else registration;
  at most one question every 1.5 s, quiet for 5 minutes after a refusal). The thumbnail
  (a progressive JPEG, 200 x 133) is decoded by stb_image (`radar_stb.c`), halved and kept on the
  SD card as ready RGB565 (`/radar/4c/4ca7b5.rgb`, ~13 KB each), so a photo seen before is one
  file read: no network, no decoding. The last 12 also stay in PSRAM (all there is without a
  card). All of it runs in a task of its own at the lowest priority, on the core LVGL doesn't
  draw on; the UI only copies the finished picture into the card. Aircraft without a photo are
  remembered until the radar exits. Its User-Agent carries a contact address, as planespotters
  asks (`CONTACT` in `radar_photo.c`).
- **Data:** traffic from [adsb.lol](https://adsb.lol/) (`/v2/point`, every 10 s, backing off to 10 min after a refusal (HTTP 429, honouring Retry-After), out to a little
  past the edge, public, no key), or [airplanes.live](https://airplanes.live/) when that fails
  twice (it now asks for an API key, which the knob doesn't have). The radar joins the saved Wi-Fi network itself (set it up on the setup screen first).
- **Memory:** in PSRAM: the background picture (360 x 360 RGB565, 253 KB), up to 600 aircraft with
  their paths (~330 KB), the answer (up to 1.5 MB, usually 100-400 KB), the pre-rotated
  symbols (72 a kind, 18 KB; a kind's memory comes when the first of it flies by), the airport, runway and centre tables, the fetch task's stack and mbedTLS's buffers
  (`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC`; only the feed and the photos use TLS), and the photos' (12 kept, ~160 KB;
  ~350 KB more while one is decoded), the rain radar's two grids (~600 KB each, from the first
  time the Weather layer is on; ~300 KB more while a tile is decoded) and the background task's copy
  of the water and rain (253 KB, from the first rain it draws), the symbols' fine masks
  (36 KB a kind), each aircraft's own Fine sprite (~170 KB) and where each one is this frame,
  by bands of the screen (~38 KB). Internal RAM keeps what the
  screen needs fast: LVGL's draw buffers.
- **Drawing:** the background (water, rain, rings, compass, runways, approaches, paths, history dots)
  is a picture drawn by `radar_gfx.c` on a zoom, a layer change or an answer. After an answer, a
  tap or a layer change it is drawn off the display lock, in a task of its own on core 0, from a
  snapshot (see [performance.md](performance.md#off-the-drawing-core)); a zoom or a new centre
  draws it at once, so the water and the aircraft change scale together. Over it, one object
  draws the aircraft. A timer (Settings > Motion: every 50, 33 or 16 ms) moves them and
  invalidates only the small boxes of those that moved (a whole pixel, or a quarter of one with
  Fine) or turned to the next symbol, so a frame redraws a few small areas, not the scope. The
  symbols are made when first drawn, 72 a kind (every 5 degrees), each from a mask sampled 4 x 4
  a pixel; with Fine each aircraft gets its own sprite from that mask, moved by its quarter
  pixels, made again only when that changes. The symbols are written straight into LVGL's
  buffer, not drawn as images one by one. See [performance.md](performance.md#the-radar) for what keeps that true in busy traffic.

**The cover** (`main/images/radar_cover.c`, the Radar cover's still and the radar's first
picture) is baked from the map's own water by `tools/make_radar_cover.py`, home at 47.6 NM to the
edge, out to the Dutch coast: run it after `make_radar_map.py`. It keeps colour roles (water,
coast, rings, airports, home), not colours: `palette.c` colours it for the chosen palette when it
is first shown, so a new palette needs no new bake. Like the scope, the radar takes its colours
from the palette (Settings > Display > Colours).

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
OpenFreeMap, shown on the Radar cover, while the radar opens and on its status rows; airports from
[OurAirports](https://ourairports.com/data/); rain radar from [RainViewer](https://www.rainviewer.com/),
credited on the scope while it shows.
