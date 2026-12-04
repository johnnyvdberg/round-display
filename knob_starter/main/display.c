/*
 * display.c — based on Waveshare ESP-IDF/08_LVGL_Test, restructured:
 *   - all pins from board_config.h
 *   - LVGL lock exported so other tasks (knob, haptic UI) can update widgets safely
 *   - touch read through touch.c on the shared I2C bus
 *
 * Notes on this panel:
 *   - The controller only accepts window updates on even coordinates, so the LVGL
 *     rounder callback widens every dirty area to an even start / odd end. Keep it.
 *   - Draw buffers live in internal DMA RAM (2 x 1/10 screen = 2 x 25.9 KB). PSRAM
 *     buffers also work but the QSPI DMA then has to bounce through internal RAM.
 *   - CONFIG_LV_COLOR_16_SWAP=y is required (panel expects big-endian RGB565).
 */
#include "display.h"
#include "board_config.h"
#include "touch.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include "esp_lcd_sh8601.h"
#include "lcd_init_cmds.h"

static const char *TAG = "display";

#define LVGL_TICK_MS        2
#define LVGL_TASK_MIN_MS    5
#define LVGL_TASK_MAX_MS    500
#define LVGL_BUF_LINES      (BOARD_LCD_V_RES / 10)

static SemaphoreHandle_t s_lvgl_mux;
static volatile int s_bl_pending = -1;     /* duty to apply once real frames are on the glass */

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

/* --------------------------------------------------------- LVGL glue ---- */
static bool flush_ready_cb(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx)
{
    lv_disp_flush_ready((lv_disp_drv_t *)ctx);
    return false;
}

static void flush_cb(lv_disp_drv_t *drv, const lv_area_t *a, lv_color_t *px)
{
    esp_lcd_panel_handle_t panel = (esp_lcd_panel_handle_t)drv->user_data;
    esp_lcd_panel_draw_bitmap(panel, a->x1, a->y1, a->x2 + 1, a->y2 + 1, px);
}

static void rounder_cb(lv_disp_drv_t *drv, lv_area_t *a)
{
    a->x1 = (a->x1 >> 1) << 1;
    a->y1 = (a->y1 >> 1) << 1;
    a->x2 = ((a->x2 >> 1) << 1) + 1;
    a->y2 = ((a->y2 >> 1) << 1) + 1;
}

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
    for (;;) {
        if (display_lock(-1)) {
            delay = lv_timer_handler();
            display_unlock();
        }
        /* The panel RAM holds noise after power-up. Keep the backlight off until LVGL has
         * pushed the UI (two handler passes: render + DMA done), then switch it on. */
        static int passes;
        if (s_bl_pending >= 0 && ++passes >= 2) {
            display_set_backlight((uint8_t)s_bl_pending);
            s_bl_pending = -1;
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

    esp_lcd_panel_io_handle_t io = NULL;
    const esp_lcd_panel_io_spi_config_t io_cfg =
        SH8601_PANEL_IO_QSPI_CONFIG(BOARD_LCD_PIN_CS, flush_ready_cb, &disp_drv);
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)BOARD_LCD_HOST, &io_cfg, &io));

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
    ESP_ERROR_CHECK(esp_lcd_new_panel_sh8601(io, &pcfg, &panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));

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
    disp_drv.rounder_cb = rounder_cb;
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
    s_bl_pending = duty;
}
