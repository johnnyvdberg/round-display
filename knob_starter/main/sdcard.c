#include "sdcard.h"
#include "board_config.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/sdmmc_host.h"
#include "esp_log.h"
#include <stdlib.h>

static const char *TAG = "sdcard";
static sdmmc_card_t *s_card;
static int s_width = 4;                   /* sdcard_set_width(): 1 for a card with a bad DAT1-3 */

static sdmmc_slot_config_t slot_config(void)
{
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = s_width;
    slot.clk = BOARD_SD_PIN_CLK;
    slot.cmd = BOARD_SD_PIN_CMD;
    slot.d0 = BOARD_SD_PIN_D0;
    slot.d1 = BOARD_SD_PIN_D1;
    slot.d2 = BOARD_SD_PIN_D2;
    slot.d3 = BOARD_SD_PIN_D3;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    return slot;
}

esp_err_t sdcard_mount(void)
{
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot = slot_config();

    const esp_vfs_fat_sdmmc_mount_config_t mc = {
        .format_if_mount_failed = false,      /* never wipe a card that has your files on it */
        .max_files = 4,
        .allocation_unit_size = 16 * 1024,
    };
    esp_err_t err = esp_vfs_fat_sdmmc_mount(SDCARD_MOUNT, &host, &slot, &mc, &s_card);
    if (err != ESP_OK) {
        s_card = NULL;
        ESP_LOGW(TAG, "no usable SD card (%s): battery learning is off", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "SD card mounted: %s, %llu MB", s_card->cid.name,
             ((unsigned long long)s_card->csd.capacity * s_card->csd.sector_size) >> 20);
    return ESP_OK;
}

bool sdcard_ok(void) { return s_card != NULL; }
void sdcard_set_width(int w) { s_width = w == 1 ? 1 : 4; }
sdmmc_card_t *sdcard_card(void) { return s_card; }

esp_err_t sdcard_release(void)
{
    if (!s_card) return ESP_ERR_INVALID_STATE;
    esp_err_t err = esp_vfs_fat_sdcard_unmount(SDCARD_MOUNT, s_card);   /* also deinits the host */
    s_card = NULL;
    return err;
}

sdmmc_card_t *sdcard_open_raw(void)
{
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot = slot_config();
    sdmmc_card_t *card = calloc(1, sizeof *card);
    if (!card) return NULL;
    esp_err_t err = sdmmc_host_init();
    if (err == ESP_OK) err = sdmmc_host_init_slot(host.slot, &slot);
    if (err == ESP_OK) err = sdmmc_card_init(&host, card);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "card init for USB failed: %s", esp_err_to_name(err));
        sdmmc_host_deinit();
        free(card);
        return NULL;
    }
    return card;
}
