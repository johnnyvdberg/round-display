# Speed and memory

Cache, flash mode, LVGL in IRAM, stacks in PSRAM, and the radar's redraw cost.

Measured with the serial console (`knob-flash run "refr full 5" "perf 3000" "stress on" ...`):

| | before | now |
|---|---|---|
| Home, full redraw (`refr full`) | ~42 ms | 16 ms |
| Energy, full redraw | ~47 ms | 23 ms |
| Full-screen animation (`stress on`) | 20 fps | 45 fps |
| Energy flow page | 23–25 fps, ~60 % of a core | 29 fps (its 30 fps tick), 34 % |
| Internal RAM free at home / Wi-Fi setup open | ~60 KB / ~12 KB | ~75 KB / ~13 KB |

## Reading the fps counter

*Settings → Debug → FPS counter* (in the radar: *Settings → FPS*) shows, once a second:

    58 fps  14.2 ms  max 31          frames sent; a frame's average and worst cost
    load 83%  41% scr/s  TE          LVGL busy; share of the screen sent per second; V-blank sync
    bg 4/s  38 ms  max 52 (core 0)   radar only: backgrounds drawn off the drawing core

The frame time is the LVGL pass that sent the frame (layout, drawing, waiting for the QSPI DMA),
less any wait for the panel's V-blank: that wait only paces. *load* is the share of the second LVGL
spent in such passes, frames or not. The home screen shows the first line only; the log line and
`perf [ms]` on the console have everything.

- **Capped by drawing:** load near 100 %, and the frame time near 1000 / fps (60 fps is 16.7 ms).
  Something on screen is too slow to draw: `refr full`, `lvprof` and `BOARD_PROFILE` say what.
- **Not capped:** load well below 100 %. A low fps then means nothing changed (LVGL sends only what
  changed), or an animation's own tick (the energy flow page: 30 fps).
- **A high max with a low average:** single slow frames (a background redraw under the lock, a
  screen opening): stutter rather than a low rate.
- **Radar *bg*:** drawn on core 0 while LVGL goes on on core 1, so its time is not in the frame time.
  When it is long, the map lags behind (new paths show late) but the fps doesn't drop. Zooming and
  centring draw the background in the frame itself (without the rain: the task adds it straight
  after): those frames show in *max*.

## Profiling the radar

Over USB (`knob-flash run ...`, or any serial terminal), with the radar open:

    radar zoom 4            four detents in and four out, each timed, then the sections below
    radar prof              where the time went since the last reset
    radar prof watch 10     a line a second for 10 s, each second on its own
    radar prof reset        count from now (on, off: timing itself on or off)
    radar set weather off   a layer or setting, to compare (radar set: all of them)
    radar bg                the background task: draws a second, average and worst

`radar prof` counts each section's runs, average, worst and last time, and its share of the time
since the reset (sections on the two cores add up past 100 %):

| section | what | core |
|---|---|---|
| zoom | a detent: labels placed and the background drawn at once | LVGL's (1) |
| zoom lock | the knob's wait for the display before that | app |
| bg now / bg task | a whole background, drawn at once (zoom, centre) or by the task | 1 / 0 |
| base copy | the task's kept water and rain, copied (unchanged since the last) | 0 |
| water, rain, overlay | its parts: water and coast; the rain; rings, runways, paths | either |
| labels | labels placed (declutter) | 1 |
| tick | the motion timer: aircraft moved, areas marked | 1 |
| fg draw | aircraft, labels and airport names drawn, per area LVGL redraws | 1 |
| symbol, fine sprite | a symbol made the first time; an aircraft's Fine sprite again | 1 |
| symbol blit | an aircraft's symbol written into the frame (`radar set blit off`: LVGL draws them) | 1 |
| poll | a feed answer parsed and into the model | net |
| rain http, rain png | a rain tile fetched; decoded into the grid | 0 |

`radar zoom` gives each detent's own cost (*detent*) and the frame it asks for (*frame*: drawn and
sent), as a turn of the knob would, run by LVGL itself. To find what costs what, change one thing
with `radar set` and run it again. In 1.14.0 the rain was drawn into each zoom's background at once,
about ten times the rest of it: a zoom with Weather on waited for that on every detent. Now a
detent draws without it and the task adds the rain straight after: the rain shows a moment later
than the rest. The e2e suite checks that a detent costs about the same with the rain as without.

Found on the host before profiling on the knob (the UI tests' harness, 150 aircraft, the rain,
Fine at 60/s, a poll a second, under callgrind): a third of all the work was making Fine
sprites, half of it in `__popcountdi2`. Neither the host build nor the ESP32-S3 has a popcount
instruction, so `__builtin_popcount` is a call. `gfx_plane_from` now looks groups of 4 samples
up in a table, row by row, skipping empty rows: 3.6 times faster, the same bytes. The task's
background a poll went from 0.92 to 0.12 ms there, with its water and rain kept (`base copy` in
`radar prof`). The whole session: 1.82 to 1.21 billion instructions.

### Many aircraft

With 300 aircraft (zoom 4, the rain, Fine at 60/s, the same harness), drawing the aircraft was
58 % of all the work, and it grew faster than the traffic. Where it went, and what each part became:

