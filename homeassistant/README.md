# Home Assistant

The knob talks to Home Assistant over **Bluetooth LE** (its Wi-Fi is off except for setup and
updates). It groups your devices by area: the home screen sums up a room, turning goes to the next,
a long press opens the room's devices.

The **integration** (`custom_components/round_knob`) is the way to connect it: found
automatically, set up in the UI, through any Bluetooth adapter or ESPHome proxy. The older
[blueprint](blueprint.md) still works; the knob speaks the same protocol to both.

More: [supported devices, energy and car pages](devices.md) · [how it works](protocol.md)

## Install

1. **Firmware v1.3.0 or later** on the knob (*menu → Settings → Update*).
2. **The integration.** With HACS: *HACS → ⋮ → Custom repositories*, add
   `https://github.com/johnnyvdberg/round-display` as an *Integration*, download **Round knob**,
   restart Home Assistant. Without HACS: copy `custom_components/round_knob` into
   `config/custom_components/` and restart. Needs Home Assistant 2024.12 or later (its icon shows from 2026.3 on; before that, a placeholder).
3. **Bluetooth in range:** an adapter on the Home Assistant machine, or an ESPHome Bluetooth proxy
   with `bluetooth_proxy: active: true`.
4. **Add the knob:** *Settings → Devices & services*, **Discovered → Round knob → Add** (or *Add
   integration → Round knob*). Pick whole areas (their lights, curtains, climate, speakers and
   scenes, Hue scenes too, come along), or devices one by one in the order the knob should show
   them. Energy is filled in from SolarEdge Modbus Multi, Marstek batteries or the energy
   dashboard, and a car Home Assistant plainly has is filled in.
5. **Areas:** each area is a room on the knob, in the order of its first device. Devices without
   an area share a room (a Hue scene: its Hue room's). A device name that starts with its area's
   name is shortened ("Living Room Lamp" shows as "Lamp").
6. **More, optional:** *Configure* on the integration: add or change a room, curtain groups
   (curtains from several areas as one), curtain presets (names and positions, each curtain's
   own where it differs), the car (picked by its device, its
   entities suggested) and chargers with the charge-wish bell, energy (power now and today's
   totals, filled in from SolarEdge, Marstek or the energy dashboard),
   and the full device list. Saved changes reach the knob at once, over the same connection; so do
   renamed areas and devices moved between them.

**Coming from the blueprint?** Remove the `knob` package from the proxy's YAML and install it, and
delete the blueprint's automation. While the package is there the proxy holds the knob's
connection and the integration can't reach it. A repair card lists what's left.

## What you get

| entity | |
|---|---|
| Battery, Charging, Screen | the knob's battery (in 5 % steps while its screen is off) and screen |
| Connected, Proxy, Signal, Last seen | the connection; Signal is from just before connecting (the knob stops advertising once connected) |
| Message | `notify.send_message`: text on the knob, a buzz, the screen on |
| Find my knob, Resync | buttons: buzz and "Here I am"; send the whole device list again |
| Knob (event) | `turned`, `wish_on`, `wish_off`, `woke`, `slept`, `restarted` (with `reason` and `planned`), for automations |
| Firmware | the latest GitHub release; *Install* makes the knob update itself over Wi-Fi |

Diagnostics (*⋮ → Download diagnostics*) hold the last lines sent and the connection history.

**Repair cards:**
- **Refused proxy:** the knob accepts only its trusted proxies and hung up on this one. Add the
  card's address under *Trusted proxies* on the knob's setup page (*menu → Settings → Wi-Fi &
  setup*), or *Forget all proxies* so the next one is accepted.
- **Out of reach:** no connection for 30 minutes.
- **Protocol:** the firmware and the integration speak different versions: update the older one.
- **Old setup:** the proxy package or blueprint automation is still there.

## Connection and battery

The integration stays connected and reconnects by itself (after 1, 2, 5, 10, 30, then every 60 s),
each time through whichever adapter or proxy hears the knob best and has a free slot.

To spare the knob's battery:
- **Changes wait while the screen is off.** The knob says when its screen goes off and on; device
  changes in between go out as one write when it comes on. Messages, *Find* and *Install* go at once.
- **Energy and the car on request:** when their page opens, every 10 s while it's open, and on
  waking if older than a minute.
- **Only what changed**, packed into writes of up to 240 bytes; changes within 0.1 s share a write.
- **Staying connected** is cheaper than reconnecting: screen off, the knob's radio wakes about every
  10 s while nothing is sent, so a message can take up to ~10 s to arrive.
