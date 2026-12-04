# Factory firmware

Complete (merged) images, flashed at `0x0` by the flasher. The flasher reads each file's header,
so it only offers images that match the connected chip, whatever the file is called.

| file | chip | app inside | source |
|---|---|---|---|
| `s3_factory_V1.2_demo-package.bin` | ESP32-S3 | factory UI (Arduino), built Feb 28 2025 | Waveshare demo package, `Firmware/WX-ESP32S3-KNOB_V1.2.bin` |
| `s3_factory_1.85KNOB.bin` | ESP32-S3 | same app, different build size | separate Waveshare download (`ESP32_S3_1.85KNOB.bin`) |
| `esp32_factory_2025-04-18_demo-package.bin` | ESP32 co-processor | `TAIJI_KNOB_32` BT speaker + BLE remote, Apr 18 2025 | Waveshare demo package, `Firmware/ESP32-KNOB_ESP32_0.bin` |
| `esp32_factory_2025-04-14.bin` | ESP32 co-processor | `TAIJI_KNOB_32`, Apr 14 2025 | separate Waveshare download (`ESP32_1.85KNOB.bin`) |

Prefer the `demo-package` files (newest). These are Waveshare's binaries. If this repo is public,
check that you are comfortable redistributing them.
