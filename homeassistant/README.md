# Home Assistant

The knob controls Home Assistant devices over **Bluetooth LE**. Its Wi-Fi is off except while
its setup screen is open. The knob groups the devices by their areas: its home screen sums up one
room, turning goes to the next room, and a long press opens a radial menu of the room's devices.

There are two ways to connect it:

| | what | needs |
|---|---|---|
| **Integration** (recommended) | `custom_components/round_knob`: found by Home Assistant, set up in the UI | any Bluetooth adapter or connectable ESPHome Bluetooth proxy, no YAML |
| Blueprint | `knob_proxy.yaml` on one proxy, `knob_blueprint.yaml` as an automation | that one proxy |

The knob speaks the same protocol to both: switching needs no new firmware.

## Integration

**Install.** With HACS: *HACS → ⋮ → Custom repositories*, add this repository as an *Integration*,
install **Round knob** and restart Home Assistant. Without HACS: copy `custom_components/round_knob`
into your `config/custom_components/` and restart. Needs Home Assistant 2024.12 or later.

**Set up.** Home Assistant finds the knob by its Bluetooth service, through any adapter or
connectable ESPHome Bluetooth proxy (`bluetooth_proxy: active: true`), and offers it under
*Settings → Devices & services → Discovered*. Confirm and pick the devices, in the order the knob
should show them. Under *Configure*: the devices and curtain presets, the energy sensors, and the
car and chargers with the charge-wish bell (the same fields as the blueprint's).

**Moving from the blueprint.** Remove the `knob` package (`knob_proxy.yaml`) from the proxy's YAML
and install it, and delete the blueprint's automation. While the proxy package is there, the proxy
holds the knob's connection and the integration can't reach it. A repair card names the old
proxy action and automations it finds.

**What you get**, on the knob's device:

| entity | |
|---|---|
| Connected, Proxy, Signal, Last seen | the connection: the proxy or adapter it goes through, the RSSI before connecting (the knob stops advertising once connected), the last message |
| Battery, Charging | the knob's own battery, sent when it changes (in steps of 5 % while the screen is off) |
| Screen | on or off |
| Message (`notify.send_message`) | shows the text on the knob, buzzes and wakes the screen |
| Find my knob, Resync | buttons: buzz and "Here I am"; send the whole list again |
| Knob (event) | `turned` (entities, value), `wish_on`, `wish_off`, `woke`, `slept`: for automations |
| Firmware (update) | the knob's version against the latest GitHub release; *Install* makes the knob restart into its update mode and fetch the release over its own Wi-Fi |

Diagnostics (*⋮ → Download diagnostics*) has the last lines sent and the connection's history.

**Repair cards:**

- **Refused proxy:** the knob hung up on a proxy within seconds, before saying anything: it isn't
  on the knob's trusted proxies. The card names the proxy's address: add it on the knob's setup
  page, or *Forget all proxies* there. Until then Home Assistant keeps choosing the proxy that hears
  the knob best, refused or not: the card is the fix.
- **Out of reach:** no connection for 30 minutes.
- **Protocol:** the knob's firmware and the integration speak different protocol versions.
- **Old setup:** the proxy package or blueprint automation is still there (see above).

**Failover.** The integration stays connected and reconnects by itself (after 1, 2, 5, 10, 30,
then every 60 seconds). Each attempt goes through whichever adapter or proxy hears the knob best
and has a free connection slot, so the knob can move around the house.

**Power.** What the integration does for the knob's battery:

- **Changes held while the screen is off.** The knob says `sleep` and `wake`. While its screen is
  off, a device's changes are kept back and only the last state of each goes out when the screen
  comes on, in one write. A knob that sleeps all night gets one write in the morning, not one per
  change. Messages, *Find* and *Install* go at once.
- **Energy and the car on request,** as with the blueprint: when their page opens, every 10 s
  while it is open, and on waking if older than a minute.
- **Only what changed,** packed into writes of up to 240 bytes, and the changes of one moment
  (a scene's five lights) wait 0.1 s to share a write.
- **Staying connected** is cheaper than reconnecting: with the screen off the knob asks for a 0.5–1 s
  interval and may skip 9 events in a row (slave latency), so its radio wakes about every 10 s
  when nothing is sent. Reconnecting would cost advertising and a new connection each time.

## Blueprint setup

The knob's setup page hands out both files, with the knob's Bluetooth address already filled in.

1. **Wi-Fi.** On first boot the knob shows a QR code. Scan it to join the knob's own Wi-Fi, and the
   setup page opens. If it doesn't, scan the second QR code or open `http://192.168.4.1`. Pick your
   network. Later, open the page again from *menu → Settings → Wi-Fi & setup*; the knob then shows a QR code
   for `http://<its address>/?t=<one-time token>`.
2. **Proxy.** Copy the proxy YAML from the page next to your proxy's config. Add the `packages:`
   lines from its header to the proxy's YAML and install. Then, in Home Assistant, go to
   *Settings → Devices & services → ESPHome → the proxy → Configure* and switch on
   **Allow the device to perform Home Assistant actions**.
3. **Blueprint.** On the setup page, use **Import blueprint**. Home Assistant fetches it from the
   knob, so the page must be open. Or download it and put it in
   `config/blueprints/automation/`. Create an automation from it:
   - enter the proxy's ESPHome name (e.g. `ble-proxy-kitchen`);
   - enter the knob id;
   - pick the devices in the order you want them on the knob.
4. **Areas.** Give the devices (or their entities) areas in Home Assistant: the knob makes a room
   of each area, in the order its first device has in the list. Devices without an area share a
   room. The knob never shows an area's name: a device name that starts with it is shortened
   ("Living Room Lamp" shows as "Lamp"). There is no limit on the number of rooms.

When the proxy connects, the knob asks for the list (`sync`). The Bluetooth icon in the status
line turns teal and the rooms replace the demo ones. The blueprint sends the list again by itself
when Home Assistant starts and when automations reload (saving this automation after changing its
devices, say), and the proxy asks for it whenever Home Assistant connects to it, so the knob's
slots never point at the wrong device. The knob also asks again when
its screen wakes more than 30 minutes after the last sync, and at once if Bluetooth lines were
dropped. If the knob shows **Update the blueprint**, the blueprint and the firmware don't go
together: re-import the blueprint.

## Supported devices

| domain | the knob sets | range |
|---|---|---|
| `light` | brightness of all of a room's lights together (0 = off) | 0–100 % |
| `scene` | turned on from the lights screen | — |
| `cover` | position, or all of a room's covers to a preset | 0–100 % |
| `fan` | speed | 0–100 % |
| `media_player` | volume | 0–100 % |
| `climate` | target temperature | the entity's min–max and step |
| `number`, `input_number` | value | the entity's min–max and step |

The dial shows two values. The dim stripes and the big number are what you asked for. The bright
stripes are what Home Assistant reports, for example a light that is still fading or a cover still
moving. When a device is changed somewhere else, the knob follows once you stop turning.

**Lights and scenes.** A room's lights are one item in the knob's menu and share one screen.
Turning dims or brightens all of them to the same level (all the way left is off). A tap on the
ring switches to scenes: each detent turns on the next scene, and left of the first is Off. Add the
scenes to the blueprint's *Devices* with the lights, in the order the knob should offer them. For a
Hue setup, pick the Hue room's lights (or just its group light, `light.living_room`) and its
scenes (`scene.living_room_relax`...). A Hue scene without an area in Home Assistant goes to the
area named like its Hue room. The knob shows a scene's name without the area's name in front.

**Curtains.** A room's covers share one screen, a ring each. Turning left moves all of them to
the next more open preset, turning right to the next more closed one; a tap on a ring hands the
knob to that cover alone. The knob sends a curtain's new position once it has rested for 0.4 s,
so turning through several presets moves the motors once, to the last one. The presets are the blueprint's *Curtain presets* input, a list of names
and positions, most open to most closed or in any order (the knob sorts them by how open they
leave the room). A position is one number for every cover, or one per cover:

```yaml
- name: Open
  position: 100
- name: Default
  position: {default: 60, cover.far_side: 30}
- name: Closed
  position: 0
```

A cover that a preset doesn't name (and that has no `default`) stays where it is. With an empty
list there are no presets: turning moves no curtains until you tap a ring.

**Energy.** Fill in the blueprint's optional *Energy* sensors (at least grid power, or a gas
meter) and the knob's menu gets an Energy item, next to Settings. Its pages are below, and the
knob turns between them:

- **Flow:** the power going between the grid, solar, the battery and the house. Dots run along
  the lines the way it goes, faster the more there is, as on Home Assistant's energy page.
- **Now:** what the house uses now. The ring shows where it comes from: teal for solar, grey for
  the battery, white for the grid.
- **Today:** what it used today. The ring shows the share it made itself.
- **Gas:** the gas used today, how much flows now, and how today compares with an average day
  this month. Its ring is a full circle, from the top round: all teal is an average day: below it part of the ring stays grey, above
  it what is over the average runs round again, brighter and bolder. It needs *Gas today*, a meter that starts at 0
  each day. *Gas this month* (a monthly meter) gives the average, and *Gas flow* gives the
  current flow. Gas in m³, litres or ft³.

Grid power is positive when it comes from the grid, and battery power is positive when the
battery discharges. Use the switches if your sensors count the other way. The daily values
need meters that start at 0 each day, such as daily utility meters. The blueprint sends the
values only when the knob asks: when it connects, when its screen wakes, and every 10 seconds
while an Energy page is open. A power sensor that updates every second doesn't fill the
Bluetooth link, and nothing is sent while the screen is off.

**Car and chargers.** Fill in the blueprint's optional *Car and chargers* entities (the car's
battery, or a public charger's free spots) and the menu gets a Car item, next to Energy. Turning
goes between its two pages:

- **Car:** your car's picture, its battery (the ring: bright up to the charge, dim up to the
  charge limit), what it does (*Charging · 11 kW*, *Plugged in*, *Driving*, *Parked*, *Asleep*)
  and its range. TeslaMate's MQTT discovery entities fit (battery level, charge limit, range,
  charger power, charging state, plugged in, state); any others do too. Range in km or mi,
  power in kW or W.
