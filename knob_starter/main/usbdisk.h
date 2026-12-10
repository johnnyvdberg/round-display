/*
 * usbdisk.h — "USB drive" mode: the TF card shows up on the computer as a USB stick.
 *
 * Turn it on with BOARD_USB_DISK in board_config.h. From a button in your UI, call
 * ui_open_usb_drive() (ui.h): it starts the mode and shows a screen with the state and a Done
 * button. Or use this API directly:
 *
 *   usbdisk_start()    ask for USB drive mode. Returns at once; safe from LVGL event callbacks.
 *   usbdisk_state()    poll it to show progress (an lv_timer is fine).
 *   usbdisk_finish()   leave USB drive mode: the knob restarts.
 *   usbdisk_service()  the app task calls this every loop; it does the actual switch-over.
 *
 * How it works, and what it costs:
 *   - The card is either the firmware's (FAT at /sdcard, battery logs) or the computer's, never
 *     both: two writers on one FAT corrupt it. On start the app task unmounts /sdcard (battery
 *     logging stops), and the card is handed to TinyUSB as raw sectors. Nothing is ever formatted.
 *   - The S3 has one USB port. It normally runs the USB-Serial/JTAG console (logs, knob-flash);
 *     USB drive mode switches it to the USB-OTG controller, so the console and knob-flash cannot
 *     see the S3 until the mode ends. To flash while it is on, hold BOOT and plug in.
 *   - Ending the mode restarts the knob. That puts the port back on USB-Serial/JTAG and remounts
 *     the card cleanly. The restart takes about a second.
 *   - The USB-C plug orientation selects the chip (CH445P switch): if the computer shows no drive,
 *     flip the plug.
 *   - Full-speed USB: about 1 MB/s. Fine for logs and settings files, slow for big media.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    USBDISK_OFF,          /* normal: the firmware owns the card                          */
    USBDISK_STARTING,     /* requested; the app task is switching over                   */
    USBDISK_WAITING,      /* drive ready, no computer yet (or the plug is the other way)  */
    USBDISK_CONNECTED,    /* the computer has the drive                                   */
    USBDISK_EJECTED,      /* the computer ejected it: safe to finish                     */
    USBDISK_FINISHING,    /* restarting                                                  */
    USBDISK_FAILED,       /* could not start (see the log); finish restarts               */
} usbdisk_state_t;

/* ESP_OK: requested. ESP_ERR_NOT_SUPPORTED: BOARD_USB_DISK is 0. ESP_ERR_NOT_FOUND: no SD card.
 * ESP_ERR_INVALID_STATE: already on. */
esp_err_t       usbdisk_start(void);
void            usbdisk_finish(void);
usbdisk_state_t usbdisk_state(void);
bool            usbdisk_active(void);      /* any state but USBDISK_OFF */
void            usbdisk_service(void);

/* What the last USB drive session did, kept across the restart that ends it (RTC memory):
 * the console prints it with "sd last". valid is false after a power-on. */
typedef struct {
    bool     valid;
    uint32_t reads, read_sectors, read_errs, read_max_us;
    uint64_t read_us;
    uint32_t writes, write_sectors, write_errs, write_max_us;
    uint64_t write_us;
    uint32_t mounts, unready, last_err_lba;
    int32_t  last_err_code;
    uint32_t card_khz, card_width;
} usbdisk_stats_t;
usbdisk_stats_t usbdisk_last_stats(void);
