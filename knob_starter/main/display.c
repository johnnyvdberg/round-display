/*
 * display.c — ST77916 (360x360, QSPI) + LVGL 8.4 port.
 *
 * Based on Waveshare ESP-IDF/08_LVGL_Test, extended with items from the ST77916 datasheet V1.0:
 *   - Tearing-effect sync: TEON (35h, V-blank mode) is sent in init; the TE pin (GPIO48) is
 *     read as an interrupt input and every refresh cycle starts right after a V-blank pulse.
 *     A full 360x360 write takes ~13 ms at 40 MHz, faster than the ~16-18 ms panel scan, so a
 *     frame started at V-blank stays ahead of the scan line (datasheet sec. 9.5.3).
 *     If no TE pulses arrive (different panel revision), sync turns itself off.
 *   - Sleep: DISPOFF + SLPIN, honouring "5 ms before new commands" and "120 ms after Sleep Out
 *     before Sleep In". Panel RAM keeps its contents, so wake is instant (SLPOUT + DISPON).
 *   - COLMOD is set explicitly to RGB565 (power-on default is 18-bit) in lcd_init_cmds.h.
 *   - The even-coordinate rounder is optional (BOARD_LCD_EVEN_ALIGN): the datasheet has no
 *     alignment rule for CASET/RASET.
 *
 * Other notes:
 *   - QSPI clock stays at the driver's 40 MHz: the datasheet's 16 ns minimum write cycle caps the
 *     bus at ~62.5 MHz, and the S3's SPI clock divides from 80 MHz, so 40 MHz is the highest
 *     legal setting.
 *   - Draw buffers: 2 x 1/10 screen in internal DMA RAM.
 *   - CONFIG_LV_COLOR_16_SWAP=y: the panel expects big-endian RGB565.
 */
#include "display.h"
#include "board_config.h"
#include "touch.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "lvgl.h"
#include "esp_lcd_sh8601.h"
#include "lcd_init_cmds.h"

static const char *TAG = "display";

#define LVGL_TICK_MS        2
#define LVGL_TASK_MIN_MS    5
#define LVGL_TASK_MAX_MS    500
#define LVGL_BUF_LINES      (BOARD_LCD_V_RES / 10)
#define QSPI_WRITE_CMD      0x02            /* ST77916 sec. 8.8.5: 0x02, then 0x00 cmd 0x00 */

static SemaphoreHandle_t s_lvgl_mux;
static esp_lcd_panel_io_handle_t s_io;
static volatile int s_bl_pending = -1;     /* duty to apply once real frames are on the glass */
static uint8_t s_bl_duty = 255;

/* stats */
static volatile uint32_t s_frames, s_pixels;

/* tearing effect */
static SemaphoreHandle_t s_te_sem;
static volatile uint32_t s_te_count;
static bool s_te_ok;
static bool s_cycle_started;

/* sleep */
static volatile bool s_asleep;
static int64_t s_last_slpout_us;

/* ---------------------------------------------------------- backlight ---- */
static void backlight_init(uint8_t duty)
{
    const ledc_timer_config_t tc = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_8_BIT,
        .timer_num = LEDC_TIMER_3,
        .freq_hz = 50 * 1000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t cc = {
        .gpio_num = BOARD_LCD_PIN_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_1,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_3,
        .duty = duty,
        .hpoint = 0,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&tc));
    ESP_ERROR_CHECK(ledc_channel_config(&cc));
}

void display_set_backlight(uint8_t duty)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1);
}

/* ------------------------------------------------------- panel commands ---- */
static void panel_cmd(uint8_t cmd)
{
    /* Same encoding the SH8601 driver uses for QSPI: opcode 0x02, 24-bit address 00 cmd 00.
     * The SPI panel IO waits for queued colour transfers before sending a parameter. */
    esp_lcd_panel_io_tx_param(s_io, (QSPI_WRITE_CMD << 24) | ((int)cmd << 8), NULL, 0);
}

/* ------------------------------------------------------- tearing effect ---- */
static void IRAM_ATTR te_isr(void *arg)
{
    s_te_count++;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_te_sem, &woken);
    if (woken) portYIELD_FROM_ISR();
}

