/*
 * usbdisk.c — USB drive mode: the TF card as a USB mass-storage device (see usbdisk.h).
 *
 * TinyUSB is used directly with our own MSC callbacks, not esp_tinyusb's storage layer: that
 * layer formats the card when FAT fails to mount (an exFAT or blank card) and remounts it on
 * eject. Here the card is only ever passed through as raw sectors.
 */
#include "usbdisk.h"
#include "board_config.h"

#if BOARD_USB_DISK
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include "esp_private/usb_phy.h"
#include "tusb.h"
#include "sdcard.h"
#include "batlearn.h"
#include "power.h"

static const char *TAG = "usbdisk";

static volatile usbdisk_state_t s_state = USBDISK_OFF;
static volatile bool s_finish_req;
static sdmmc_card_t *s_card;
static usb_phy_handle_t s_phy;
static bool s_usb_up;

#define STATS_MAGIC 0x55534244u
static RTC_NOINIT_ATTR uint32_t s_stats_magic;
static RTC_NOINIT_ATTR usbdisk_stats_t s_stats;

usbdisk_stats_t usbdisk_last_stats(void)
{
    usbdisk_stats_t st = s_stats;
    st.valid = s_stats_magic == STATS_MAGIC;
    return st;
}

static void stat_io(bool write, uint32_t lba, uint32_t n, int64_t us, esp_err_t e)
{
    uint32_t u = (uint32_t)us;
    if (write) {
        s_stats.writes++; s_stats.write_sectors += n; s_stats.write_us += u;
        if (u > s_stats.write_max_us) s_stats.write_max_us = u;
    } else {
        s_stats.reads++; s_stats.read_sectors += n; s_stats.read_us += u;
        if (u > s_stats.read_max_us) s_stats.read_max_us = u;
    }
    if (e != ESP_OK) {
        if (write) s_stats.write_errs++; else s_stats.read_errs++;
        s_stats.last_err_lba = lba;
        s_stats.last_err_code = e;
    }
}

esp_err_t usbdisk_start(void)
{
    if (s_state != USBDISK_OFF) return ESP_ERR_INVALID_STATE;
    if (!sdcard_ok()) return ESP_ERR_NOT_FOUND;
    s_state = USBDISK_STARTING;              /* usbdisk_service() picks it up */
    return ESP_OK;
}

void            usbdisk_finish(void) { if (s_state != USBDISK_OFF) s_finish_req = true; }
usbdisk_state_t usbdisk_state(void)  { return s_state; }
bool            usbdisk_active(void) { return s_state != USBDISK_OFF; }

/* ---------------------------------------------------------- USB device ---- */
static void usb_task(void *arg)
{
    for (;;) tud_task();                      /* blocks until there is USB work */
}

static esp_err_t usb_up(void)
{
    const usb_phy_config_t phy = {
        .controller = USB_PHY_CTRL_OTG,       /* takes the internal PHY from USB-Serial/JTAG */
        .target = USB_PHY_TARGET_INT,
        .otg_mode = USB_OTG_MODE_DEVICE,
        .otg_speed = USB_PHY_SPEED_FULL,
    };
    esp_err_t err = usb_new_phy(&phy, &s_phy);
    if (err != ESP_OK) return err;
    if (!tusb_init()) return ESP_FAIL;
    if (xTaskCreatePinnedToCore(usb_task, "usb", 4096, NULL, 5, NULL, 0) != pdPASS) return ESP_ERR_NO_MEM;
    s_usb_up = true;
    return ESP_OK;
}

/* Runs in the app task: the same task that writes the battery logs, so no file is open now. */
void usbdisk_service(void)
{
    if (s_state == USBDISK_STARTING) {
        power_keep_awake(true);               /* USB can't work in light sleep; until restart */
        batlearn_sd_detach();                 /* stop logging before the file system goes */
        esp_err_t err = sdcard_release();
        if (err == ESP_OK) {
            s_card = sdcard_open_raw();
            memset(&s_stats, 0, sizeof s_stats);
            s_stats_magic = STATS_MAGIC;
            if (s_card) {
                s_stats.card_khz = (uint32_t)s_card->real_freq_khz;
                s_stats.card_width = 1u << s_card->log_bus_width;
            }
            err = s_card ? usb_up() : ESP_FAIL;
        }
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "SD card on USB: %llu MB. The console is off until restart.",
                     ((unsigned long long)s_card->csd.capacity * s_card->csd.sector_size) >> 20);
            s_state = USBDISK_WAITING;
        } else {
            ESP_LOGE(TAG, "USB drive mode failed: %s", esp_err_to_name(err));
            s_state = USBDISK_FAILED;
        }
    }
    if (s_finish_req && s_state != USBDISK_FINISHING) {
        s_state = USBDISK_FINISHING;
        if (s_usb_up) tud_disconnect();       /* drive disappears from the computer */
        vTaskDelay(pdMS_TO_TICKS(300));       /* last status write + the screen update */
        esp_restart();                        /* USB-Serial/JTAG and /sdcard come back */
    }
}

/* ------------------------------------------------------------ descriptors ---- */
static const tusb_desc_device_t s_dev_desc = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = 0x00,                     /* class per interface */
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0x303A,                       /* Espressif */
    .idProduct = 0x4002,                      /* Espressif's TinyUSB MSC-only PID */
    .bcdDevice = 0x0100,
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};

