#include "haptic.h"
#include "board_config.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/gpio.h"
#include "esp_log.h"

static const char *TAG = "haptic";

#define REG_STATUS     0x00
#define REG_MODE       0x01
#define REG_RTP        0x02
#define REG_LIBRARY    0x03
#define REG_WAVESEQ1   0x04
#define REG_WAVESEQ2   0x05
#define REG_GO         0x0C
#define REG_OVERDRIVE  0x0D
#define REG_SUSTAINPOS 0x0E
#define REG_SUSTAINNEG 0x0F
#define REG_BREAK      0x10
#define REG_AUDIOMAX   0x13
#define REG_RATED_V    0x16
#define REG_OD_CLAMP   0x17
#define REG_FEEDBACK   0x1A
#define REG_CONTROL3   0x1D

#define MODE_INTTRIG   0x00
#define MODE_STANDBY   0x40
#define MODE_DEV_RESET 0x80

typedef struct { uint8_t effect; uint8_t library; } haptic_req_t;

static i2c_master_dev_handle_t s_dev;
static QueueHandle_t s_q;
static volatile bool s_enabled = true;
static volatile uint8_t s_library = HAPTIC_DEFAULT_LIBRARY;
static bool s_ready;
static volatile int s_power_req = -1;   /* haptic_power(): -1 nothing, 0 off, 1 on */

static void configure(void);

static esp_err_t wr(uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    return i2c_master_transmit(s_dev, b, sizeof b, 50);
}

static esp_err_t rd(uint8_t reg, uint8_t *val)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, val, 1, 50);
}

static void haptic_task(void *arg)
{
    bool standby = true, off = false;
    uint8_t current_lib = 0;
    TickType_t last_go = 0;
    for (;;) {
        haptic_req_t req;
        TickType_t wait = standby ? portMAX_DELAY : pdMS_TO_TICKS(HAPTIC_IDLE_STANDBY_MS);
        if (xQueueReceive(s_q, &req, wait) != pdTRUE) {
            wr(REG_MODE, MODE_STANDBY);
            standby = true;
            continue;
        }
        int pw = s_power_req;                  /* haptic_power(): EN line, BOARD_HAPTIC_EN_DRIVE */
        s_power_req = -1;
        if (pw == 0 && !off) {
            wr(REG_MODE, MODE_STANDBY);
            gpio_set_level(BOARD_HAPTIC_PIN_EN, 0);   /* shutdown: below standby's ~4 uA */
            off = standby = true;
        } else if (pw == 1 && off) {
            gpio_set_level(BOARD_HAPTIC_PIN_EN, 1);
            vTaskDelay(pdMS_TO_TICKS(2));
            configure();                       /* the chip may have lost its settings */
            off = false;
            standby = true;
            current_lib = 0;
        }
        if (req.effect == 0 || off) continue;  /* a power request only */
        /* Rate limit: wait out the gap, then take whatever is newest in the mailbox. */
        TickType_t since = xTaskGetTickCount() - last_go;
        if (since < pdMS_TO_TICKS(HAPTIC_MIN_GAP_MS)) {
            vTaskDelay(pdMS_TO_TICKS(HAPTIC_MIN_GAP_MS) - since);
            xQueueReceive(s_q, &req, 0);
        }
        if (standby) {
            wr(REG_MODE, MODE_INTTRIG);
            standby = false;
        }
        if (req.library != current_lib) {
            wr(REG_LIBRARY, req.library);
            current_lib = req.library;
        }
        wr(REG_WAVESEQ1, req.effect);
        wr(REG_WAVESEQ2, 0);
        wr(REG_GO, 1);
        last_go = xTaskGetTickCount();
    }
}

esp_err_t haptic_init(i2c_master_bus_handle_t bus)
{
#if BOARD_HAPTIC_EN_DRIVE
    /* Only enabled when rev_probe proved GPIO38 is an undriven input wired to EN. */
    gpio_config_t en = {
        .pin_bit_mask = 1ULL << BOARD_HAPTIC_PIN_EN,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&en));
    gpio_set_level(BOARD_HAPTIC_PIN_EN, 1);
    vTaskDelay(pdMS_TO_TICKS(2));
