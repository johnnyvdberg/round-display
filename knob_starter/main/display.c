/*
 * display.c — ST77916 (360x360, QSPI) + LVGL 9.6 port.
 *
 * Based on Waveshare ESP-IDF/08_LVGL_Test, extended with items from the ST77916 datasheet V1.0:
 *   - Tearing-effect sync: TEON (35h, V-blank mode) is sent in init; the TE pin (GPIO48) is
 *     read as an interrupt input and every refresh cycle starts right after a V-blank pulse.
 *     A full 360x360 write takes ~13 ms at 40 MHz, faster than the ~16-18 ms panel scan, so a
 *     frame started at V-blank stays ahead of the scan line (datasheet sec. 9.5.3).
 *     If no TE pulses arrive (different panel revision), sync turns itself off.
 *   - Sleep: DISPOFF + SLPIN, honouring "5 ms before new commands" and "120 ms after Sleep Out
 *     before Sleep In". Panel RAM keeps its contents, so wake is instant (SLPOUT + DISPON).
 *   - DISPON waits for a frame: after init, a heal or a wake the panel stays switched off until
 *     LVGL has sent a whole frame, then DISPON and the backlight together (lvgl_task). A panel
 *     switched on with fresh RAM shows white noise, and the backlight is never quite dark.
 *   - COLMOD is set explicitly to RGB565 (power-on default is 18-bit) in lcd_init_cmds.h.
 *   - The even-coordinate rounder is optional (BOARD_LCD_EVEN_ALIGN): the datasheet has no
 *     alignment rule for CASET/RASET.
 *
 * Other notes:
 *   - QSPI clock stays at the driver's 40 MHz: the datasheet's 16 ns minimum write cycle caps the
 *     bus at ~62.5 MHz, and the S3's SPI clock divides from 80 MHz, so 40 MHz is the highest
 *     legal setting.
 *   - Draw buffers: 2 x BOARD_LCD_BUF_LINES lines in internal DMA RAM, partial render mode.
 *   - Power (power.h): the CPU runs at 240 MHz only inside lv_timer_handler(). Asleep, the LVGL
 *     task blocks until display_wake(), the TE interrupt is off and the LEDC channel stopped.
 *   - The panel expects big-endian RGB565: LVGL renders LV_COLOR_FORMAT_RGB565_SWAPPED directly,
 *     so no byte-swap pass is needed in flush_cb.
 *   - BOARD_PROFILE 1 times every refresh cycle (display_profile_take).
 */
#include "display.h"
#include "board_config.h"
#include "touch.h"
#include "power.h"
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
#include "esp_system.h"
#include "lvgl.h"
#include "esp_lcd_sh8601.h"
#include "lcd_init_cmds.h"

static const char *TAG = "display";

#define LVGL_TOUCH_READ_MS  20              /* was LV_INDEV_DEF_READ_PERIOD in LVGL 8 */
#define LVGL_TASK_MIN_MS    5
#define LVGL_TASK_MAX_MS    500
#define LVGL_BUF_LINES      BOARD_LCD_BUF_LINES
#define LVGL_STACK_BYTES    (12 * 1024)
#define QSPI_WRITE_CMD      0x02            /* ST77916 sec. 8.8.5: 0x02, then 0x00 cmd 0x00 */

static SemaphoreHandle_t s_lvgl_mux;
static esp_lcd_panel_io_handle_t s_io;
static esp_lcd_panel_handle_t s_panel;
static SemaphoreHandle_t s_flush_sem;      /* DMA done -> flush_wait_cb */
static volatile int s_bl_pending = -1;     /* duty to apply once real frames are on the glass */
static volatile uint32_t s_bl_frames;      /* frames sent when it was asked for */
static volatile bool s_dispon_pending;     /* panel off (DISPOFF) until that frame is in its RAM */
static int64_t s_bl_since_us;
static uint8_t s_bl_duty = 255;

/* stats */
static volatile uint32_t s_frames, s_pixels;
static volatile uint32_t s_frame_us, s_busy_us, s_te_wait_us, s_frame_max_us;   /* display_times */

/* tearing effect */
static SemaphoreHandle_t s_te_sem;
static volatile uint32_t s_te_count;
static bool s_te_ok;
static bool s_cycle_started;
static uint32_t s_frame_px;                 /* dirty pixels LVGL will draw next (TE decision) */