#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_MSC_DESC_LEN)
static const uint8_t s_cfg_desc[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, CONFIG_TOTAL_LEN, 0x00, 100),
    TUD_MSC_DESCRIPTOR(0, 4, 0x01, 0x81, 64),
};

const uint8_t *tud_descriptor_device_cb(void) { return (const uint8_t *)&s_dev_desc; }
const uint8_t *tud_descriptor_configuration_cb(uint8_t index) { return s_cfg_desc; }

const uint16_t *tud_descriptor_string_cb(uint8_t index, uint16_t langid)
{
    static uint16_t buf[33];
    char serial[13];
    const char *s;
    switch (index) {
    case 0: buf[0] = (TUSB_DESC_STRING << 8) | 4; buf[1] = 0x0409; return buf;   /* English */
    case 1: s = "round-display"; break;
    case 2: s = "Knob SD card"; break;
    case 3: {
        uint8_t mac[6];
        esp_read_mac(mac, ESP_MAC_WIFI_STA);  /* the S3's MAC, as knob-flash shows it */
        for (int i = 0; i < 6; i++) {
            serial[i * 2]     = "0123456789ABCDEF"[mac[i] >> 4];
            serial[i * 2 + 1] = "0123456789ABCDEF"[mac[i] & 15];
        }
        serial[12] = 0;
        s = serial;
        break;
    }
    case 4: s = "SD card"; break;
    default: return NULL;
    }
    size_t n = strlen(s);
    if (n > 32) n = 32;
    for (size_t i = 0; i < n; i++) buf[1 + i] = (uint8_t)s[i];
    buf[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * n + 2));
    return buf;
}

/* ------------------------------------------------------------ connection ---- */
void tud_mount_cb(void)  { s_stats.mounts++; if (s_state == USBDISK_WAITING) s_state = USBDISK_CONNECTED; }
void tud_umount_cb(void) { if (s_state == USBDISK_CONNECTED) s_state = USBDISK_WAITING; }

/* ------------------------------------------------------------------- MSC ---- */
static void pad_copy(uint8_t *dst, const char *src, size_t len)   /* SCSI: space padded */
{
    memset(dst, ' ', len);
    memcpy(dst, src, strnlen(src, len));
}

void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor_id[8], uint8_t product_id[16], uint8_t product_rev[4])
{
    pad_copy(vendor_id, "Knob", 8);
    pad_copy(product_id, "SD card", 16);
    pad_copy(product_rev, "1.0", 4);
}

bool tud_msc_test_unit_ready_cb(uint8_t lun)
{
    if (s_card && s_state == USBDISK_CONNECTED) return true;
    s_stats.unready++;
    /* Ejected (or finishing): report "no medium", like a card reader with the card pulled. */
    tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00);
    return false;
}

void tud_msc_capacity_cb(uint8_t lun, uint32_t *block_count, uint16_t *block_size)
{
    *block_count = s_card ? (uint32_t)s_card->csd.capacity : 0;
    *block_size = s_card ? (uint16_t)s_card->csd.sector_size : 512;
}

bool tud_msc_start_stop_cb(uint8_t lun, uint8_t power_condition, bool start, bool load_eject)
{
    if (load_eject) {
        if (!start && s_state == USBDISK_CONNECTED) {
            s_state = USBDISK_EJECTED;
            ESP_LOGI(TAG, "ejected by the computer");
        } else if (start && s_state == USBDISK_EJECTED) {
            s_state = USBDISK_CONNECTED;      /* reloaded, e.g. by a disk utility */
        }
    }
    return true;
}

int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer, uint32_t bufsize)
{
    const uint32_t ss = s_card->csd.sector_size;
    if (offset % ss || bufsize % ss) return -1;
    int64_t t = esp_timer_get_time();
    esp_err_t e = sdmmc_read_sectors(s_card, buffer, lba + offset / ss, bufsize / ss);
    stat_io(false, lba + offset / ss, bufsize / ss, esp_timer_get_time() - t, e);
    return e == ESP_OK ? (int32_t)bufsize : -1;
}

int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buffer, uint32_t bufsize)
{
    const uint32_t ss = s_card->csd.sector_size;
    if (offset % ss || bufsize % ss) return -1;
    /* Synchronous: when the computer gets "done", the sectors are on the card. */
    int64_t t = esp_timer_get_time();
    esp_err_t e = sdmmc_write_sectors(s_card, buffer, lba + offset / ss, bufsize / ss);
    stat_io(true, lba + offset / ss, bufsize / ss, esp_timer_get_time() - t, e);
    return e == ESP_OK ? (int32_t)bufsize : -1;
}

int32_t tud_msc_scsi_cb(uint8_t lun, const uint8_t scsi_cmd[16], void *buffer, uint16_t bufsize)
{
    if (scsi_cmd[0] == SCSI_CMD_PREVENT_ALLOW_MEDIUM_REMOVAL) return 0;
    tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00);   /* invalid command */
    return -1;
}

#else  /* !BOARD_USB_DISK */

esp_err_t       usbdisk_start(void)   { return ESP_ERR_NOT_SUPPORTED; }
void            usbdisk_finish(void)  {}
usbdisk_state_t usbdisk_state(void)   { return USBDISK_OFF; }
bool            usbdisk_active(void)  { return false; }
usbdisk_stats_t usbdisk_last_stats(void) { return (usbdisk_stats_t){ 0 }; }
void            usbdisk_service(void) {}

#endif
