#include "audio.h"
#include "board_config.h"

#if !BOARD_HAS_S3_AUDIO
esp_err_t audio_init(void) { return ESP_ERR_NOT_SUPPORTED; }
void audio_beep(uint16_t hz, uint16_t ms, uint8_t volume_pct) { (void)hz; (void)ms; (void)volume_pct; }
#else
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/i2s_std.h"
#include "esp_log.h"

static const char *TAG = "audio";
#define RATE 44100

typedef struct { uint16_t hz, ms; uint8_t vol; } beep_t;
static i2s_chan_handle_t s_tx;
static QueueHandle_t s_q;

static void audio_task(void *arg)
{
    static int16_t buf[256];
    for (;;) {
        beep_t b;
        xQueueReceive(s_q, &b, portMAX_DELAY);
        uint32_t total = (uint32_t)RATE * b.ms / 1000, done = 0;
        float amp = 32767.0f * b.vol / 100.0f, ph = 0, step = 2.0f * (float)M_PI * b.hz / RATE;
        while (done < total) {
            size_t n = total - done < 256 ? total - done : 256;
            for (size_t i = 0; i < n; i++) {
                float env = 1.0f;                              /* 5 ms fade in/out: no clicks */
                uint32_t k = done + i, fade = RATE / 200;
                if (k < fade) env = (float)k / fade;
                else if (total - k < fade) env = (float)(total - k) / fade;
                buf[i] = (int16_t)(amp * env * sinf(ph));
                ph += step;
                if (ph > 2.0f * (float)M_PI) ph -= 2.0f * (float)M_PI;
            }
            size_t w;
            i2s_channel_write(s_tx, buf, n * sizeof(int16_t), &w, portMAX_DELAY);
            done += n;
        }
        /* flush silence so the DAC doesn't hold the last sample */
        for (size_t i = 0; i < 256; i++) buf[i] = 0;
        size_t w;
        i2s_channel_write(s_tx, buf, sizeof buf, &w, portMAX_DELAY);
    }
}

esp_err_t audio_init(void)
{
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    cc.auto_clear = true;
    esp_err_t err = i2s_new_channel(&cc, &s_tx, NULL);
    if (err != ESP_OK) return err;
    /* Same slot format as the vendor 07_Audio_Test (MSB-justified, mono, 16 bit). */
    i2s_std_config_t sc = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_STD_MSB_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = BOARD_I2S_PIN_BCLK,
            .ws   = BOARD_I2S_PIN_WS,
            .dout = BOARD_I2S_PIN_DOUT,
            .din  = I2S_GPIO_UNUSED,
        },
    };
    if ((err = i2s_channel_init_std_mode(s_tx, &sc)) != ESP_OK) return err;
    if ((err = i2s_channel_enable(s_tx)) != ESP_OK) return err;
    s_q = xQueueCreate(4, sizeof(beep_t));
    if (!s_q || xTaskCreate(audio_task, "audio", 3072, NULL, 3, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    ESP_LOGI(TAG, "I2S out on BCLK=%d WS=%d DOUT=%d", BOARD_I2S_PIN_BCLK, BOARD_I2S_PIN_WS, BOARD_I2S_PIN_DOUT);
    return ESP_OK;
}

void audio_beep(uint16_t hz, uint16_t ms, uint8_t volume_pct)
{
    if (!s_q) return;
    beep_t b = { hz, ms, volume_pct > 100 ? 100 : volume_pct };
    xQueueSend(s_q, &b, 0);
}
#endif
