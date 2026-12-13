# knob-flash

`knob-flash` flashes both chips of the knob from one binary per OS: no Python, Node or ESP-IDF needed.

## Why it's hard to get wrong

- **The chip is identified before anything else**, read-only. The knob has one USB-C port, and the plug's
  orientation selects the chip (a CH445P switch). When the wrong chip answers, the tool says
  *"flip the plug"* and waits. You don't need to re-run it.
- **Images are checked against the chip**: chip ID in the header, complete image vs app-only, size vs flash.
  An ESP32 image can't reach the S3, and an app-only `.bin` is refused.
- **A full backup of each chip (by MAC address) is made before its first write**, in `backups/`.
  "Restore a backup" puts it back.
- **Every write must be verified by esptool's MD5 check**, or it counts as a failure.
- **`--dry-run`** identifies and checks everything, prints the commands, and writes nothing.
- It only probes known USB serial IDs, so it won't reset your Arduino or 3D printer. Use `--all-ports` to override.
- It explains the common failures: hold BOOT, port busy, Linux `dialout` group, wrong cable.

## Commands

```
knob-flash                     menu
knob-flash identify            both chips + MACs (one plug flip)
knob-flash probe               flash rev_probe and show its report
knob-flash starter             flash knob_starter
knob-flash image s3 <file>     complete image (factory/backup); add --erase for a clean slate
knob-flash build <idf-dir>     an ESP-IDF build (uses build/flasher_args.json)
knob-flash monitor [--log f]   S3 serial output (optionally saved to a file)
knob-flash console             type commands to knob_starter ("help" lists them)
knob-flash run "<cmd>" ...     run console commands and exit (--script f: one per line)
knob-flash test [name]         end-to-end tests of knob_starter on the knob (a few minutes)
knob-flash coproc-sleep        park the ESP32 co-processor (deep sleep, ~µA instead of ~20-40 mA)
knob-flash backup <s3|esp32>
knob-flash verify <file|all>   check a backup (checksums of bootloader, partition table, apps),
                               then compare it with its chip by MD5; --offline or "all" skips the chip
```