#if BOARD_PROFILE
/* profiler (display_profile_take): per refresh cycle, where the time went */
#define PROF_RING 256
static display_prof_t s_prof[PROF_RING];
static uint32_t s_prof_head, s_prof_tail;          /* head: next write; tail: next read  */
static portMUX_TYPE s_prof_mux = portMUX_INITIALIZER_UNLOCKED;   /* lvgl task vs DMA ISR */
static volatile int s_prof_pending = -1;          /* sample waiting for its last DMA     */
static int64_t s_prof_start_us, s_pending_start_us;   /* lv_timer_handler() start        */
static uint32_t s_cyc_te_us, s_cyc_wait_us, s_cyc_bus_us, s_cyc_px, s_cyc_flushes;
static int64_t s_chunk_start_us, s_last_done_us;
static volatile bool s_chunk_last, s_last_done;   /* chunk in flight is the cycle's last / it finished */
static bool s_cyc_done;                           /* a refresh cycle ended in this handler */
#endif

/* sleep */
static volatile bool s_asleep;
static bool s_dimmed;
static TaskHandle_t s_lvgl_task;
static int64_t s_last_slpout_us;

/* Panel health. After the chip restarted out of light sleep, the panel was found back in its
 * power-on defaults (18-bit colour, no vendor table): the screen showed white noise while touch
 * still worked, and sending the init table again fixed it. panel_lost() reads it back at start
 * and on wake (the failure came across sleep and restarts; no polling while the screen is on). */
static uint8_t s_boot_colmod[2];
static uint32_t s_panel_heals;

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

/* After the panel was (re)initialised or woken: keep it switched off, and the backlight too,
 * until LVGL has sent a whole frame (lvgl_task). duty < 0: the backlight as it is now. */
static void reveal_after_frame(int duty);

/* ------------------------------------------------------- panel commands ---- */
static void panel_cmd(uint8_t cmd)
{
    /* Same encoding the SH8601 driver uses for QSPI: opcode 0x02, 24-bit address 00 cmd 00.
     * The SPI panel IO waits for queued colour transfers before sending a parameter. */
    esp_lcd_panel_io_tx_param(s_io, (QSPI_WRITE_CMD << 24) | ((int)cmd << 8), NULL, 0);
}

/* ------------------------------------------------------------ rotation ----
 * Done by the panel (MADCTL: MY 0x80, MX 0x40, MV 0x20), so LVGL draws as always and a
 * rotation costs nothing per frame. The screen is square: no resolution change. */
static uint8_t s_rot = BOARD_LCD_ROTATION & 3;     /* quarter turns clockwise */

static void panel_apply_rotation(void)
{
    static const uint8_t madctl[4] = { 0x00, 0x60, 0xC0, 0xA0 };
    uint8_t v = madctl[s_rot];
    esp_lcd_panel_io_tx_param(s_io, (QSPI_WRITE_CMD << 24) | (0x36 << 8), &v, 1);
}

void display_set_rotation(int quarter_turns)
{
    uint8_t r = (uint8_t)(quarter_turns & 3);
    if (r == s_rot || !s_io) { s_rot = r; return; }
    display_lock(-1);
    s_rot = r;
    panel_apply_rotation();
    if (!s_asleep) lv_obj_invalidate(lv_screen_active());   /* the panel RAM holds the old way round */
    display_unlock();
}

int display_rotation(void) { return s_rot; }

/* Read a panel register: opcode 0x0B, address 00 cmd 00, data back on D1 (single line). */
esp_err_t display_read_reg(uint8_t cmd, uint8_t *out, size_t n)
{
    if (!s_io) return ESP_ERR_INVALID_STATE;
    return esp_lcd_panel_io_rx_param(s_io, (0x0B << 24) | ((int)cmd << 8), out, n);
}

/* Recovery: hw = pulse the reset pin first, then send the init table again and redraw. */
esp_err_t display_panel_reinit(bool hw)
{
    if (!s_panel) return ESP_ERR_INVALID_STATE;
    display_lock(-1);
    esp_err_t e = ESP_OK;
    if (hw) e = esp_lcd_panel_reset(s_panel);
    if (e == ESP_OK) e = esp_lcd_panel_init(s_panel);
    if (e == ESP_OK) panel_apply_rotation();
    s_last_slpout_us = esp_timer_get_time();
    if (!s_asleep) {
        lv_obj_invalidate(lv_screen_active());
        reveal_after_frame(-1);
    }
    display_unlock();
    return e;
}

