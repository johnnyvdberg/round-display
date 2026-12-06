#include "touch.h"
#include "board_config.h"
#include "esp_log.h"

static const char *TAG = "touch";
static i2c_master_dev_handle_t s_dev;

esp_err_t touch_init(i2c_master_bus_handle_t bus)
{
    i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BOARD_TOUCH_ADDR,
        .scl_speed_hz = BOARD_I2C_HZ,
    };
    esp_err_t err = i2c_master_bus_add_device(bus, &dc, &s_dev);
    if (err != ESP_OK) return err;
    /* Register 0x00 = 0: normal operating mode (same as the vendor demo). The CST816 may
     * be asleep and NACK until touched; that is not fatal, reads will start working later. */
    uint8_t b[2] = { 0x00, 0x00 };
    err = i2c_master_transmit(s_dev, b, sizeof b, 50);
    if (err != ESP_OK) ESP_LOGW(TAG, "CST816 did not ACK yet (%s); will keep polling", esp_err_to_name(err));
    return ESP_OK;
}

/* CST816 IrqCtl (0xFA): EnTouch (bit 6) + EnChange (bit 5): INT pulses low while a finger is
 * down, also from the chip's own auto-sleep (which is left on: it needs no TP_RST to leave).
 * The chip NACKs while it sleeps, so this is retried at every screen-off; false if not ACKed. */
bool touch_enable_int(void)
{
    if (!s_dev) return false;
    uint8_t b[2] = { 0xFA, 0x60 };
    return i2c_master_transmit(s_dev, b, sizeof b, 20) == ESP_OK;
}

bool touch_read(uint16_t *x, uint16_t *y)
{
    if (!s_dev) return false;
    uint8_t reg = 0x00, d[7] = {0};
    if (i2c_master_transmit_receive(s_dev, &reg, 1, d, sizeof d, 20) != ESP_OK) return false;
    if (d[2] == 0) return false;                        /* number of touch points */
    uint16_t tx = (uint16_t)(((d[3] & 0x0F) << 8) | d[4]);
    uint16_t ty = (uint16_t)(((d[5] & 0x0F) << 8) | d[6]);
    *x = tx < BOARD_LCD_H_RES ? tx : BOARD_LCD_H_RES - 1;
    *y = ty < BOARD_LCD_V_RES ? ty : BOARD_LCD_V_RES - 1;
    return true;
}
