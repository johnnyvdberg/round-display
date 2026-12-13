# SD card

A FAT32 microSD card is optional; everything runs without one. With one in:
- **Battery learning** (`/battlog/`): discharge logs and the fitted model for your cell (see [power.md](power.md#battery)).
- **Display profiling** (`/profile/`, `BOARD_PROFILE 1`): per-frame timing for calibrating the web preview ([development.md](development.md#display-profiling-board_profile)).
- **Your own files:** `sdcard.h` mounts the card at `/sdcard`, so plain `fopen`/`fprintf` work. Good uses are
  settings or presets as text files, images and fonts for LVGL (enable an LVGL file system driver such as
  `LV_USE_FS_STDIO` and load from `/sdcard`), and event logs. Open, append, close: a pulled card or flat battery then
  costs at most the last line.
- **Getting files on and off:** USB drive mode (below), or take the card out.

## USB drive mode

`BOARD_USB_DISK 1` (default) lets the knob show its SD card to a computer as a USB stick, so you can read the
battery logs or drop files on it without taking the card out. It's in *menu → Settings → USB drive*, or hook it to your own button:

```c
static void usb_btn_cb(lv_event_t *e) { ui_open_usb_drive(); }
lv_obj_add_event_cb(btn, usb_btn_cb, LV_EVENT_CLICKED, NULL);
```

`ui_open_usb_drive()` switches over and shows a screen with the state and a **Done** button. Eject the drive on the
computer, then tap Done; the knob restarts. `usbdisk.h` has the bare API (start, state, finish) for your own screen.

- The card belongs to the firmware or to the computer, never both: battery logging stops while it's on the computer.
  The card is passed through as raw sectors and is **never formatted**.
- The S3 has one USB port. While the drive is shown, its USB-Serial/JTAG console is off, so `knob-flash` and
  `monitor` can't see the S3 until Done. To flash anyway, hold BOOT while plugging in.
- No drive on the computer? Flip the USB-C plug (it selects the chip). Full-speed USB, about 1 MB/s.
- Try the screen in the browser: `preview/`, **USB drive** button.