/* True when the panel, which should be on, has lost the init table. Raw bytes of single-line
 * reads, compared with what a good panel returns:
 *   0x0E signal mode  80 once TEON (end of the init table) ran; 00 after a reset or SWRESET;
 *                     a plain SLPOUT + DISPON on wake does not set it, so it tells the cases apart
 *   0x0A power mode   8C awake; 0C asleep (sleep-in, SWRESET)
 *   0x0C pixel format 00 80 initialised; 33 33 seen in the broken state (logged only) */
static bool panel_lost(uint8_t out[2])
{
    uint8_t c[2] = {0}, m[2] = {0}, t[2] = {0};
    if (esp_lcd_panel_io_rx_param(s_io, (0x0B << 24) | (0x0E << 8), t, 2) != ESP_OK) return false;
    if (esp_lcd_panel_io_rx_param(s_io, (0x0B << 24) | (0x0A << 8), m, 2) != ESP_OK) return false;
    esp_lcd_panel_io_rx_param(s_io, (0x0B << 24) | (0x0C << 8), c, 2);
    if (out) { out[0] = c[0]; out[1] = c[1]; }
    return !(t[0] & 0x80) || !(m[0] & 0x80);
}

/* Caller holds the LVGL lock (or LVGL is not running yet). */
static void panel_heal(const char *when)
{
    uint8_t b[2];
    if (!panel_lost(b)) return;
    s_panel_heals++;
    ESP_LOGW(TAG, "panel lost its settings (%s, pixel format %02X %02X): sending the init table again",
             when, b[0], b[1]);
    esp_lcd_panel_init(s_panel);
    panel_apply_rotation();
    s_last_slpout_us = esp_timer_get_time();
    s_dispon_pending = true;                      /* the init table leaves it off: see display_show() */
    if (lv_display_get_default()) lv_obj_invalidate(lv_screen_active());
}

void display_panel_swreset(void)
{
    display_lock(-1);
    panel_cmd(0x01);                              /* SWRESET: back to power-on defaults */
    vTaskDelay(pdMS_TO_TICKS(120));
    display_unlock();
}

uint32_t display_panel_heals(uint8_t boot_colmod[2])
{
    if (boot_colmod) { boot_colmod[0] = s_boot_colmod[0]; boot_colmod[1] = s_boot_colmod[1]; }
    return s_panel_heals;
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
/* Flush handshake: one chunk is in flight at a time (two draw buffers). The DMA-done ISR gives
 * s_flush_sem; LVGL blocks on it in flush_wait_cb before it hands over the next buffer. We never
 * call lv_display_flush_ready(): LVGL clears its flag itself after flush_wait_cb returns, so
 * every flush is matched by exactly one take, and the CPU sleeps instead of spinning. */
static bool IRAM_ATTR flush_ready_cb(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx)
{
#if BOARD_PROFILE
    int64_t now = esp_timer_get_time();
    uint32_t dur = (uint32_t)(now - s_chunk_start_us);
    portENTER_CRITICAL_ISR(&s_prof_mux);
    s_cyc_bus_us += dur;
    if (s_chunk_last) {
        s_last_done = true;
        s_last_done_us = now;
        if (s_prof_pending >= 0) {                 /* handler already ended: finish its sample */
            s_prof[s_prof_pending].bus_us += dur;
            s_prof[s_prof_pending].frame_us = (uint32_t)(now - s_pending_start_us);
            s_prof_pending = -1;
        }
    }
    portEXIT_CRITICAL_ISR(&s_prof_mux);
#endif
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_flush_sem, &woken);
    return woken == pdTRUE;
}

static void flush_wait_cb(lv_display_t *disp)
{
#if BOARD_PROFILE
    int64_t t0 = esp_timer_get_time();
#endif
    if (xSemaphoreTake(s_flush_sem, pdMS_TO_TICKS(200)) != pdTRUE) {
        ESP_LOGW(TAG, "flush timeout");            /* a lost DMA-done: carry on, don't hang */
    }
#if BOARD_PROFILE
    s_cyc_wait_us += (uint32_t)(esp_timer_get_time() - t0);
#endif
}

#if BOARD_PROFILE
static void prof_handler_start(void)
{
    s_prof_start_us = esp_timer_get_time();
    portENTER_CRITICAL(&s_prof_mux);
    s_cyc_te_us = s_cyc_wait_us = s_cyc_bus_us = s_cyc_px = s_cyc_flushes = 0;
    portEXIT_CRITICAL(&s_prof_mux);
    s_cyc_done = false;
}

