# Supported devices

What the knob does with each kind of device, and the energy and car pages. The options are under
*Configure* on the integration (or the blueprint's inputs).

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
It opens on the room's scenes: each detent moves to the next scene, and left of the first is Off;
the one the knob rests on (0.3 s) is turned on.
A tap anywhere on the screen switches to brightness: turning dims or brightens all of them to the same level
(all the way left is off). The knob sends a level once it rests (0.3 s), nothing while it turns,
and Home Assistant asks the lights to fade there (`transition: 0.8`), so a Hue
light glides to it instead of being stepped through every level. Add the scenes to the knob's
devices with the lights, in the order the knob should offer them; *Configure → Scene order*
reorders them by dragging (Home Assistant 2025 and later; before that, remove one and add it
again to put it last). For a
Hue setup, pick the Hue room's lights (or just its group light, `light.living_room`) and its
scenes (`scene.living_room_relax`...). A Hue scene without an area in Home Assistant goes to the
area named like its Hue room. The knob shows a scene's name without the area's name in front,
and a Hue scene moved into a room by *Configure* without its Hue room's name in front.

**Curtains.** A room's covers share one screen, a ring each. Turning left moves all of them to
the next more open preset, turning right to the next more closed one; a tap on the screen hands the
knob to the first cover alone, the next tap to the next one, and after the last to all of them again. The knob sends a curtain's new position once it has rested for 0.4 s,
so turning through several presets moves the motors once, to the last one. All the way open or closed (100 or 0) uses the cover's open and close actions, as a remote does; anything in between sets its position. The presets are the *Curtain presets* option (blueprint: input), a list of names
and positions, most open to most closed or in any order (the knob sorts them by how open they
leave the room). In the integration, *Configure → Curtain presets* sets up to six, a name and a
position each (empty: the curtains stay where they are), then each curtain's own position per
preset where it differs. With the blueprint a position is one number for every cover, or one per
cover:

```yaml
- name: Open
  position: 100
- name: Default
  position: {default: 60, cover.far_side: 30}
- name: Closed
  position: 0
```

A cover that a preset doesn't name (and that has no `default`) stays where it is. With an empty
list there are no presets: turning moves no curtains until a tap picks one.

**Curtain groups** (*Configure → Curtain groups*, integration only). The knob groups covers by
room, so curtains in different areas are separate screens. A curtain group puts covers from any
area on one screen: pick a group to change or a new one, then pick its curtains one by one, from
any area, and give it a name (left empty: the first curtain's area). Where each curtain goes per
preset is set under *Curtain presets*.
A group named after a room joins that room; with any other name it is a room of its own. Remove
every cover to remove the group.

**Rooms** (*Configure → Add or change a room*). Pick an area: its lights, covers, climate, fans,
speakers and scenes are filled in, and so are the Hue scenes of the Hue room or zone with the
area's name (or one of its aliases). Hue scenes usually have no area, so the knob keeps the
room's name for them. When you first add the knob you can pick whole areas the same way.

**Energy.** Fill in the optional *Energy* sensors (at least grid power, or a gas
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
battery discharges. With the blueprint, use its switches if your sensors count the other way, and
give the daily values as meters that start at 0 each day, such as daily utility meters.

**In the integration** the *Energy* settings have two parts:

- **Power now:** grid, solar, home battery and (optional) house. A field takes several sensors and
  adds them up: two inverters, two batteries. *Read the other way round* lists the grid or battery
  sensors that count the other way (positive when sending to the grid, or when charging). Left
  empty, the house's power is grid + solar + battery.
- **Today's totals:** energy meters for the grid (in and out, every tariff), solar, the home
  battery (in and out) and gas, lifetime or daily: the knob gets their change since midnight
  from Home Assistant's statistics, every 5 minutes. The house's total is worked out from them,
  and gas this month from the gas meter. *Gas flow* is a sensor of its own.

*Fill in from* puts what Home Assistant already has in the fields, to check before you submit:

- **SolarEdge Modbus Multi:** the Export+Import meter's power (read the other way round: it counts
  export as positive) and its import and export totals; every inverter's AC power and AC energy.
  With batteries: their DC power (read the other way round), and solar as the inverters' DC power
  plus the batteries' (the batteries are DC coupled, so the AC power holds what they give).
  Solar today is then the inverters' AC energy, battery included.
- **Marstek** (Local API): every battery's power (positive when discharging, as the knob counts),
  the energy into and out of them, a Venus A or D's solar, and the CT meter's power and totals
  once (every battery reads the same meter; check its import and export against your utility
  meter once).
- **The energy dashboard:** its grid, solar and battery power sensors (a battery with one sensor
  per direction can't be one field) and its meters, over all tariffs, gas too.
- **Everything found:** the grid from SolarEdge, else Marstek, else the dashboard; solar and the
  battery from every device there is; gas from the dashboard.

A new knob starts with *Everything found*. Settings from before (the invert switches, daily
sensors, *Take what's left empty from the energy dashboard*) keep working and show in the new
fields the next time you open *Energy*. Home Assistant sends the
values only when the knob asks: when it connects, when its screen wakes, and every 10 seconds
while an Energy page is open. A power sensor that updates every second doesn't fill the
Bluetooth link, and nothing is sent while the screen is off.

**Car and chargers.** First pick the car's device: the one that looks most like a car is
suggested, and its battery, charge limit, range, cable, climate, lock, trunk, frunk, tyres and
so on are filled in on the next page for you to check. A charge-wish switch named *wish* or
*laadwens* is filled in as well. Fill in the optional *Car and chargers* entities (any of the car's, or a
public charger's free spots) and the menu gets a Car item, next to Energy. Turning goes through
its pages, each shown only once its entities are set:

- **Car:** what it does on top (*Parked*, *Plugged in*, *Driving*, *Asleep*), the range big,
  the charge and its limit under it (*78 % · limit 80 %*; the ring: bright up to the charge, dim
  up to the limit), then a row of three: what needs a look first, in coral (*Unlocked*, *Door
  open*, *Windows open*, *Trunk open*, *Tyre low*), then the chargers' free spots together
  (*3 free*, the icon teal when one is free; not while the car is plugged in), the lock, the
  inside temperature (teal while the climate runs) and *Sentry*. Your car's picture at the bottom. Charging: *Charging*
  with a bolt, *64 % → 80 %*, the power instead of the row, and on the ring the stretch from the
  charge to the limit pulses, the limit a white stripe. TeslaMate's MQTT discovery entities fit
  (battery level, charge limit, range, charger power, charging state, plugged in, state); any
  others do too. Range in km or mi, power in kW or W.
- **Climate:** the inside temperature, big, with the outside one below and whether the climate
  is on. The ring is a scale from -10 to 40 °C: teal up to the inside temperature while the
  climate runs, dim when it's off, and a white mark at the outside one. °C or °F; the climate
  a climate entity (on unless *off*), a switch or a binary sensor.
- **Security:** the car from above, like the tyres: each door on its side, teal when closed,
  coral and swung out when open, the frunk and trunk at its ends, the lock in the middle and
  *Open* or *Closed* at each door's corner; below, *Locked · Sentry on*, or *Windows open* in
  coral. The ring has a piece at each door, the frunk at the top and the trunk at the bottom.
  The lock a `lock` or a binary sensor (one of class `lock` is off when locked, TeslaMate's
  way); doors, windows, trunk and frunk binary sensors or covers, on or open when open. Each
  door can have its own entity (*Door front left*, the driver's side on a left-hand-drive car,
  and so on; TeslaMate has them); a door without one shows the *Doors* entity, if set.
- **Tyres:** the car from above with each tyre's pressure at its corner, and an arc per tyre on
  the ring. A tyre turns coral when it is under 2.4 bar, or 0.3 bar below the fullest. bar, psi
  or kPa.
- **Chargers:** a ring per charger, outer the first, inner the second, a piece per spot: thick
  and teal when free, thin and grey in use. The big number is the first charger's free spots.
  The bell is the charge wish (an `input_boolean` or switch): lit and ringing when on, crossed
  out when off. A tap on it switches the wish; a long press goes home. A free-spots sensor can
  report more than there are spots: the knob clamps it.

Like the energy, the car goes out only when the knob asks: when it connects, when its screen
wakes, and every 10 seconds while a car page is open. The picture is built into the firmware:
`knob_starter/main/images/car.c`, made with `tools/make_image.py` (another car: run it on
your own picture, transparent background, and build).