static void te_start(void)
{
    s_te_sem = xSemaphoreCreateBinary();
    gpio_config_t c = {
        .pin_bit_mask = 1ULL << BOARD_LCD_PIN_TE,
        .mode = GPIO_MODE_INPUT,                  /* panel output: never drive it */
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_POSEDGE,           /* high = V-blank (tvdh, datasheet sec. 9.5) */
    };
    ESP_ERROR_CHECK(gpio_config(&c));
    esp_err_t e = gpio_install_isr_service(0);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) ESP_ERROR_CHECK(e);
    ESP_ERROR_CHECK(gpio_isr_handler_add(BOARD_LCD_PIN_TE, te_isr, NULL));

    /* Expect ~6 pulses in 100 ms at 56-60 Hz. Fewer: TE not wired/enabled on this panel. */
    s_te_count = 0;
    vTaskDelay(pdMS_TO_TICKS(100));
    uint32_t n = s_te_count;
    s_te_ok = n >= 3;
    if (s_te_ok) {
        ESP_LOGI(TAG, "TE sync on: %lu pulses/100 ms (~%lu Hz panel refresh)", (unsigned long)n, (unsigned long)n * 10);
    } else {
        gpio_isr_handler_remove(BOARD_LCD_PIN_TE);
        gpio_set_intr_type(BOARD_LCD_PIN_TE, GPIO_INTR_DISABLE);
        ESP_LOGW(TAG, "no TE pulses on GPIO%d (%lu): frames are not synced", BOARD_LCD_PIN_TE, (unsigned long)n);
    }
}

/* --------------------------------------------------------- LVGL glue ---- */
static bool flush_ready_cb(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx)
{
    lv_disp_flush_ready((lv_disp_drv_t *)ctx);
    return false;
}

static void flush_cb(lv_disp_drv_t *drv, const lv_area_t *a, lv_color_t *px)
{
    esp_lcd_panel_handle_t panel = (esp_lcd_panel_handle_t)drv->user_data;
#if BOARD_LCD_TE_SYNC
    if (s_te_ok && !s_cycle_started) {
        xSemaphoreTake(s_te_sem, 0);                         /* drop a stale pulse        */
        xSemaphoreTake(s_te_sem, pdMS_TO_TICKS(25));         /* wait for the next V-blank */
    }
#endif
    s_cycle_started = true;
    s_pixels += (uint32_t)(a->x2 - a->x1 + 1) * (uint32_t)(a->y2 - a->y1 + 1);
    if (lv_disp_flush_is_last(drv)) {
        s_cycle_started = false;
        s_frames++;
    }
    esp_lcd_panel_draw_bitmap(panel, a->x1, a->y1, a->x2 + 1, a->y2 + 1, px);
}

#if BOARD_LCD_EVEN_ALIGN
static void rounder_cb(lv_disp_drv_t *drv, lv_area_t *a)
{
    a->x1 = (a->x1 >> 1) << 1;
    a->y1 = (a->y1 >> 1) << 1;
    a->x2 = ((a->x2 >> 1) << 1) + 1;
    a->y2 = ((a->y2 >> 1) << 1) + 1;
}
#endif