- **An LVGL image draw for each symbol**, in every area LVGL redraws: a draw task, its
  descriptor, the image decoder, a dispatch, then 289 pixels blended. A symbol is now written
  straight into the frame's buffer (`fg_target`, `gfx_blit_a8`), all of them in one loop, with
  LVGL's own blend: the UI tests check it against LVGL's drawing, pixel for pixel. It needs what
  the knob has: LVGL drawing each task as it is asked (`LV_USE_OS` none) into a plain RGB565
  buffer. Anything else (a layer, a task still waiting) and the symbol goes through
  `lv_draw_image` as before. `radar set blit off` does that for every symbol, to compare. The
  layer's buffer and task list come from `lvgl_private.h`: an LVGL update may move them.
- **The empty part of a symbol**: each sprite keeps the box it has anything in (`gfx_box_t`,
  worked out as it is made), and only that is blended.
- **Fine sprites**: `gfx_plane_from` counts a row's 16 pixels at once (bits in a 64-bit word, a
  nibble a pixel) and writes through a table: 2.6 times faster again, the same bytes.
- **Every aircraft looked at for every area** (up to 32 a frame, cut in 36-line strips: hundreds
  of calls a frame, each reading all aircraft from PSRAM). Once a frame (`LV_EVENT_REFR_START`)
  each aircraft's box is worked out and listed under the 16-px bands of the screen it touches;
  an area looks only at its bands' aircraft, still drawn in their order.
- **The screen's fill under the background**: LVGL counts an image as covering only with an
  opaque background style, so the screen was filled under every area before the picture went
  over it. The background now says it covers (`bg_cover_cb`).

Instructions for 10 s of traffic (callgrind), whole session and drawing the aircraft:

| aircraft | before | after | aircraft before | after |
|---|---|---|---|---|
| 150 | 1.42 G | 1.05 G | 0.64 G | 0.32 G |
| 300 | 2.42 G | 1.59 G | 1.39 G | 0.62 G |
| 600 | 4.65 G | 2.72 G | 3.27 G | 1.40 G |

What is left is mostly LVGL's per-area work (events, styles, the background's pixels), the
symbols' own pixels and the tick placing every aircraft.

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

## The radar

The radar follows LVGL's own advice on what costs: redraw only what changed, keep the number
of dirty areas small, and draw nothing that can't be seen. `make -C tests/host ui` runs its screen
with LVGL on the PC and counts what each frame hands the display, with traffic moving:

| per frame, 3 s of traffic | before | now |
|---|---|---|
| 20 NM, 40 aircraft | 2.4 % of the screen | 2.4 % |
| 2.5 NM, 80 aircraft (a busy airport close in) | 49 %, 25 of 60 frames the whole screen | 15 %, none |
| 2.5 NM, 150 aircraft | 100 %, every frame | 25 %, none |
| a ring or details open | the boxes under it, every frame | nothing (1 frame a second: the age) |

The table is the knob's first way of moving them, 20 times a second at whole pixels. The radar's
*Motion* and *Fine* settings (60 a second at quarter pixels, the default now) trade drawing for
smoothness: each frame hands over about as much as before (smaller steps), but there are three
times as many. The same test, 60 a second with Fine:

| per frame, 3 s of traffic | 20/s, whole pixels | 60/s, quarter pixels |
|---|---|---|
| 20 NM, 40 aircraft | 2.4 %, 53 frames | 3.2 %, 146 frames |
| 2.5 NM, 80 aircraft | 15 %, 60 frames | 24 %, 150 frames |
| 2.5 NM, 150 aircraft | 25 %, 60 frames | 39 %, 150 frames |

So busy close-in traffic at 60/s sends ~20 screens' worth a second instead of ~5: fine with a
frame under 5 ms, and the settings are there for when it isn't. The rain (*Weather*) is drawn
into the background, so it costs nothing a frame, only when the background is drawn again.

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

### Off the drawing core

LVGL draws on core 1. Work that would hold it up runs on core 0:

- **The feed** (`radar_net`, priority 3): TLS and the parse of an answer of up to 1.5 MB. Left to
  either core, it would take core 1 from LVGL (priority 2) for the length of a parse, every poll.
- **The background** (`radar_bg`, priority 2, 240 MHz while it draws): after an answer, a tap or
  a layer change, the UI copies what the background shows (positions, path points, runway ends:
  a snapshot, under the display lock, quick) and the task draws water, rings, runways, paths and
  dots from it with no lock held, into a second buffer, swapped in under the lock when done.
  It used to be drawn under the lock in the feed task, LVGL waiting. Two snapshots, so one is
  filled while the other is drawn; one atomic word says which is waiting and which is being
  drawn. A newer one replaces one still waiting; one finished after something newer was drawn
  is dropped. A zoom or a new centre draws at once, in the buffer on screen: aircraft and
  water change scale together. Memory: the second buffer (253 KB) and two snapshots (~200 KB
  each, PSRAM). `make -C tests/host ui` drives it from a second thread under a lock, as on the
  knob (also clean under ThreadSanitizer).
- **The photos** (`radar_photo`, priority 1) and **an update's download** (`ota`).

To compare render times, build with `BOARD_PROFILE 1` (a per-frame CSV on the SD card and a
`profile:` log line with pixels, flushes, CPU and bus time per frame), or time one redraw with the
console's `refr [full] [n]`.