- **Chargers:** a ring per charger, outer the first, inner the second, a piece per spot: thick
  and teal when free, thin and grey in use. The big number is the first charger's free spots.
  The bell is the charge wish (an `input_boolean` or switch): lit and ringing when on, crossed
  out when off. A tap on it switches the wish; anywhere else goes home. A free-spots sensor can
  report more than there are spots: the knob clamps it.

Like the energy, the car goes out only when the knob asks: when it connects, when its screen
wakes, and every 10 seconds while a car page is open. The picture is built into the firmware:
`knob_starter/main/images/car.c`, made with `tools/make_image.py` (another car: run it on
your own picture, transparent background, and build).

## How it works

- **Knob:** a BLE peripheral with one service, `a988a8ea-ea25-4f5c-a89e-c591c9246a80`.
- **Proxy:** connects to it with ESPHome's `ble_client`.
- **Messages:** short text lines, defined in `knob_starter/main/targets.h` and `link.h`.
  - **Knob → Home Assistant:** the knob sends `sync`, `energy`, `car`, `wish <0|1>` and `set <slot> <value>` as
    notifications; devices going to the same value share one, `set 0,1,2 40` (one service call,
    a room's lights dimmed together). The proxy forwards them as `esphome.knob_command` events.
  - **Home Assistant → knob:** the blueprint answers with `V <protocol>` (first: the knob checks
    it against its own), `L <count>`, `D <slot> <min> <max> <step> <unit> <name>`,
    `R <slot> <domain> <area>`, `S <slot> <value>`, `X <slot> <state word>`, for climate
    `C <slot> <room temperature>`, and for the curtain presets `N <k> <name>` and
    `P <slot> <position per preset>`, the house's energy as `E <key> <value>`, and the car and
    chargers as `K <key> <value>`, `T <state word>` and `J <k> <free> <spots> <name>`, through the
    proxy's `<proxy>_<knob_id>_send` action. The blueprint and the knob's firmware go together:
    after flashing a new firmware, re-import the blueprint (*Settings → Automations & scenes →
    Blueprints*, the knob's blueprint, *Re-import*).
  - **For the integration** (the blueprint ignores these): the knob also sends
    `hello <version> <protocol>` on connecting, `sleep` and `wake` with its screen, and
    `bat <percent> <external power 0|1> <charging 0|1>`. The integration may send `M <text>` (a
    message: buzz, wake, show it), `F` (find: buzz, "Here I am") and `U` (restart into the update
    mode and install the latest release). Older knobs skip these lines.
  - **Few writes:** every Bluetooth write costs the knob a connection event (30–50 ms awake, up
    to a second with the screen off), so the blueprint packs lines into writes of up to 240
    bytes, `\n` between them (a sync: about ten writes), and on a state change sends only the
    lines that changed (a Hue light reporting a new colour sends nothing).
  - **Parallel runs:** the automation runs in `parallel` mode, so a turn of the knob doesn't wait
    behind state updates. Each run sends the devices' states as they are when it renders, not as
    its trigger saw them, so a run that finishes late sends nothing stale; a sync ends with a
    second pass for the devices that changed while it went out. Up to 100 runs go at once;
    every 5 minutes a catch-up run sends the devices that changed in the last 5 (nothing if none
    did), which repairs a run Home Assistant dropped or that failed. Two `set`s close together may
    be carried out in either order, so when the knob rests after several, it sends the last one
    once more.
  - **Hue's pace:** a Hue bridge takes about ten light commands a second. When the knob dims
    several lights with one `set`, it waits 100 ms per light before the next one (three lights:
    300 ms), so the bridge doesn't fall behind while you turn.
- **Captive portal DNS:** `knob_starter/components/dns_server` is ESP-IDF's captive-portal example
  component, with two parser bugs fixed (marked in the file).
- **Trusted proxies:** the knob accepts only the proxies on its list (up to 4 Bluetooth addresses)
  and refuses others. While the list is empty, the first proxy that connects is added. The setup
  page lists them: add a second proxy's address there before moving the knob to another part of
  the house, remove one, or *Forget all proxies*. Removing the connected proxy disconnects it.
  Once the list has been set, no proxy is added by itself again, not even when you remove the
  last one; *Forget all proxies* goes back to accepting the next proxy that connects.
- **Power:** awake, the knob asks for a 30–50 ms connection interval, so turns arrive at once.
  Asleep, it asks for 0.5–1 s with a slave latency of 9 (it may skip 9 events when it has nothing
  to send) and a 22 s supervision timeout, so the radio costs little battery. It also asks for
  251-byte packets (a 240-byte write in one packet instead of ten) and the 2M PHY; a proxy whose
  controller can't do either just keeps the defaults.

## Limits

- **Connection slots:** the connection uses one of the proxy's connection slots (3 by default).
- **Range:** with the blueprint, the knob must be within range of its one proxy. With the
  integration, of any connectable proxy or adapter.
- **Device count:** the knob takes the list Home Assistant sends, up to 250 devices (memory is
  the real limit). The menu shows up to 15 items besides Settings (a room's lights and its
  curtains count as one each); past 7 they show only their icon, and the middle names the one
  under the finger. Names are cut at 24 bytes.
- **Untested:** none of this has been tested on hardware. The ESPHome package passes
  `esphome config` (2026.11). The blueprint's templates are rendered with sample states by
  `tests/blueprint_test.py` (in CI), but have not run inside Home Assistant. The integration's
  lines are checked against the blueprint's by `tests/integration_test.py`, and the integration
  runs in a real Home Assistant with a simulated knob in `tests/ha` (both in CI). It has not
  talked to a real knob yet.