static void touch_cb(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    uint16_t x, y;
    if (touch_read(&x, &y)) {
#ifdef BOARD_LCD_ROTATE_90
        data->point.x = y;
        data->point.y = BOARD_LCD_V_RES - 1 - x;
#else
        data->point.x = x;
        data->point.y = y;
#endif
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

static void tick_cb(void *arg) { lv_tick_inc(LVGL_TICK_MS); }

bool display_lock(int timeout_ms)
{
    TickType_t t = timeout_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTakeRecursive(s_lvgl_mux, t) == pdTRUE;
}

void display_unlock(void) { xSemaphoreGiveRecursive(s_lvgl_mux); }

static void lvgl_task(void *arg)
{
    uint32_t delay = LVGL_TASK_MAX_MS;
    int passes = 0;
    for (;;) {
        if (s_asleep) {                           /* nothing is visible: don't render */
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (display_lock(-1)) {
            delay = lv_timer_handler();
            display_unlock();
        }
        /* The panel RAM holds noise after power-up. Keep the backlight off until LVGL has
         * pushed the UI (two handler passes: render + DMA done), then switch it on. */
        if (s_bl_pending >= 0) {
            if (++passes >= 2) {
                display_set_backlight((uint8_t)s_bl_pending);
                s_bl_pending = -1;
                passes = 0;
            }
        }
        if (delay > LVGL_TASK_MAX_MS) delay = LVGL_TASK_MAX_MS;
        if (delay < LVGL_TASK_MIN_MS) delay = LVGL_TASK_MIN_MS;
        vTaskDelay(pdMS_TO_TICKS(delay));
    }
}

/* ------------------------------------------------------------ start ---- */
esp_err_t display_start(void)
{
    static lv_disp_draw_buf_t draw_buf;
    static lv_disp_drv_t disp_drv;
    static lv_indev_drv_t indev_drv;

    backlight_init(0);                            /* dark until the first frame */

    const spi_bus_config_t bus = SH8601_PANEL_BUS_QSPI_CONFIG(
        BOARD_LCD_PIN_PCLK, BOARD_LCD_PIN_D0, BOARD_LCD_PIN_D1, BOARD_LCD_PIN_D2, BOARD_LCD_PIN_D3,
        BOARD_LCD_H_RES * BOARD_LCD_V_RES * sizeof(uint16_t));   /* same as vendor demo */
    ESP_ERROR_CHECK(spi_bus_initialize(BOARD_LCD_HOST, &bus, SPI_DMA_CH_AUTO));

    const esp_lcd_panel_io_spi_config_t io_cfg =
        SH8601_PANEL_IO_QSPI_CONFIG(BOARD_LCD_PIN_CS, flush_ready_cb, &disp_drv);
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)BOARD_LCD_HOST, &io_cfg, &s_io));

    sh8601_vendor_config_t vendor = {
        .init_cmds = s_lcd_init_cmds,
        .init_cmds_size = sizeof(s_lcd_init_cmds) / sizeof(s_lcd_init_cmds[0]),
        .flags = { .use_qspi_interface = 1 },
    };
    esp_lcd_panel_handle_t panel = NULL;
    const esp_lcd_panel_dev_config_t pcfg = {
        .reset_gpio_num = BOARD_LCD_PIN_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_sh8601(s_io, &pcfg, &panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    s_last_slpout_us = esp_timer_get_time();      /* init table ends with SLPOUT */

#if BOARD_LCD_TE_SYNC
    te_start();
#endif

    lv_init();
    size_t buf_px = BOARD_LCD_H_RES * LVGL_BUF_LINES;
    lv_color_t *b1 = heap_caps_malloc(buf_px * sizeof(lv_color_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    lv_color_t *b2 = heap_caps_malloc(buf_px * sizeof(lv_color_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!b1 || !b2) return ESP_ERR_NO_MEM;
    lv_disp_draw_buf_init(&draw_buf, b1, b2, buf_px);

    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res = BOARD_LCD_H_RES;
    disp_drv.ver_res = BOARD_LCD_V_RES;
    disp_drv.flush_cb = flush_cb;
#if BOARD_LCD_EVEN_ALIGN
    disp_drv.rounder_cb = rounder_cb;
#endif
    disp_drv.draw_buf = &draw_buf;
    disp_drv.user_data = panel;
    lv_disp_t *disp = lv_disp_drv_register(&disp_drv);

    lv_indev_drv_init(&indev_drv);
    indev_drv.type = LV_INDEV_TYPE_POINTER;
    indev_drv.disp = disp;
    indev_drv.read_cb = touch_cb;
    lv_indev_drv_register(&indev_drv);

    const esp_timer_create_args_t ta = { .callback = tick_cb, .name = "lv_tick" };
    esp_timer_handle_t tick;
    ESP_ERROR_CHECK(esp_timer_create(&ta, &tick));
    ESP_ERROR_CHECK(esp_timer_start_periodic(tick, LVGL_TICK_MS * 1000));

    s_lvgl_mux = xSemaphoreCreateRecursiveMutex();
    if (!s_lvgl_mux) return ESP_ERR_NO_MEM;
    if (xTaskCreatePinnedToCore(lvgl_task, "lvgl", 6 * 1024, NULL, 2, NULL, 1) != pdPASS) return ESP_ERR_NO_MEM;

    ESP_LOGI(TAG, "panel %dx%d up (backlight off until display_show())", BOARD_LCD_H_RES, BOARD_LCD_V_RES);
    return ESP_OK;
}

void display_show(uint8_t duty)
{
    s_bl_duty = duty;
    s_bl_pending = duty;
}

/* ------------------------------------------------------------- sleep ---- */
void display_sleep(void)
{
    if (s_asleep) return;
    display_lock(-1);                             /* wait for any render in progress */
    s_asleep = true;
    display_unlock();
    display_set_backlight(0);                     /* backlight LEDs are the biggest consumer */

    int64_t since = esp_timer_get_time() - s_last_slpout_us;
    if (since < 120000) vTaskDelay(pdMS_TO_TICKS((120000 - since) / 1000 + 1));   /* sec. 10h note */
    panel_cmd(0x28);                              /* DISPOFF */
    panel_cmd(0x10);                              /* SLPIN: ~0.03 mA instead of ~8 mA */
    vTaskDelay(pdMS_TO_TICKS(5));
    ESP_LOGI(TAG, "asleep");
}

void display_wake(void)
{
    if (!s_asleep) return;
    panel_cmd(0x11);                              /* SLPOUT: panel RAM still holds the frame */
    s_last_slpout_us = esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS(5));                 /* datasheet: 5 ms before the next command */
    panel_cmd(0x29);                              /* DISPON */
    display_lock(-1);
    s_asleep = false;
    lv_obj_invalidate(lv_scr_act());              /* redraw anything that changed meanwhile */
    display_unlock();
    display_show(s_bl_duty);                      /* backlight once the frame is pushed */
    ESP_LOGI(TAG, "awake");
}

bool display_is_asleep(void) { return s_asleep; }

void display_stats(uint32_t *frames, uint32_t *pixels, bool *te_synced)
{
    if (frames) *frames = s_frames;
    if (pixels) *pixels = s_pixels;
    if (te_synced) *te_synced = s_te_ok;
}
