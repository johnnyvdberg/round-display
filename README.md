# round-display

Firmware and tools for the **Waveshare ESP32-S3-Knob-Touch-LCD-1.8** (also sold as the Guition
JC3636K518C): a 360×360 round touch display on a rotary knob, with haptics. It turns the knob into a
Home Assistant remote: rooms, lights and scenes, curtains, energy, your car and nearby chargers,
plus a live air-traffic radar with rain radar.

## Get started

1. **Flash.** Download `knob-flash-<version>-<os>.zip` from
   [Releases](https://github.com/johnnyvdberg/round-display/releases), unzip and run `knob-flash`
   (on macOS run `xattr -dr com.apple.quarantine .` in the folder once). Pick **Run the revision
   probe**, then **Flash knob_starter**. Nothing else to install. Later releases install over
   Wi-Fi: *menu → Settings → Update*.
2. **Wi-Fi.** The knob shows a QR code: scan it, pick your network on the setup page.
3. **Home Assistant.** Install the integration and add the knob:
   [homeassistant/README.md](homeassistant/README.md).

## Docs

| | |
|---|---|
| [Using the knob](docs/using.md) | the screens and gestures, Wi-Fi and the setup page |
| [Home Assistant](homeassistant/README.md) | the integration, [supported devices](homeassistant/devices.md), [the blueprint](homeassistant/blueprint.md), [the protocol](homeassistant/protocol.md) |
| [Radar](docs/radar.md) | local air traffic and rain on the knob, and its map |
| [knob-flash](docs/flasher.md) | the flasher: its checks and commands |
| [Updates over Wi-Fi](docs/updates.md) | how updates install safely, and publishing a release |
| [Power and battery](docs/power.md) | sleep, power switches, the battery estimate, the co-processor |
| [SD card](docs/sd-card.md) | what it's for, USB drive mode |
| [Development](docs/development.md) | building, tests, the serial console, profiling, hardware notes |
| [Speed and memory](docs/performance.md) | what made rendering fast and RAM last |
| [Comparison](docs/COMPARISON.md) | other projects for this board, and what was borrowed |

## Repository

| folder | what |
|---|---|
| `knob_starter/` | the knob's firmware (ESP-IDF, LVGL) |
| `custom_components/round_knob/` | the Home Assistant integration |
| `homeassistant/` | Home Assistant docs, blueprint and ESPHome proxy package |
| `flasher/` | `knob-flash`, one binary per OS |
| `rev_probe/` | works out the board revision, knob type and haptic wiring, read-only |
| `coproc_sleep/` | parks the board's second chip (a classic ESP32) in deep sleep |
| `preview/` | the knob's UI and radar in the browser (WebAssembly) |
| `firmware/` | factory images for both chips |
| `tools/`, `tests/` | image, font and map tools; host, blueprint and integration tests (run in CI) |

## Status

The firmware builds in CI and its logic is tested on the host, the flasher against a simulated
board, and the integration inside Home Assistant with a simulated knob. Real-hardware testing is
ongoing: report problems as GitHub issues.
