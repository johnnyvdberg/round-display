/* ota.h — firmware updates from the project's GitHub releases, over Wi-Fi.
 *
 * Settings -> Update restarts the knob into update mode, the way the radar is its own mode: no
 * Bluetooth, no Home Assistant screens, so the download, TLS and the flash writes have the RAM
 * to themselves. It joins the saved network, reads the latest release's version.json (version,
 * size and SHA-256 of knob_starter_app.bin), and offers the release if it is newer than what
 * runs. Install writes it into the other app slot with ESP-IDF's esp_https_ota, reads it back to
 * check the SHA-256, and only then makes it the slot to boot. Exit, or 5 minutes left alone,
 * restarts into normal mode. A crash in update mode does too.
 *
 * The new version has to prove itself (bootloader rollback): the app task marks it good after
 * it has run 30 s, or when it restarts on purpose after 5 s (opening the radar, say). A crash or
 * reset before that, and the bootloader starts the previous version again; the update screen
 * then says the release failed to start here.
 *
 * Nothing touches the running slot, so a power cut or a lost connection mid-update leaves the
 * knob as it was. USB (knob-flash) remains the way back from anything else.
 */
#pragma once
#include <stdbool.h>

typedef enum { OTA_BOOT_NONE, OTA_BOOT_CHECK, OTA_BOOT_INSTALL } ota_boot_t;

ota_boot_t  ota_boot_requested(void);   /* at boot: update mode was asked for (asks once) */
void        ota_request(bool install);  /* restart into update mode; install: without asking, if newer */
void        ota_start(bool install);    /* in update mode, after display_start(); no lock held */
bool        ota_active(void);           /* in update mode */

void        ota_health_start(void);     /* normal and radar mode, early: a new version on trial? */
void        ota_health_service(void);   /* the app task, every loop: marks it good after 30 s */
/* normal and radar mode: the app checks its own image in the background after 15 s (the
 * bootloader doesn't); damaged: the other copy boots next, and (notify) the status line says so */
void        ota_selfcheck_start(bool notify);

const char *ota_console(int argc, char **argv);   /* the console's ota command: NULL or an error */
