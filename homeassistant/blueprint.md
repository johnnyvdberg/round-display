# Blueprint setup

The older way to connect the knob: an ESPHome proxy package (`knob_proxy.yaml`) and an automation
blueprint (`knob_blueprint.yaml`). It needs that one proxy in range; the
[integration](README.md) works with any. The knob's setup page hands out both files, with the
knob's Bluetooth address already filled in.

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
