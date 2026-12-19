# How it works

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
    chargers as `K <key> <value>`, `T <state word>` and `J <k> <free> <spots> <name>`, and last `Z`
    (the sync is complete), through the proxy's `<proxy>_<knob_id>_send` action. The blueprint and the knob's firmware go together:
    after flashing a new firmware, re-import the blueprint (*Settings → Automations & scenes →
    Blueprints*, the knob's blueprint, *Re-import*).
  - **For the integration** (the blueprint ignores these): the knob also sends
    `hello <version> <protocol> <boot token> <reset reason>` on connecting (a random token per
    boot: a new one means the knob restarted; the reason is `power`, `restart`, `deepsleep`,
    `crash`, `watchdog`, `brownout`, `reset`, `usb` or `other`), `sleep` and `wake` with its screen, and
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
- **A fast first sync:** on connecting the knob sends `sync` at once (before `hello`, and
  without the pause it keeps between commands), and asks for a 7.5–15 ms connection interval
  with no slave latency until the list is complete, also with the screen off; then the usual
  pace below. The `Z` at the end of a sync shows it at once; without it (an older blueprint or
  integration) the knob takes the list as complete after 400 ms without a line. Lines wait in a
  256-line queue in PSRAM, so a sync that lands in one or two connection events isn't dropped.
- **Reconnecting (integration):** after a disconnect or a failed attempt, Home Assistant waits
  1, 2, 5, 10, 30, then 60 s between attempts. The knob advertises only while nothing is
  connected to it, so its advertisement cuts the wait short once a fifth of it has passed (at
  least 0.5 s): back from a restart or in range again, it reconnects within a second or so,
  after a long absence within 12 s. Not after the knob refused the proxy: it would hang up again.
- **Restarts:** before a planned restart (an update, a setting, the radar) the knob hangs up, so
  Home Assistant reconnects as soon as it is back. After a power cut or a crash it can't: the
  integration notices it advertising while the link still looks up (more than 5 s after
  connecting) and hangs up itself, instead of waiting out the supervision timeout (up to 22 s).
  The boot token in `hello` tells it the knob restarted: the knob's event entity fires
  `restarted` with `reason` and `planned`, and the diagnostics show the last reason.
- **Chargers (integration):** a charger's free spots go out when they change, like a device's
  state (held while the screen is off); the rest of the car waits for the knob to ask.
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
