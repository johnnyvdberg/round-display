# Power and battery

## Power

`power.c` and the "power" section of `board_config.h`. Each step has its own switch, so it can be
measured on its own and turned off if it breaks something.

| switch | default | what it does |
|---|---|---|
| `BOARD_PM_ENABLE` | 1 | Dynamic frequency: 240 MHz only inside `lv_timer_handler()`, `BOARD_PM_MIN_MHZ` (80) otherwise. |
| `BOARD_PM_LIGHT_SLEEP` | 1 | Screen off: automatic light sleep whenever every task waits. The 1 kHz knob timer stops; a level change on GPIO8/7 wakes the chip. |
| `BOARD_TOUCH_INT_WAKE` | 1 | Screen off: wake on the CST816's INT line (GPIO9) instead of polling it over I2C every 100 ms. Its deep-sleep command isn't used: leaving it needs TP_RST, which we don't drive. |
| `BOARD_SLEEP_POLL_MS` | 60000 | Screen off: the app task otherwise only wakes for the knob, touch, a line from Home Assistant or the link going up or down, and every 100 ms while something waits to be sent. |
| `BOARD_BATT_REST_SAMPLE_S` | 60 | Screen off: battery reading interval (was 10 s). |
| `BOARD_BLE_SLEEP_LATENCY` | 9 | Screen off: BLE slave latency on the 0.5–1 s interval, so the radio wakes about every 10 s while Home Assistant pushes nothing (22 s supervision timeout). |
| `BOARD_BACKLIGHT_DUTY` / `BOARD_DIM_AFTER_S` | 200 / 15 | Dimmer default backlight, and a dim step (`BOARD_BACKLIGHT_DIM_DUTY`) before the screen turns off. |
| `BOARD_COPRO_EN_DRIVE` | 0 | Hold the classic ESP32 in reset with GPIO41 (→ R65 → ESP32_EN). Only if `rev_probe` printed `GPIO41 -> ESP32_EN: connected`; it then also prints the line to paste. While held, the ESP32 can't be flashed. `knob-flash coproc-sleep` gets the same saving without the wiring. |
| `BOARD_HAPTIC_EN_DRIVE` | from `rev_probe` | If set, the DRV2605 is also shut down (EN low) while the screen is off; otherwise it idles in standby (~4 µA) as before. |

In `sdkconfig.defaults`: `CONFIG_PM_ENABLE`, `CONFIG_FREERTOS_USE_TICKLESS_IDLE`, and BLE controller
modem sleep with the **main crystal** as its sleep clock (kept powered in light sleep). The board has
no 32 kHz crystal (GPIO15/16 are LCD data lines), and the internal RC is too inaccurate for a BLE
connection. `CONFIG_USJ_NO_AUTO_LS_ON_CONNECTION` keeps light sleep off while a computer is on the
S3's USB port, so the console and `knob-flash monitor` keep working; on battery it doesn't block.
USB drive mode holds its own lock. While the screen is off, the backlight's LEDC channel is stopped
(output low, timer paused) and the panel's TE interrupt is off.

**Panel in light sleep.** `CONFIG_PM_SLP_DISABLE_GPIO` turns every pad off in light sleep, which left
the panel's CS and reset lines floating. After a restart out of light sleep the panel was once
found back in its power-on state: white noise on screen, touch still working. The LCD's CS and
reset now stay driven in sleep (`gpio_sleep_sel_dis`), and the firmware reads the panel's status
registers back at start and on wake (no polling while the screen is on). If the init table has been
lost (signal mode or power mode register wrong), it sends it again and logs `panel lost its
settings`. `lcd regs` shows the count; the e2e suite tests it with `lcd swreset`.

**Deep sleep** (setup page, "Deep sleep after", default never): after that many hours with the screen
off, the knob deep-sleeps with EXT1 wake on the knob lines. Home Assistant shows it unavailable until
it is turned; it then boots, reconnects and sends `sync`.