static void prof_handler_end(void)
{
    if (!s_cyc_done) return;                       /* timers only, nothing drawn */
    uint32_t total = (uint32_t)(esp_timer_get_time() - s_prof_start_us);
    uint32_t next = (s_prof_head + 1) % PROF_RING;
    if (next == s_prof_tail) return;               /* reader is behind: drop */
    display_prof_t *d = &s_prof[s_prof_head];
    d->t_ms = (uint32_t)(s_prof_start_us / 1000);
    d->px = s_cyc_px;
    d->flushes = s_cyc_flushes;
    d->te_us = s_cyc_te_us;
    d->wait_us = s_cyc_wait_us;
    d->cpu_us = total - s_cyc_te_us - s_cyc_wait_us;
    portENTER_CRITICAL(&s_prof_mux);
    d->bus_us = s_cyc_bus_us;                      /* the last chunk may still be in flight */
    if (s_last_done) {
        d->frame_us = (uint32_t)(s_last_done_us - s_prof_start_us);
    } else {
        d->frame_us = 0;
        s_pending_start_us = s_prof_start_us;
        s_prof_pending = (int)s_prof_head;         /* the ISR adds the last chunk and frame_us */
    }
    s_prof_head = next;
    portEXIT_CRITICAL(&s_prof_mux);
}
#endif

static void flush_cb(lv_display_t *disp, const lv_area_t *a, uint8_t *px)
{
    esp_lcd_panel_handle_t panel = (esp_lcd_panel_handle_t)lv_display_get_user_data(disp);
    bool last = lv_display_flush_is_last(disp);
#if BOARD_LCD_TE_SYNC
    if (s_te_ok && !s_cycle_started && s_frame_px <= BOARD_LCD_TE_MAX_PX) {
        int64_t t0 = esp_timer_get_time();
        xSemaphoreTake(s_te_sem, 0);                         /* drop a stale pulse        */
        xSemaphoreTake(s_te_sem, pdMS_TO_TICKS(25));         /* wait for the next V-blank */
        uint32_t waited = (uint32_t)(esp_timer_get_time() - t0);
        s_te_wait_us += waited;
#if BOARD_PROFILE
        s_cyc_te_us += waited;
#endif
    }
#endif
    uint32_t n = (uint32_t)(a->x2 - a->x1 + 1) * (uint32_t)(a->y2 - a->y1 + 1);
#if BOARD_PROFILE
    s_cyc_px += n;
    s_cyc_flushes++;
    if (last) {
        s_cyc_done = true;
        s_last_done = false;
    }
    s_chunk_last = last;
    s_chunk_start_us = esp_timer_get_time();
#endif
    s_cycle_started = !last;
    s_pixels += n;
    if (last) s_frames++;
    /* The draw buffer is already big-endian RGB565 (LV_COLOR_FORMAT_RGB565_SWAPPED). */
    esp_lcd_panel_draw_bitmap(panel, a->x1, a->y1, a->x2 + 1, a->y2 + 1, px);
}

/* Count what the next frame will draw (areas inside others count twice: it only decides
 * whether the frame waits for V-blank) and start again when a frame is done. */
static void frame_px_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_REFR_READY) { s_frame_px = 0; return; }
    const lv_area_t *a = lv_event_get_invalidated_area(e);
    s_frame_px += (uint32_t)(a->x2 - a->x1 + 1) * (uint32_t)(a->y2 - a->y1 + 1);
}

#if BOARD_LCD_EVEN_ALIGN
static void rounder_event_cb(lv_event_t *e)        /* LVGL 9: the rounder is an event */
{
    lv_area_t *a = lv_event_get_invalidated_area(e);
    a->x1 = (a->x1 >> 1) << 1;
    a->y1 = (a->y1 >> 1) << 1;
    a->x2 = ((a->x2 >> 1) << 1) + 1;
    a->y2 = ((a->y2 >> 1) << 1) + 1;
}
#endif

/* A touch from the serial console (display_touch_inject): pressed from the start for ms,
 * moving in a straight line, in screen coordinates. */
static portMUX_TYPE s_inj_mux = portMUX_INITIALIZER_UNLOCKED;
static int64_t s_inj_start_us, s_inj_end_us;
static int16_t s_inj_x1, s_inj_y1, s_inj_x2, s_inj_y2;