#endif
    i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = BOARD_HAPTIC_ADDR,
        .scl_speed_hz = BOARD_I2C_HZ,
    };
    esp_err_t err = i2c_master_bus_add_device(bus, &dc, &s_dev);
    if (err != ESP_OK) return err;

    uint8_t st = 0;
    err = rd(REG_STATUS, &st);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "DRV2605 not responding at 0x%02X (%s)", BOARD_HAPTIC_ADDR, esp_err_to_name(err));
        return err;
    }
    uint8_t id = st >> 5;
    /* TI: 3 DRV2605, 4 DRV2604, 6 DRV2604L, 7 DRV2605L. Some knobs carry a compatible chip that
     * reports 5 and plays the same ROM effects (rev_probe, Dec 2026). */
    if (id < 3 || id > 7) {
        ESP_LOGW(TAG, "unexpected device id %u", id);
        return ESP_ERR_NOT_FOUND;
    }

    /* Start from a known state: a device reset clears whatever a previous firmware left
     * behind (RostiMelk/knob does the same). The bit self-clears; ~1 ms is enough. */
    wr(REG_MODE, MODE_DEV_RESET);
    vTaskDelay(pdMS_TO_TICKS(10));
    configure();

    s_q = xQueueCreate(1, sizeof(haptic_req_t));
    if (!s_q) return ESP_ERR_NO_MEM;
    if (xTaskCreate(haptic_task, "haptic", 3072, NULL, 5, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    s_ready = true;
    ESP_LOGI(TAG, "DRV260x id %u ready (ERM %s loop, library %u)", id,
             BOARD_HAPTIC_CLOSED_LOOP ? "closed" : "open", s_library);
    return ESP_OK;
}

/* Registers after a reset or power-up: open/closed loop ERM, library, standby. */
static void configure(void)
{

    uint8_t fb = 0, c3 = 0;
    wr(REG_MODE, MODE_INTTRIG);
    wr(REG_RTP, 0);
    wr(REG_OVERDRIVE, 0);
    wr(REG_SUSTAINPOS, 0);
    wr(REG_SUSTAINNEG, 0);
    wr(REG_BREAK, 0);
    wr(REG_AUDIOMAX, 0x64);
    rd(REG_FEEDBACK, &fb);
    wr(REG_FEEDBACK, fb & 0x7F);        /* N_ERM_LRA = 0 -> ERM */
    rd(REG_CONTROL3, &c3);
#if BOARD_HAPTIC_CLOSED_LOOP
    /* ERM closed loop with the voltages RostiMelk/knob uses: rated ~1.8 V, clamp ~3.0 V. */
    wr(REG_RATED_V, 0x53);
    wr(REG_OD_CLAMP, 0x89);
    wr(REG_CONTROL3, c3 & ~0x20);       /* ERM_OPEN_LOOP = 0 */
#else
    /* Vendor demos (SensorLib initImpl): ERM open loop, chip default clamp (~3 V). */
    wr(REG_CONTROL3, c3 | 0x20);        /* ERM_OPEN_LOOP = 1 */
#endif
    wr(REG_LIBRARY, s_library);
    wr(REG_MODE, MODE_STANDBY);
}

void haptic_power(bool on)
{
#if BOARD_HAPTIC_EN_DRIVE
    if (!s_ready) return;
    s_power_req = on ? 1 : 0;
    haptic_req_t r = { .effect = 0, .library = s_library };
    xQueueOverwrite(s_q, &r);           /* a newer effect may replace it: the task still sees s_power_req */
#else
    (void)on;                           /* EN isn't ours: the idle standby (~4 uA) is all we have */
#endif
}

bool haptic_ready(void) { return s_ready; }

void haptic_play(haptic_effect_t effect)
{
    if (!s_ready || !s_enabled) return;
    haptic_req_t r = { .effect = (uint8_t)effect, .library = s_library };
    xQueueOverwrite(s_q, &r);           /* 1-slot mailbox: newest request wins */
}

void haptic_set_enabled(bool on) { s_enabled = on; }
bool haptic_enabled(void) { return s_enabled; }

void haptic_set_library(uint8_t lib)
{
    /* 1..5 are the ERM libraries. Library 6 (LRA) needs LRA closed-loop setup + auto-calibration. */
    if (lib >= 1 && lib <= 5) s_library = lib;
}
