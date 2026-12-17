# Updates over Wi-Fi

*Settings → Update* restarts the knob into update mode, a mode of its own like the radar: no
Bluetooth and no Home Assistant screens, so the download has the RAM. It joins the saved Wi-Fi
network and reads `version.json` from the repository's latest release
(`https://github.com/<repo>/releases/latest/download/version.json`, `KNOB_OTA_REPO` in menuconfig,
this repository by default). If that release is newer, it offers **Install**. Exit, or 5 minutes
without a tap, restarts into normal mode.
While it installs, its progress goes round the whole screen: the light dial's stripes, a full
circle from the top, clockwise.

The engine is ESP-IDF's own `esp_https_ota` (TLS with ESP-IDF's certificate bundle, image checks,
writing the other slot); `main/ota.c` adds what makes it hard to get wrong:

- **Two app slots** (`partitions.csv`): the update goes into the one not running. A power cut, a
  lost connection or Exit at any moment leaves the knob as it was. A broken download is tried
  again twice.
- **Checked before it can boot.** The image must be `knob_starter` for the ESP32-S3, carry the
  release's version, and have the size given in `version.json`. Once it is written, the slot is
  read back and its SHA-256 compared with the release's. Only then does it become the slot to boot.
- **Undone if it can't run.** The bootloader starts a new version on trial
  (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`). It is kept after 30 s of running, or when it restarts
  on purpose after 5 s (opening the radar, say). A crash, watchdog or reset before that, and the next
  start runs the previous version again. The update screen then says that release failed to
  start here, and doesn't install it by itself again.
- **Checked again in the background.** To start faster, the bootloader doesn't read the app back
  at each start (`CONFIG_BOOTLOADER_SKIP_VALIDATE_ALWAYS`). The app does that itself instead,
  15 s after each start, at the lowest priority. If its image is damaged, the other slot boots
  next time, if it holds a good version that was never undone. The status line says *App damaged:
  reflash over USB* every few minutes, and the console's `ota status` prints `self-check`. If the
  damage is in code that runs before the check, the knob keeps restarting: flash it over USB
  (hold BOOT while plugging it in if it isn't seen). Settings are kept.
- **Only forward.** A dev build (anything but a `vX.Y.Z` tag, as `git describe` makes) can take
  the latest release. A knob running something newer than the latest release is left alone.
- **Not on a low battery** unless USB power is in.
- The download URL names the release's tag, not "latest", so a release published mid-download
  can't mix in. The request buffer fits GitHub's long signed download URLs.

**Publishing:** push a tag `vX.Y.Z`, or *Actions → build → Run workflow* on main with the version.
With Run workflow, don't push changes to `.github/workflows/` to main while it builds: GitHub then
refuses the workflow's own token the tag (the release job says so).
CI builds with that version (`KNOB_VERSION`), refuses a tag that isn't one, and adds
`knob_starter_app.bin` and `version.json` to the release. The repository must be public.

**Over USB:** knob-flash writes the app and also resets `otadata`, so the knob boots what was
flashed, whichever slot ran before. The console's `ota` shows both slots, their versions and
states; `ota check` and `ota install` restart into update mode (`install`: no question asked if
the release is newer).

An `sdkconfig` from before this change keeps rollback off; the build stops and asks you to delete
it.