void display_touch_inject(int x1, int y1, int x2, int y2, uint32_t ms)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_inj_mux);
    s_inj_x1 = x1; s_inj_y1 = y1; s_inj_x2 = x2; s_inj_y2 = y2;
    s_inj_start_us = now;
    s_inj_end_us = now + (int64_t)(ms ? ms : 1) * 1000;
    portEXIT_CRITICAL(&s_inj_mux);
}

static bool injected_touch(lv_indev_data_t *data)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_inj_mux);
    bool on = now < s_inj_end_us;
    if (on) {
        float f = (float)(now - s_inj_start_us) / (float)(s_inj_end_us - s_inj_start_us);
        data->point.x = s_inj_x1 + (int32_t)((s_inj_x2 - s_inj_x1) * f);
        data->point.y = s_inj_y1 + (int32_t)((s_inj_y2 - s_inj_y1) * f);
    }
    portEXIT_CRITICAL(&s_inj_mux);
    return on;
}

bool display_touch_log;                           /* the console's touchlog: every reading */

static void touch_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    uint16_t x, y;
    if (injected_touch(data)) {
        data->state = LV_INDEV_STATE_PRESSED;
    } else if (touch_read(&x, &y)) {
        const int w = BOARD_LCD_H_RES - 1;           /* square panel: same for both axes */
        switch (s_rot) {                             /* the touch layer turns with the case */
        case 1:  data->point.x = y;     data->point.y = w - x; break;
        case 2:  data->point.x = w - x; data->point.y = w - y; break;
        case 3:  data->point.x = w - y; data->point.y = x;     break;
        default: data->point.x = x;     data->point.y = y;     break;
        }
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
    static bool was_pressed;
    bool pressed = data->state == LV_INDEV_STATE_PRESSED;
    if (display_touch_log && (pressed || was_pressed))
        ESP_LOGI(TAG, "touch %s %d %d", pressed ? "down" : "up", (int)data->point.x, (int)data->point.y);
    was_pressed = pressed;
}