The SD card stays mounted while asleep: battery learning appends a line every minute during a
discharge, and the SDMMC host already stops the card clock when idle.

**Measuring.** USB meter on the battery lead (not on USB: USB power keeps light sleep off), screen
off, BLE connected, for a few minutes per step. Then turn switches on one at a time in this order:
`BOARD_COPRO_EN_DRIVE` (or `coproc-sleep`), `BOARD_PM_ENABLE`, `BOARD_PM_LIGHT_SLEEP`,
`BOARD_TOUCH_INT_WAKE`, `BOARD_BLE_SLEEP_LATENCY`. The boot log prints the power configuration
(`power:` lines), and the first screen-off says whether touch wake was armed. Put the results into
`BOARD_BATT_MA_SCREEN_ON/OFF`.

## Co-processor

The classic ESP32 runs Waveshare's Bluetooth speaker / BLE remote firmware, estimated at 20–40 mA all
the time. If you don't need that, `knob-flash coproc-sleep` replaces it with `coproc_sleep` (or, on boards
where R65 is fitted, see `BOARD_COPRO_EN_DRIVE` above). That app
puts the chip's shared pins into a harmless state and deep-sleeps until the next reset. The flasher backs
up the chip first, and the stock firmware comes back with *Restore ESP32 co-processor*.

## Battery

The board has no fuel-gauge chip and no current sensor, only a voltage divider into the S3 ADC
(GPIO1). Voltage alone is a poor guide: it sags under load, stays high for half an hour after
charging, and hardly moves between 20 and 80 %. So `batt_est.c` doesn't read the % off the voltage,
nor count down from guessed currents. It runs a small Kalman filter over a model of the cell:
- **Charge, relaxation, curve offset:** the voltage is explained as rest voltage at the present charge
  + how far this cell sits from the curve − the sag under load − what is still relaxing. A finished
  charge pins the charge at 100 %, so the voltage settling afterwards isn't read as charge gone.
- **It learns the real draw:** the average current with the screen on and off, and the cell's
  resistance, are part of the state, corrected by every reading. Starting from the guesses in
  `board_config.h` they converge in about a day of normal use and are kept in NVS (no card needed).
- **Chargers:** USB from the S3's USB link; a wall charger (no data) from the voltage rising far
  above what discharging explains. Full when the charge voltage levels off at the top.
- **What's shown:** no jitter, and on battery it only goes down (except in the first 20 minutes after a start).
- **Warnings:** a low warning at 10 %, and the screen is forced off below 3.40 V at rest.
- **See it working:** the console's `info` shows the estimate ± its uncertainty, the learned currents
  and resistance, and how far the last reading was from the model.
- **Tested against a simulated cell** (`make -C tests/host sim`): other capacity, currents, resistance
  and curve than assumed, surface charge, ADC noise and glitches, starting on battery, on USB or on a
  wall charger. Across 21 cell/usage combinations the shown % stays within 6 % of the truth (rms
  0.5–2.7 %) and never goes up on battery, where the previous method was off by 6–9 % (up to 31 %
  after starting on USB) and moved up and down hundreds of times.

**It learns your cell from an SD card** (`BOARD_BATT_LEARN 1`, the default). Insert a FAT32 microSD card:
- Every discharge (unplug → plug in, or empty) is logged once a minute to `/battlog/sNNNN.csv`; `sessions.csv` lists them.
- After each discharge that started full, it refits the screen-on/screen-off currents (least squares) and the
  voltage → % curve for **your** cell (monotonic fit, blended with what it learnt before), and stores the model in NVS.
  `model.txt` on the card shows the current fit. A few full discharges get the curve to within ~2 %.
- Without a card it runs on the generic curve. Nothing leaves the device.

`node tools/batt-sd.mjs /path/to/card/battlog` summarises the sessions and the learnt model.
For an absolute reference, measure the battery with a multimeter once and set `BOARD_BATT_CAL = multimeter / shown`.
