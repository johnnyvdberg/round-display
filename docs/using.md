# Using the knob

## Screens

The screens carry no gesture hints; this is the whole vocabulary.
- **Home:** covers, one per category of the room, each a summary with the dial's ring: *Lights*
  (the room's brightness), *Climate* (the room temperature; the target a white stripe, coral while
  heating), *Curtains*, then each other device. After them, the house's: *Energy* and *Car* (when
  Home Assistant sends them), *Radar* (a still of the map around home, no ring) and *Settings*
  (no ring: the firmware version, the battery, and a coral note when anything in Debug is on).
  The dots under the cover show where you are. The *Car* cover reads as the car's page: what it does in
  the title (*CAR · PARKED*), the range, the charge line (*78 % · limit 80 %*) and the same row of
  chips (what needs a look in coral first, then the chargers' free spots, the lock, the inside,
  sentry); while it charges, the power leads the row and the ring's stretch from the charge to
  the limit pulses. Waking the screen comes back to the screen it showed (the menu,
  if open, is closed), or to home with Settings > *After sleep: home*.
  **Turn:** the next cover, round and round. **Tap:** open it (the room's lights, the dial, the
  Energy or Car pages, the radar, Settings); coming back lands on the same cover.
  **Swipe** left or right: the next or previous room, on the same cover if it has one.
- **Device:** the dial. **Turn:** set it; the value goes to Home Assistant once the knob rests
  (0.3 s), not at every detent. Turned slowly, each detent is one step; the faster you turn, the
  more each detent moves (a quick spin crosses the whole range, light brightness too), and a
  reversal or a pause is exact again. Lists (scenes, presets, pages, the menu) always move one
  item per detent. How fast counts as fast, how far a fast spin goes and how long a turn waits
  are in Settings > *Knob feel*. **Long press:** back to its cover.
- **Curtains** (a room's covers): one ring each, nested, the first outermost; a ring is lit as far
  as its cover is open. **Turn left:** all of them to the next more open preset (Closed →
  Default → Open), **right:** the next more closed one; the presets are a column of pills in the
  middle, like Settings, the current one lit and scrolled to the centre. **Tap** anywhere on the screen: the knob moves
  the first cover alone (left opens), the next tap the next one, and after the last all of them
  again. **Long press:** back to the room. The presets and the names come from Home Assistant.
  Nothing goes to Home Assistant until the knob rests for 0.4 s: a quick turn through Default to
  Open sends Open only.
- **Lights** (a room's lights, a Hue room for example): the room's scenes first, if it has any.
  **Turn** one detent per scene, from Off (top) to the room's scenes, a column of pills like the
  presets'; the one the knob rests on (0.3 s) is turned on, not each one on the way. **Tap** anywhere on the screen: one ring, the room's brightness, lit from the left. **Turn:** dim or
  brighten all of them together; all the way left turns them off. The lights get the new level
  once the knob rests (0.3 s), nothing while you keep turning, and fade there themselves. **Tap** again for the scenes. **Long press:** back to the room. The
  scenes are the room's `scene` entities in Home Assistant, in the order set there.
- **Energy** (in the menu, when Home Assistant sends energy sensors): three pages. **Turn**
  between them: the power flowing between the grid, solar, the battery and the house (dots run the
  way it goes, faster the more there is, like Home Assistant's energy page), what the house uses
  now, and what it used today; on the last two the ring shows where it came from. With a gas
  meter, a fourth page: gas today, the ring full at an average day this month. **Long press:**
  back to the room.
- **Long press** on the home screen: the radial menu, the room's devices around the edge (7 at most) and
  Settings at the bottom. A room's lights are one item, *Lights*, and its covers one, *Curtains*. Keep the finger down, slide onto an item (a tick for each one, the
  middle shows its value) and let go. Let go in the middle to close it.
- **Radar** (its cover on home, or the menu, last before Settings): local air traffic. See [radar.md](radar.md).
- **Settings:** Wi-Fi & setup, display (brightness, rotation and colours: tap one, turn the knob), knob feel, USB drive, haptics,
  room names (on the home screen's titles: "Living room · Lights", or just "Lights"), after sleep
  (*home*, or *last screen*: what the screen shows when it wakes; the last screen by default), update, and
  *Debug* (demo mode, kept across restarts; fps counter, full-screen stress test, touch log, off
  at every start). **Demo mode** shows the two demo rooms whatever Home Assistant has: its lists
  are ignored and nothing that changes a device goes to it, so the knob can be shown around. Turn the knob to light a row (it
  scrolls to the middle) and tap it; a finger scrolls the list too.
- **Knob feel** (Settings): the knob's tunables, in use as soon as they change, saved when you
  leave, no new firmware needed. Tap one and turn the knob to change it; *Defaults* puts them all
  back. *Speed-up from*: turns slower than this many detents a second move one step per detent.
  *Full speed at*: from this speed, the biggest steps. *Fast spin*: a fast spin of this many
  detents crosses the whole range (*Off*: no acceleration). *Exact after*: a pause this long makes
  the next detent one step again. *Send after*: a turn goes to Home Assistant once the knob rests
  this long (*Curtains after*: the same for curtains). **Try it** (on the list, or beside a value)
  is a playground: a dial that sends nothing. It shows each detent's step and speed while you
  turn, then the value that would have gone out, after how many detents and how long a wait; its
  left pill switches between a light (0-100), a curtain (0-100, waits longer) and a fine range
  (0-1000). The setup page has the same values, with a curve of steps per detent against speed.
- **Status line** at the bottom: the Bluetooth icon (teal when Home Assistant is connected, grey
  when not, hidden when no proxy was ever paired) and the battery. Before Home Assistant sends a
  device list, the knob shows two demo rooms. A list comes in a few writes; home keeps what it
  showed until the whole list is in, then changes once. The knob keeps the last list (names,
  rooms, presets; not the states, up to about 95 devices) in flash, so after a restart or a
  power cut it shows your own rooms at once, the values blank until Home Assistant reconnects.
- **Look:** the housing is bright red, so the screen is black with warm whites and one accent,
  chosen in Settings > Display > *Colours*: **Teal** (`#5FD4CC`, the red's complement; the
  default), **Brass** (amber, red for heat and limits), **Ember** (orange), **Signal** (the
  housing's red) or **Ice** (white, the red housing the only colour). Turning shows each on that
  screen; **Done** keeps it and restarts the knob, about as long as opening the radar, to build
  every screen in it, the radar's too. The palettes are in `main/palette.c`. Type is Jost, a geometric sans, light for the
  numbers; icons are Material Symbols Rounded. Both are converted in `main/fonts/`
  (`make_fonts.sh`, licences in `fonts/README.md`).

## Wi-Fi and the setup page

Wi-Fi is on only while the setup screen is open (10 minutes at most without a request). The setup
page needs the one-time token from the QR code, so only someone who can see the screen can change
settings. Done (or Skip) on that screen restarts the knob: once Wi-Fi has run,
lwIP's task (`tiT`) can't be stopped, and a restart gives its RAM back (settings are already in
flash). Leaving the screen from the console (`open home`, `wifi off`) doesn't restart, so tests can
cycle Wi-Fi.