/* LVGL 9 asks for the time instead of being ticked: no periodic timer interrupt needed. */
static uint32_t tick_get_cb(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

bool display_lock(int timeout_ms)
{
    if (!s_lvgl_mux) return false;                 /* not started yet (the console can ask early) */
    TickType_t t = timeout_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xSemaphoreTakeRecursive(s_lvgl_mux, t) == pdTRUE;
}

void display_unlock(void) { if (s_lvgl_mux) xSemaphoreGiveRecursive(s_lvgl_mux); }

const char *display_lock_holder(void)
{
    TaskHandle_t t = s_lvgl_mux ? xSemaphoreGetMutexHolder(s_lvgl_mux) : NULL;
    return t ? pcTaskGetName(t) : "free";
}

static void lvgl_task(void *arg)
{
    uint32_t delay = LVGL_TASK_MAX_MS;
    int passes = 0;                               /* since a frame went out */
    for (;;) {
        if (s_asleep) {                           /* nothing is visible: wait for display_wake() */
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        if (display_lock(-1)) {
            power_render_begin();                 /* 240 MHz while LVGL works, then back down */
            int64_t t0 = esp_timer_get_time();
            uint32_t f0 = s_frames, te0 = s_te_wait_us;
#if BOARD_PROFILE
            prof_handler_start();
            delay = lv_timer_handler();
            prof_handler_end();
#else
            delay = lv_timer_handler();
#endif
            /* display_times(): the pass, less its V-blank wait */
            uint32_t us = (uint32_t)(esp_timer_get_time() - t0) - (s_te_wait_us - te0);
            s_busy_us += us;
            if (s_frames != f0) {
                s_frame_us += us;
                if (us > s_frame_max_us) s_frame_max_us = us;
            }
            power_render_end();
            display_unlock();
        }
        /* The panel RAM holds noise after power-up (and after the panel healed on wake). Keep
         * the backlight off until a whole frame has been sent since display_show() and one more
         * pass has gone by (its last DMA done), then switch it on. Counting passes alone could
         * light the panel before anything was drawn, when a pass had no frame due. */
        if (s_bl_pending >= 0) {
            bool sent = s_frames != s_bl_frames;
            if (sent) passes++;
            if (passes >= 2 || esp_timer_get_time() - s_bl_since_us > 500000) {   /* nothing to draw */
                if (s_dispon_pending && display_lock(-1)) {
                    s_dispon_pending = false;
                    panel_cmd(0x29);              /* DISPON: the frame, not the noise before it */
                    display_unlock();
                }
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
/* esp_restart(): the backlight's PWM keeps running through a software reset into the
 * bootloader, which lit the panel while display_start() reset it (white noise). Dark first. */
static void off_before_restart(void)
{
    display_set_backlight(0);
    if (s_io && !s_asleep) panel_cmd(0x28);       /* DISPOFF: black even where the backlight leaks */
}

esp_err_t display_start(void)
{
    backlight_init(0);                            /* dark until the first frame */
    esp_register_shutdown_handler(off_before_restart);
    s_flush_sem = xSemaphoreCreateBinary();
    if (!s_flush_sem) return ESP_ERR_NO_MEM;

    const spi_bus_config_t bus = SH8601_PANEL_BUS_QSPI_CONFIG(
        BOARD_LCD_PIN_PCLK, BOARD_LCD_PIN_D0, BOARD_LCD_PIN_D1, BOARD_LCD_PIN_D2, BOARD_LCD_PIN_D3,
        BOARD_LCD_H_RES * BOARD_LCD_V_RES * sizeof(uint16_t));   /* same as vendor demo */
    ESP_ERROR_CHECK(spi_bus_initialize(BOARD_LCD_HOST, &bus, SPI_DMA_CH_AUTO));

    const esp_lcd_panel_io_spi_config_t io_cfg =
        SH8601_PANEL_IO_QSPI_CONFIG(BOARD_LCD_PIN_CS, flush_ready_cb, NULL);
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
    s_panel = panel;
    panel_apply_rotation();
    s_last_slpout_us = esp_timer_get_time();      /* init table ends with SLPOUT, display still off */
    s_dispon_pending = true;
    panel_lost(s_boot_colmod);
    panel_heal("start");
    /* Light sleep turns off every pad (CONFIG_PM_SLP_DISABLE_GPIO): keep the panel's chip select
     * and reset driven high instead of floating, so it sees no stray commands or reset. */
    gpio_sleep_sel_dis(BOARD_LCD_PIN_CS);
    gpio_sleep_sel_dis(BOARD_LCD_PIN_RST);

#if BOARD_LCD_TE_SYNC
    te_start();
#endif

    lv_init();
    lv_tick_set_cb(tick_get_cb);
    lv_display_t *disp = lv_display_create(BOARD_LCD_H_RES, BOARD_LCD_V_RES);
    if (!disp) return ESP_ERR_NO_MEM;
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565_SWAPPED);   /* panel is big-endian */
    const uint32_t buf_bytes = BOARD_LCD_H_RES * LVGL_BUF_LINES * 2;       /* LVGL 9: bytes */
    void *b1 = heap_caps_aligned_alloc(64, buf_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    void *b2 = heap_caps_aligned_alloc(64, buf_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!b1 || !b2) return ESP_ERR_NO_MEM;
    lv_display_set_buffers(disp, b1, b2, buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, flush_cb);
    lv_display_set_flush_wait_cb(disp, flush_wait_cb);
    lv_display_set_user_data(disp, panel);
#if BOARD_LCD_EVEN_ALIGN
    lv_display_add_event_cb(disp, rounder_event_cb, LV_EVENT_INVALIDATE_AREA, NULL);
#endif
    lv_display_add_event_cb(disp, frame_px_cb, LV_EVENT_INVALIDATE_AREA, NULL);   /* after rounding */
    lv_display_add_event_cb(disp, frame_px_cb, LV_EVENT_REFR_READY, NULL);

    lv_indev_t *indev = lv_indev_create();
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, touch_cb);
    lv_indev_set_display(indev, disp);
    lv_timer_set_period(lv_indev_get_read_timer(indev), LVGL_TOUCH_READ_MS);

    s_lvgl_mux = xSemaphoreCreateRecursiveMutex();
    if (!s_lvgl_mux) return ESP_ERR_NO_MEM;
    /* 6 KB overflowed on the energy flow page: LVGL's software arcs and round dots keep their
     * masks on the stack. 12 KB leaves room; the stats log shows what is left. */
    if (xTaskCreatePinnedToCore(lvgl_task, "lvgl", LVGL_STACK_BYTES, NULL, 2, &s_lvgl_task, 1) != pdPASS) return ESP_ERR_NO_MEM;

    ESP_LOGI(TAG, "panel %dx%d up, LVGL %d.%d.%d, 2 x %d-line buffers (%lu B), internal RAM free %u B "
             "(backlight off until display_show())", BOARD_LCD_H_RES, BOARD_LCD_V_RES, LVGL_VERSION_MAJOR,
             LVGL_VERSION_MINOR, LVGL_VERSION_PATCH, LVGL_BUF_LINES, (unsigned long)buf_bytes,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    return ESP_OK;
}

static void reveal_after_frame(int duty)
{
    s_bl_frames = s_frames;
    s_bl_since_us = esp_timer_get_time();
    s_bl_pending = duty >= 0 ? duty : (s_bl_pending >= 0 ? s_bl_pending : s_bl_duty);
}

void display_show(uint8_t duty)
{
    s_bl_duty = duty;
    s_dimmed = false;
    reveal_after_frame(duty);
}

void display_dim(bool dim, uint8_t duty)
{
    if (s_asleep || dim == s_dimmed) return;
    s_dimmed = dim;
    display_set_backlight(dim && duty < s_bl_duty ? duty : s_bl_duty);   /* dimming never brightens */
}

void display_set_level(uint8_t duty)
{
    s_bl_duty = duty;
    if (s_asleep || s_bl_pending >= 0) return;      /* applied on wake / with the first frame */
    s_dimmed = false;
    display_set_backlight(duty);
}

/* ------------------------------------------------------------- sleep ---- */
void display_sleep(void)
{
    if (s_asleep) return;
    display_lock(-1);                             /* wait for any render in progress */
    s_asleep = true;
    display_unlock();
    display_set_backlight(0);                     /* backlight LEDs are the biggest consumer */
    ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, 0);   /* output parked low, channel off */
    ledc_timer_pause(LEDC_LOW_SPEED_MODE, LEDC_TIMER_3);
    s_dimmed = false;
#if BOARD_LCD_TE_SYNC
    if (s_te_ok) gpio_intr_disable(BOARD_LCD_PIN_TE);    /* the panel's oscillator stops too */
#endif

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
    s_dispon_pending = true;                      /* DISPON with the redrawn frame (lvgl_task) */
    ledc_timer_resume(LEDC_LOW_SPEED_MODE, LEDC_TIMER_3);   /* display_show() sets the duty */
#if BOARD_LCD_TE_SYNC
    if (s_te_ok) gpio_intr_enable(BOARD_LCD_PIN_TE);
#endif
    display_lock(-1);
    s_asleep = false;
    panel_heal("wake");
    lv_obj_invalidate(lv_screen_active());              /* redraw anything that changed meanwhile */
    display_unlock();
    xTaskNotifyGive(s_lvgl_task);
    display_show(s_bl_duty);                      /* backlight once the frame is pushed */
    ESP_LOGI(TAG, "awake");
}

bool display_is_asleep(void) { return s_asleep; }

void display_times(uint32_t *frame_us, uint32_t *busy_us, uint32_t *te_us)
{
    if (frame_us) *frame_us = s_frame_us;
    if (busy_us) *busy_us = s_busy_us;
    if (te_us) *te_us = s_te_wait_us;
}

uint32_t display_frame_max_take(void)
{
    uint32_t m = s_frame_max_us;
    s_frame_max_us = 0;            /* a frame ending in between is lost from the max: one sample */
    return m;
}

unsigned display_stack_left(void)
{
    return s_lvgl_task ? (unsigned)uxTaskGetStackHighWaterMark(s_lvgl_task) : 0;
}

void display_stats(uint32_t *frames, uint32_t *pixels, bool *te_synced)
{
    if (frames) *frames = s_frames;
    if (pixels) *pixels = s_pixels;
    if (te_synced) *te_synced = s_te_ok;
}

#if BOARD_PROFILE
size_t display_profile_take(display_prof_t *out, size_t max)
{
    size_t n = 0;
    if (!display_lock(50)) return 0;
    while (n < max && s_prof_tail != s_prof_head && (int)s_prof_tail != s_prof_pending) {
        out[n++] = s_prof[s_prof_tail];
        s_prof_tail = (s_prof_tail + 1) % PROF_RING;
    }
    display_unlock();
    return n;
}
#else
size_t display_profile_take(display_prof_t *out, size_t max) { return 0; }
#endif
