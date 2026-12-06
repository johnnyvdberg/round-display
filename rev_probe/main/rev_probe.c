/*
 * rev_probe.c — hardware revision probe for the Waveshare ESP32-S3-Knob-Touch-LCD-1.8
 *
 * Safety rules this program follows (read these before changing anything):
 *
 *   1. It never configures a GPIO as an OUTPUT. Every pin it touches is an input.
 *      The strongest thing it does to a pin is enable the chip's internal ~45 kOhm
 *      pull-up or pull-down. That can source/sink at most ~75 uA, which cannot damage
 *      anything, even when the other side is a push-pull output.
 *   2. The only buses it drives are:
 *        - I2C on GPIO11/12. That bus is open-drain by design and has 5.1 kOhm pull-ups
 *          on the board. It is only started if both lines idle HIGH (bus not stuck).
 *        - Nothing else. UART capture is RX-only (no TX pin is routed).
 *   3. It never touches: flash/PSRAM pins (26-37), USB (19/20), the LCD bus
 *      (13-18, 21), the backlight (47), the SD card pins, the mic pins (45/46), or the
 *      console UART pins (43/44).
 *   4. The DRV2605 haptic driver is put into ERM open-loop mode, which is exactly what
 *      both vendor demos do, and only short library effects are played.
 *
 * What it reports:
 *   A. Chip, flash and PSRAM (confirms the S3 is an ESP32-S3R8 with 16 MB flash)
 *   B. A passive survey of the pins whose role differs between revisions/demos
 *   C. Whether GPIO39/40 carry the UART link to the classic ESP32 (and its baud/traffic)
 *      or are free for I2S as 07_Audio_Test assumes
 *   D. I2C devices: CST816 touch (0x15), DRV2605 haptic (0x5A), how HAPTIC_EN is wired
 *   E. DRV2605 chip ID, register dump, actuator diagnostics and a short "feel test"
 *   F. The rotary knob: quadrature vs. per-direction "bidi switch", direction mapping,
 *      pulses per detent, pulse widths (for debounce)
 *   G. Battery voltage on GPIO1
 *   and a summary with the values to paste into knob_starter/main/board_config.h.
 *
 * The probe is timed (no keyboard input needed). Watch the serial monitor and follow
 * the prompts when it asks you to turn the knob or play Bluetooth audio.
 */

#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_psram.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/uart.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"

/* ------------------------------------------------------------------ pins ---- */
#define PIN_BOOT        GPIO_NUM_0
#define PIN_BATT_ADC    GPIO_NUM_1     /* ADC1_CH0, divider x2 per vendor demo   */
#define PIN_ENC_B       GPIO_NUM_7     /* EC1_B                                  */
#define PIN_ENC_A       GPIO_NUM_8     /* EC1_A                                  */
#define PIN_TP_INT      GPIO_NUM_9
#define PIN_I2C_SDA     GPIO_NUM_11
#define PIN_I2C_SCL     GPIO_NUM_12
#define PIN_HAPTIC_EN   GPIO_NUM_38    /* schematic label HAPTIC_EN              */
#define PIN_LINK_39     GPIO_NUM_39    /* schematic: ESP32S3_RX  | audio demo: BCLK */
#define PIN_LINK_40     GPIO_NUM_40    /* schematic: ESP32S3_TX  | audio demo: WS   */
#define PIN_ESP32_EN    GPIO_NUM_41    /* schematic: -> R65 (NC) -> ESP32_EN | audio demo: DOUT */
#define PIN_LCD_TE      GPIO_NUM_48    /* LCD tearing-effect OUTPUT of the panel  */

#define ADDR_TOUCH      0x15
#define ADDR_DRV2605    0x5A

/* timings of the interactive phases */
#define SNIFF_SECONDS           20
#define UART_TRIAL_MS           2500
#define KNOB_PHASE_SECONDS      8
#define KNOB_DETENTS_ASKED      5
#define KNOB_SAMPLE_US          250

static const char *TAG = "probe";

/* ------------------------------------------------------------- helpers ---- */
static void banner(const char *s)
{
    printf("\n=============================================================\n");
    printf("  %s\n", s);
    printf("=============================================================\n");
}

static void countdown(const char *what, int seconds)
{
    printf("\n>>> %s\n", what);
    for (int i = seconds; i > 0; i--) {
        printf("    starting in %d...\n", i);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    printf("    GO\n");
}

/* --------------------------------------------- A. chip / memory summary ---- */
typedef struct {
    uint32_t flash_bytes;
    size_t   psram_bytes;
    int      chip_rev;
} chip_result_t;

static chip_result_t probe_chip(void)
{
    chip_result_t r = {0};
    banner("A. Chip, flash, PSRAM");

    esp_chip_info_t ci;
    esp_chip_info(&ci);
    r.chip_rev = ci.revision;
    printf("model        : %s (expect ESP32-S3)\n", ci.model == CHIP_ESP32S3 ? "ESP32-S3" : "OTHER");
    printf("cores        : %d\n", ci.cores);
    printf("silicon rev  : v%d.%d\n", ci.revision / 100, ci.revision % 100);

    if (esp_flash_get_physical_size(NULL, &r.flash_bytes) == ESP_OK) {
        printf("flash (chip) : %" PRIu32 " MB (expect 16 MB, W25Q128)\n", r.flash_bytes >> 20);
    }
    r.psram_bytes = esp_psram_is_initialized() ? esp_psram_get_size() : 0;
    printf("PSRAM        : %u MB (expect 8 MB octal, ESP32-S3R8)\n", (unsigned)(r.psram_bytes >> 20));

    uint8_t mac[6];
    if (esp_efuse_mac_get_default(mac) == ESP_OK) {
        printf("base MAC     : %02X:%02X:%02X:%02X:%02X:%02X\n",
               mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }
    return r;
}

/* --------------------------------------------------- B. pin classifier ---- */
/*
 * Reads a pin three ways: with internal pull-up, with internal pull-down, and with
 * no pull. Each read takes 32 samples over ~1.6 ms so we also catch toggling lines.
 *
 *   HELD_HIGH : high even against our pull-down  -> driven high or strong external pull-up
 *   HELD_LOW  : low even against our pull-up     -> driven low or strong external pull-down
 *   FLOATING  : follows our pulls                -> high-impedance input on the other side
 *                                                   (or not connected)
 *   ACTIVE    : changed while we were sampling   -> a live signal
 *   CONTESTED : the reverse of what a pull can do -> mid-level, e.g. another chip's pull
 */
typedef enum { PIN_HELD_HIGH, PIN_HELD_LOW, PIN_FLOATING, PIN_ACTIVE, PIN_CONTESTED } pin_class_t;

static const char *pin_class_str(pin_class_t c)
{
    switch (c) {
    case PIN_HELD_HIGH: return "HELD_HIGH";
    case PIN_HELD_LOW:  return "HELD_LOW";
    case PIN_FLOATING:  return "FLOATING";
    case PIN_ACTIVE:    return "ACTIVE";
    default:            return "CONTESTED";
    }
}

static void pin_make_input(gpio_num_t pin, gpio_pull_mode_t pull)
{
    gpio_config_t c = {
        .pin_bit_mask = 1ULL << pin,
        .mode         = GPIO_MODE_INPUT,          /* never an output, see rule 1 */
        .pull_up_en   = (pull == GPIO_PULLUP_ONLY)   ? GPIO_PULLUP_ENABLE   : GPIO_PULLUP_DISABLE,
        .pull_down_en = (pull == GPIO_PULLDOWN_ONLY) ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&c));
}

/* returns number of HIGH samples out of 32 */
static int sample_level(gpio_num_t pin, gpio_pull_mode_t pull)
{
    gpio_set_pull_mode(pin, pull);
    esp_rom_delay_us(2000);                       /* let pin capacitance settle */
    int highs = 0;
    for (int i = 0; i < 32; i++) {
        highs += gpio_get_level(pin);
        esp_rom_delay_us(50);
    }
    return highs;
}

static pin_class_t classify_pin(gpio_num_t pin, int *out_up, int *out_down, int *out_none)
{
    pin_make_input(pin, GPIO_FLOATING);
    int up   = sample_level(pin, GPIO_PULLUP_ONLY);
    int down = sample_level(pin, GPIO_PULLDOWN_ONLY);
    int none = sample_level(pin, GPIO_FLOATING);
    gpio_set_pull_mode(pin, GPIO_FLOATING);       /* leave it as a bare input */

    if (out_up)   *out_up = up;
    if (out_down) *out_down = down;
    if (out_none) *out_none = none;

    bool varied = (up > 0 && up < 32) || (down > 0 && down < 32) || (none > 0 && none < 32);
    if (varied)                 return PIN_ACTIVE;
    if (up == 32 && down == 32) return PIN_HELD_HIGH;
    if (up == 0  && down == 0)  return PIN_HELD_LOW;
    if (up == 32 && down == 0)  return PIN_FLOATING;
    return PIN_CONTESTED;
}

typedef struct {
    gpio_num_t   pin;
    const char  *name;
    const char  *expect;
    pin_class_t  cls;
} survey_t;

static survey_t s_survey[] = {
    { PIN_BOOT,      "GPIO0  BOOT",          "HELD_HIGH (low while BOOT pressed)", PIN_CONTESTED },
    { PIN_ENC_B,     "GPIO7  EC1_B (knob)",  "HELD_HIGH or FLOATING when idle", PIN_CONTESTED },
    { PIN_ENC_A,     "GPIO8  EC1_A (knob)",  "HELD_HIGH or FLOATING when idle", PIN_CONTESTED },
    { PIN_TP_INT,    "GPIO9  TP_INT",        "HELD_HIGH (touch idle)", PIN_CONTESTED },
    { PIN_I2C_SDA,   "GPIO11 I2C SDA",       "HELD_HIGH (5.1k pull-up)", PIN_CONTESTED },
    { PIN_I2C_SCL,   "GPIO12 I2C SCL",       "HELD_HIGH (5.1k pull-up)", PIN_CONTESTED },
    { PIN_HAPTIC_EN, "GPIO38 HAPTIC_EN",     "see section D", PIN_CONTESTED },
    { PIN_LINK_39,   "GPIO39 link/I2S",      "see section C", PIN_CONTESTED },
    { PIN_LINK_40,   "GPIO40 link/I2S",      "see section C", PIN_CONTESTED },
    { PIN_ESP32_EN,  "GPIO41 ESP32_EN?",     "FLOATING if R65 not fitted", PIN_CONTESTED },
    { PIN_LCD_TE,    "GPIO48 LCD_TE",        "panel output; LCD not started here", PIN_CONTESTED },
};
#define SURVEY_N (sizeof(s_survey) / sizeof(s_survey[0]))

static pin_class_t survey_get(gpio_num_t pin)
{
    for (size_t i = 0; i < SURVEY_N; i++) {
        if (s_survey[i].pin == pin) return s_survey[i].cls;
    }
    return PIN_CONTESTED;
}

static void probe_pins(void)
{
    banner("B. Passive pin survey (inputs + weak pulls only)");
    printf("%-22s %-10s  up/down/none(of 32)  expected\n", "pin", "class");
    for (size_t i = 0; i < SURVEY_N; i++) {
        int up, down, none;
        s_survey[i].cls = classify_pin(s_survey[i].pin, &up, &down, &none);
        printf("%-22s %-10s  %2d/%2d/%2d             %s\n", s_survey[i].name,
               pin_class_str(s_survey[i].cls), up, down, none, s_survey[i].expect);
    }
}

/* ------------------------------------ C. UART link sniff on GPIO39/40 ---- */
typedef struct {
    gpio_num_t        pin;
    volatile uint32_t edges;
    volatile int64_t  last_us;
    volatile int64_t  min_us;
} edge_stat_t;

static edge_stat_t s_edge[2] = {
    { .pin = PIN_LINK_39, .min_us = INT64_MAX },
    { .pin = PIN_LINK_40, .min_us = INT64_MAX },
};

static void IRAM_ATTR edge_isr(void *arg)
{
    edge_stat_t *s = (edge_stat_t *)arg;
    int64_t now = esp_timer_get_time();
    if (s->edges > 0) {
        int64_t d = now - s->last_us;
        if (d > 0 && d < s->min_us) s->min_us = d;
    }
    s->last_us = now;
    s->edges++;
}

static const int k_bauds[] = { 9600, 115200, 230400, 460800, 921600, 1500000, 2000000 };
#define N_BAUDS (sizeof(k_bauds) / sizeof(k_bauds[0]))

typedef struct {
    int      baud;
    uint32_t bytes;
    uint32_t frame_errs;
    uint8_t  sample[128];
    uint32_t sample_len;
} uart_trial_t;

static void uart_rx_trial(gpio_num_t rx, uart_trial_t *t)
{
    const uart_port_t port = UART_NUM_2;   /* UART2 has no default IOMUX pins on S3 */
    QueueHandle_t q = NULL;
    uart_config_t uc = {
        .baud_rate  = t->baud,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(port, 4096, 0, 32, &q, 0));
    ESP_ERROR_CHECK(uart_param_config(port, &uc));
    /* RX only. TX/RTS/CTS stay unrouted, so this cannot drive any pin. */
    ESP_ERROR_CHECK(uart_set_pin(port, UART_PIN_NO_CHANGE, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    uart_flush_input(port);

    int64_t end = esp_timer_get_time() + (int64_t)UART_TRIAL_MS * 1000;
    uint8_t buf[256];
    while (esp_timer_get_time() < end) {
        uart_event_t ev;
        if (xQueueReceive(q, &ev, pdMS_TO_TICKS(50)) != pdTRUE) continue;
        switch (ev.type) {
        case UART_DATA: {
            size_t want = ev.size < sizeof(buf) ? ev.size : sizeof(buf);
            int n = uart_read_bytes(port, buf, want, 0);
            if (n > 0) {
                for (int i = 0; i < n && t->sample_len < sizeof(t->sample); i++) {
                    t->sample[t->sample_len++] = buf[i];
                }
                t->bytes += n;
            }
            break;
        }
        case UART_FRAME_ERR:
        case UART_PARITY_ERR:
            t->frame_errs++;
            break;
        case UART_FIFO_OVF:
        case UART_BUFFER_FULL:
            uart_flush_input(port);
            xQueueReset(q);
            break;
        default:
            break;
        }
    }
    uart_driver_delete(port);
    pin_make_input(rx, GPIO_FLOATING);            /* detach from UART matrix */
}

static void hexdump(const uint8_t *d, uint32_t n)
{
    for (uint32_t i = 0; i < n; i += 16) {
        printf("    %04" PRIx32 ": ", i);
        for (uint32_t j = 0; j < 16; j++) {
            if (i + j < n) printf("%02X ", d[i + j]); else printf("   ");
        }
        printf(" |");
        for (uint32_t j = 0; j < 16 && i + j < n; j++) {
            uint8_t c = d[i + j];
            putchar(c >= 32 && c < 127 ? c : '.');
        }
        printf("|\n");
    }
}

typedef enum { LINK_UNKNOWN, LINK_UART_PRESENT, LINK_LINES_FREE } link_verdict_t;

typedef struct {
    link_verdict_t verdict;
    gpio_num_t     esp32_tx_pin;     /* the S3 pin that receives data from the ESP32 */
    int            baud;
    bool           r65_fitted;
} link_result_t;

static link_result_t probe_link(void)
{
    link_result_t r = { .verdict = LINK_UNKNOWN, .esp32_tx_pin = GPIO_NUM_NC, .baud = 0 };
    banner("C. GPIO39/40/41: UART link to the classic ESP32, or free for I2S?");

    pin_class_t c39 = survey_get(PIN_LINK_39);
    pin_class_t c40 = survey_get(PIN_LINK_40);
    pin_class_t c41 = survey_get(PIN_ESP32_EN);

    r.r65_fitted = (c41 == PIN_HELD_HIGH);
    printf("GPIO41: %s -> %s\n", pin_class_str(c41),
           r.r65_fitted ? "connected to ESP32_EN (R65 fitted). Driving it LOW would reset the ESP32."
                        : "not tied to ESP32_EN (R65 not fitted, matches schematic).");

    /* An idle UART TX line is driven HIGH, so the ESP32's TX shows up as HELD_HIGH. */
    if (c39 == PIN_HELD_HIGH && c40 != PIN_HELD_HIGH) r.esp32_tx_pin = PIN_LINK_39;
    if (c40 == PIN_HELD_HIGH && c39 != PIN_HELD_HIGH) r.esp32_tx_pin = PIN_LINK_40;
    printf("static levels: GPIO39=%s GPIO40=%s\n", pin_class_str(c39), pin_class_str(c40));

    countdown("Connect a phone to Bluetooth device 'TAIJI_KNOB_AUDIO', start music and "
              "SKIP TRACKS a few times during the next 20 s. (Skip this if you have no phone.)", 5);

    gpio_install_isr_service(0);
    for (int i = 0; i < 2; i++) {
        s_edge[i].edges = 0;
        s_edge[i].min_us = INT64_MAX;
        pin_make_input(s_edge[i].pin, GPIO_FLOATING);
        gpio_set_intr_type(s_edge[i].pin, GPIO_INTR_ANYEDGE);
        gpio_isr_handler_add(s_edge[i].pin, edge_isr, &s_edge[i]);
    }
    for (int s = SNIFF_SECONDS; s > 0; s -= 5) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        printf("    edges so far: GPIO39=%" PRIu32 "  GPIO40=%" PRIu32 "\n", s_edge[0].edges, s_edge[1].edges);
    }
    for (int i = 0; i < 2; i++) {
        gpio_isr_handler_remove(s_edge[i].pin);
        gpio_set_intr_type(s_edge[i].pin, GPIO_INTR_DISABLE);
    }

    int busy = -1;
    for (int i = 0; i < 2; i++) {
        printf("GPIO%d: %" PRIu32 " edges", s_edge[i].pin, s_edge[i].edges);
        if (s_edge[i].edges > 1) {
            int64_t m = s_edge[i].min_us;
            printf(", shortest pulse %lld us (~%lld baud; ISR-based, unreliable above ~250k)",
                   (long long)m, (long long)(m > 0 ? 1000000 / m : 0));
            if (busy < 0 || s_edge[i].edges > s_edge[busy].edges) busy = i;
        }
        printf("\n");
    }

    if (busy >= 0) {
        gpio_num_t rx = s_edge[busy].pin;
        if (r.esp32_tx_pin == GPIO_NUM_NC) r.esp32_tx_pin = rx;
        printf("\nTraffic seen on GPIO%d. Trying RX-only decode at standard bauds "
               "(keep skipping tracks)...\n", rx);
        uart_trial_t best = {0};
        float best_score = -1;
        for (size_t b = 0; b < N_BAUDS; b++) {
            uart_trial_t t = { .baud = k_bauds[b] };
            uart_rx_trial(rx, &t);
            float score = t.bytes ? (float)t.bytes / (1.0f + 4.0f * t.frame_errs) : 0;
            printf("    %7d baud: %5" PRIu32 " bytes, %4" PRIu32 " frame errors\n",
                   t.baud, t.bytes, t.frame_errs);
            if (score > best_score) { best_score = score; best = t; }
        }
        if (best.bytes > 0) {
            r.baud = best.baud;
            printf("Best match: %d baud. First bytes:\n", best.baud);
            hexdump(best.sample, best.sample_len);
        } else {
            printf("No clean bytes decoded (traffic may have stopped during the trials).\n");
        }
    }

    if (r.esp32_tx_pin != GPIO_NUM_NC) {
        r.verdict = LINK_UART_PRESENT;
    } else if (c39 == PIN_FLOATING && c40 == PIN_FLOATING && c41 == PIN_FLOATING && busy < 0) {
        r.verdict = LINK_LINES_FREE;
    }
    return r;
}

/* -------------------------------------------- D/E. I2C + DRV2605 haptic ---- */
#define DRV_STATUS     0x00
#define DRV_MODE       0x01
#define DRV_RTP        0x02
#define DRV_LIBRARY    0x03
#define DRV_WAVESEQ1   0x04
#define DRV_WAVESEQ2   0x05
#define DRV_GO         0x0C
#define DRV_OVERDRIVE  0x0D
#define DRV_SUSTAINPOS 0x0E
#define DRV_SUSTAINNEG 0x0F
#define DRV_BREAK      0x10
#define DRV_AUDIOMAX   0x13
#define DRV_RATEDV     0x16
#define DRV_CLAMPV     0x17
#define DRV_FEEDBACK   0x1A
#define DRV_CONTROL1   0x1B
#define DRV_CONTROL2   0x1C
#define DRV_CONTROL3   0x1D
#define DRV_CONTROL4   0x1E

typedef enum { HEN_UNKNOWN, HEN_NOT_NEEDED, HEN_MUST_DRIVE_HIGH, HEN_HELD_LOW_PROBLEM } haptic_en_t;

typedef struct {
    bool        i2c_ok;
    bool        touch_found;
    bool        drv_found;
    int         drv_id;
    haptic_en_t en;
    bool        diag_ok;
    bool        diag_ran;
} i2c_result_t;

static i2c_master_bus_handle_t s_bus;

static bool i2c_present(uint8_t addr)
{
    return i2c_master_probe(s_bus, addr, 50) == ESP_OK;
}

static esp_err_t drv_wr(i2c_master_dev_handle_t d, uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    return i2c_master_transmit(d, b, 2, 100);
}

static int drv_rd(i2c_master_dev_handle_t d, uint8_t reg)
{
    uint8_t v = 0;
    if (i2c_master_transmit_receive(d, &reg, 1, &v, 1, 100) != ESP_OK) return -1;
    return v;
}

static void drv_play(i2c_master_dev_handle_t d, uint8_t library, uint8_t effect)
{
    drv_wr(d, DRV_LIBRARY, library);
    drv_wr(d, DRV_WAVESEQ1, effect);
    drv_wr(d, DRV_WAVESEQ2, 0);
    drv_wr(d, DRV_GO, 1);
    for (int i = 0; i < 100; i++) {              /* wait until GO self-clears (<=1 s) */
        vTaskDelay(pdMS_TO_TICKS(10));
        int g = drv_rd(d, DRV_GO);
        if (g >= 0 && !(g & 1)) break;
    }
}

static const char *drv_id_str(int id)
{
    switch (id) {
    case 3: return "DRV2605";
    case 4: return "DRV2604";
    case 6: return "DRV2604L";
    case 7: return "DRV2605L";
    default: return "unknown";
    }
}

static i2c_result_t probe_i2c(void)
{
    i2c_result_t r = { .en = HEN_UNKNOWN, .drv_id = -1 };
    banner("D. I2C bus (GPIO11/12): touch + haptic, HAPTIC_EN wiring");

    if (survey_get(PIN_I2C_SDA) != PIN_HELD_HIGH || survey_get(PIN_I2C_SCL) != PIN_HELD_HIGH) {
        printf("SDA/SCL are not both idling HIGH -> bus not started (won't fight a stuck bus).\n");
        return r;
    }
    i2c_master_bus_config_t bc = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = PIN_I2C_SDA,
        .scl_io_num = PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    if (i2c_new_master_bus(&bc, &s_bus) != ESP_OK) {
        printf("i2c_new_master_bus failed\n");
        return r;
    }
    r.i2c_ok = true;

    /* GPIO38 is a bare input (no pull) at this point. */
    printf("Full scan:");
    int found = 0;
    for (uint8_t a = 0x08; a < 0x78; a++) {
        if (i2c_present(a)) { printf(" 0x%02X", a); found++; }
    }
    printf("%s\n", found ? "" : " (nothing)");

    r.drv_found = i2c_present(ADDR_DRV2605);
    r.touch_found = i2c_present(ADDR_TOUCH);

    /* ---- work out how DRV2605 EN is wired, using pulls only ---- */
    pin_class_t c38 = survey_get(PIN_HAPTIC_EN);
    printf("GPIO38 class: %s, DRV2605 (0x5A) %s\n", pin_class_str(c38), r.drv_found ? "ACKs" : "silent");
    if (c38 == PIN_HELD_HIGH) {
        r.en = r.drv_found ? HEN_NOT_NEEDED : HEN_UNKNOWN;
        printf("-> EN is held high on the board. Firmware does not need to drive GPIO38.\n");
    } else if (c38 == PIN_HELD_LOW) {
        r.en = HEN_HELD_LOW_PROBLEM;
        printf("-> Something holds GPIO38 LOW. Not fighting it. Leave GPIO38 alone.\n");
    } else if (c38 == PIN_FLOATING) {
        gpio_set_pull_mode(PIN_HAPTIC_EN, GPIO_PULLDOWN_ONLY);
        vTaskDelay(pdMS_TO_TICKS(5));
        bool with_down = i2c_present(ADDR_DRV2605);
        gpio_set_pull_mode(PIN_HAPTIC_EN, GPIO_PULLUP_ONLY);
        vTaskDelay(pdMS_TO_TICKS(5));               /* DRV2605 needs ~250 us after EN */
        bool with_up = i2c_present(ADDR_DRV2605);
        printf("DRV2605 with 45k pull-down on GPIO38: %s, with 45k pull-up: %s\n",
               with_down ? "ACK" : "silent", with_up ? "ACK" : "silent");
        if (with_up && !with_down) {
            r.en = HEN_MUST_DRIVE_HIGH;
            r.drv_found = true;
            printf("-> GPIO38 IS the DRV2605 EN pin and nothing else drives it.\n"
                   "   Firmware must drive GPIO38 HIGH (safe: verified high-impedance input).\n"
                   "   For the rest of this probe the internal pull-up keeps it enabled.\n");
        } else if (with_up && with_down) {
            r.en = HEN_NOT_NEEDED;
            r.drv_found = true;
            gpio_set_pull_mode(PIN_HAPTIC_EN, GPIO_FLOATING);
            printf("-> DRV2605 does not depend on GPIO38. EN is tied elsewhere. Leave GPIO38 alone.\n");
        } else {
            gpio_set_pull_mode(PIN_HAPTIC_EN, GPIO_FLOATING);
            printf("-> DRV2605 not reachable either way. Check I2C wiring / board revision.\n");
        }
    }

    /* ---- touch: CST816 sleeps and may not ACK until touched ---- */
    if (!r.touch_found) {
        countdown("Touch controller (0x15) did not answer. Keep a finger on the screen for 5 s.", 3);
        for (int i = 0; i < 50 && !r.touch_found; i++) {
            r.touch_found = i2c_present(ADDR_TOUCH);
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
    printf("CST816 touch (0x15): %s\n", r.touch_found ? "found" : "not found");
    return r;
}

static void probe_haptic(i2c_result_t *r)
{
    banner("E. DRV2605 haptic driver");
    if (!r->drv_found) {
        printf("skipped (DRV2605 not reachable)\n");
        return;
    }
    i2c_master_dev_handle_t d;
    i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = ADDR_DRV2605,
        .scl_speed_hz = 100000,
    };
    if (i2c_master_bus_add_device(s_bus, &dc, &d) != ESP_OK) return;

    int st = drv_rd(d, DRV_STATUS);
    r->drv_id = st >= 0 ? (st >> 5) : -1;
    printf("STATUS 0x%02X -> device ID %d = %s, OVER_TEMP=%d, OC_DETECT=%d\n",
           st, r->drv_id, drv_id_str(r->drv_id), (st >> 1) & 1, st & 1);

    const uint8_t regs[] = { DRV_MODE, DRV_LIBRARY, DRV_RATEDV, DRV_CLAMPV, DRV_FEEDBACK,
                             DRV_CONTROL1, DRV_CONTROL2, DRV_CONTROL3, DRV_CONTROL4 };
    const char *names[] = { "MODE", "LIBRARY", "RATED_V", "OD_CLAMP", "FEEDBACK",
                            "CONTROL1", "CONTROL2", "CONTROL3", "CONTROL4" };
    printf("power-on register values:\n");
    for (size_t i = 0; i < sizeof(regs); i++) {
        printf("    %-9s (0x%02X) = 0x%02X\n", names[i], regs[i], drv_rd(d, regs[i]));
    }
    int fb = drv_rd(d, DRV_FEEDBACK);
    printf("    -> actuator type bit (N_ERM_LRA) = %s at power-on\n", (fb & 0x80) ? "LRA" : "ERM");

    /* Same configuration as both vendor demos (SensorLib initImpl): ERM, open loop. */
    drv_wr(d, DRV_MODE, 0x00);                    /* leave standby, internal trigger */
    drv_wr(d, DRV_RTP, 0x00);
    drv_wr(d, DRV_OVERDRIVE, 0x00);
    drv_wr(d, DRV_SUSTAINPOS, 0x00);
    drv_wr(d, DRV_SUSTAINNEG, 0x00);
    drv_wr(d, DRV_BREAK, 0x00);
    drv_wr(d, DRV_AUDIOMAX, 0x64);
    int c3 = drv_rd(d, DRV_CONTROL3);
    if (fb < 0 || c3 < 0) {
        printf("register read failed; skipping haptic tests\n");
        i2c_master_bus_rm_device(d);
        return;
    }
    drv_wr(d, DRV_FEEDBACK, (uint8_t)(fb & 0x7F));             /* ERM */
    drv_wr(d, DRV_CONTROL3, (uint8_t)(c3 | 0x20));             /* ERM_OPEN_LOOP */

    /* Actuator diagnostics (MODE=6). Checks for open/short actuator. */
    drv_wr(d, DRV_MODE, 0x06);
    drv_wr(d, DRV_GO, 1);
    bool done = false;
    for (int i = 0; i < 150; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
        int g = drv_rd(d, DRV_GO);
        if (g >= 0 && !(g & 1)) { done = true; break; }
    }
    st = drv_rd(d, DRV_STATUS);
    r->diag_ran = done;
    r->diag_ok = done && st >= 0 && !(st & 0x08);
    printf("diagnostics: %s (STATUS 0x%02X, DIAG_RESULT=%d)\n",
           !done ? "timed out" : (r->diag_ok ? "actuator OK" : "actuator open/short or out of range"),
           st, (st >> 3) & 1);
    drv_wr(d, DRV_MODE, 0x00);

    countdown("Hold the knob. Feel test: 4 groups, 1 s apart.", 3);
    printf("  [1] library 1 (ERM A, Arduino demo)  effect 1 'strong click'  x3\n");
    for (int i = 0; i < 3; i++) { drv_play(d, 1, 1);  vTaskDelay(pdMS_TO_TICKS(1000)); }
    printf("  [2] library 5 (ERM E, ESP-IDF demo)  effect 1 'strong click'  x3\n");
    for (int i = 0; i < 3; i++) { drv_play(d, 5, 1);  vTaskDelay(pdMS_TO_TICKS(1000)); }
    printf("  [3] library 1  effect 24 'sharp tick' x3   (candidate detent feel)\n");
    for (int i = 0; i < 3; i++) { drv_play(d, 1, 24); vTaskDelay(pdMS_TO_TICKS(1000)); }
    printf("  [4] library 1  effect 27 'short double click' x1 (candidate end-stop)\n");
    drv_play(d, 1, 27);
    vTaskDelay(pdMS_TO_TICKS(500));
    printf("If none of these were felt but diagnostics said OK, the motor is probably an LRA\n"
           "and needs LRA closed-loop setup + auto-calibration (not attempted by this probe).\n");

    drv_wr(d, DRV_MODE, 0x40);                    /* STANDBY */
    i2c_master_bus_rm_device(d);
}

/* ------------------------------------------------- F. rotary knob ---- */
typedef struct { uint32_t t_us; uint8_t ab; } knob_tr_t;   /* ab: bit1=A, bit0=B */

#define KNOB_MAX_TR 4096
static knob_tr_t s_tr[KNOB_MAX_TR];
static volatile uint32_t s_tr_n;
static volatile uint8_t  s_last_ab;
static int64_t s_t0;

static void knob_sample_cb(void *arg)
{
    uint8_t ab = (uint8_t)((gpio_get_level(PIN_ENC_A) << 1) | gpio_get_level(PIN_ENC_B));
    if (ab != s_last_ab && s_tr_n < KNOB_MAX_TR) {
        s_tr[s_tr_n].t_us = (uint32_t)(esp_timer_get_time() - s_t0);
        s_tr[s_tr_n].ab = ab;
        s_tr_n++;
    }
    s_last_ab = ab;
}

typedef enum { KNOB_NONE_SEEN, KNOB_BIDI, KNOB_QUAD, KNOB_UNCLEAR } knob_kind_t;

typedef struct {
    knob_kind_t kind;
    char        line;            /* BIDI: which line pulses ('A'/'B'); QUAD: which leads */
    int         falls_a, falls_b;
    int         both_low_events;
    uint32_t    min_low_a, min_low_b, max_low_a, max_low_b;
} knob_phase_t;

/*
 * Polarity-agnostic: a "pulse" on a line is any excursion AWAY from that line's rest level
 * (the level seen while the knob sits in a detent). The vendor demo assumes rest = HIGH with
 * low pulses; RostiMelk/knob describes rest = LOW with high pulses. Both are handled.
 * (Field names say "falls"/"low" for history; they mean "pulse starts"/"pulse width".)
 */
static knob_phase_t analyze_knob(uint8_t idle_ab)
{
    knob_phase_t p = { .min_low_a = UINT32_MAX, .min_low_b = UINT32_MAX };
    const bool ia = idle_ab & 2, ib = idle_ab & 1;
    uint8_t prev = idle_ab;
    uint32_t a_start = 0, b_start = 0;
    int a_leads = 0, b_leads = 0;
    for (uint32_t i = 0; i < s_tr_n; i++) {
        uint8_t ab = s_tr[i].ab;
        bool a = ab & 2, b = ab & 1, pa = prev & 2, pb = prev & 1;
        uint32_t t = s_tr[i].t_us;
        bool a_away = a != ia, b_away = b != ib, pa_away = pa != ia, pb_away = pb != ib;
        if (!pa_away && a_away) { p.falls_a++; a_start = t; if (!b_away) a_leads++; }
        if (!pb_away && b_away) { p.falls_b++; b_start = t; if (!a_away) b_leads++; }
        if (pa_away && !a_away && a_start) {
            uint32_t w = t - a_start;
            if (w < p.min_low_a) p.min_low_a = w;
            if (w > p.max_low_a) p.max_low_a = w;
        }
        if (pb_away && !b_away && b_start) {
            uint32_t w = t - b_start;
            if (w < p.min_low_b) p.min_low_b = w;
            if (w > p.max_low_b) p.max_low_b = w;
        }
        if (a_away && b_away && !(pa_away && pb_away)) p.both_low_events++;
        prev = ab;
    }
    int fa = p.falls_a, fb = p.falls_b;
    if (fa == 0 && fb == 0) {
        p.kind = KNOB_NONE_SEEN;
    } else if (fb * 5 <= fa) {                     /* B quiet (<20 %) -> per-direction pulse on A */
        p.kind = KNOB_BIDI; p.line = 'A';
    } else if (fa * 5 <= fb) {
        p.kind = KNOB_BIDI; p.line = 'B';
    } else if (p.both_low_events > 0 && fa > 0 && fb > 0) {
        p.kind = KNOB_QUAD; p.line = (a_leads >= b_leads) ? 'A' : 'B';
    } else {
        p.kind = KNOB_UNCLEAR;
    }
    return p;
}

static void print_knob_phase(const char *dir, const knob_phase_t *p)
{
    const char *k = p->kind == KNOB_BIDI ? "BIDI (one line pulses per direction)" :
                    p->kind == KNOB_QUAD ? "QUADRATURE (both lines, phase-shifted)" :
                    p->kind == KNOB_NONE_SEEN ? "no movement seen" : "unclear";
    printf("%s: %s\n", dir, k);
    printf("    pulses A=%d B=%d  (asked for %d detents -> %.1f / %.1f per detent)\n",
           p->falls_a, p->falls_b, KNOB_DETENTS_ASKED,
           p->falls_a / (float)KNOB_DETENTS_ASKED, p->falls_b / (float)KNOB_DETENTS_ASKED);
    if (p->kind == KNOB_BIDI)  printf("    pulsing line: %c\n", p->line);
    if (p->kind == KNOB_QUAD)  printf("    leading line: %c\n", p->line);
    if (p->min_low_a != UINT32_MAX)
        printf("    A pulse width: %" PRIu32 "..%" PRIu32 " us\n", p->min_low_a, p->max_low_a);
    if (p->min_low_b != UINT32_MAX)
        printf("    B pulse width: %" PRIu32 "..%" PRIu32 " us\n", p->min_low_b, p->max_low_b);
}

typedef struct {
    knob_phase_t cw, ccw;
    uint8_t idle_ab;
} knob_result_t;

static knob_phase_t knob_capture(const char *prompt, uint8_t idle_ab)
{
    countdown(prompt, 3);
    s_tr_n = 0;
    s_last_ab = idle_ab;
    s_t0 = esp_timer_get_time();
    esp_timer_handle_t tmr;
    esp_timer_create_args_t a = { .callback = knob_sample_cb, .name = "knobprobe",
                                  .dispatch_method = ESP_TIMER_TASK };
    ESP_ERROR_CHECK(esp_timer_create(&a, &tmr));
    ESP_ERROR_CHECK(esp_timer_start_periodic(tmr, KNOB_SAMPLE_US));
    vTaskDelay(pdMS_TO_TICKS(KNOB_PHASE_SECONDS * 1000));
    esp_timer_stop(tmr);
    esp_timer_delete(tmr);
    printf("    captured %" PRIu32 " transitions%s\n", s_tr_n,
           s_tr_n >= KNOB_MAX_TR ? " (buffer full: turned too much)" : "");
    return analyze_knob(idle_ab);
}

static knob_result_t probe_knob(void)
{
    knob_result_t r;
    banner("F. Rotary knob (GPIO8 = A, GPIO7 = B), same pull-ups as the vendor demo");
    pin_make_input(PIN_ENC_A, GPIO_PULLUP_ONLY);
    pin_make_input(PIN_ENC_B, GPIO_PULLUP_ONLY);
    vTaskDelay(pdMS_TO_TICKS(5));
    r.idle_ab = (uint8_t)((gpio_get_level(PIN_ENC_A) << 1) | gpio_get_level(PIN_ENC_B));
    printf("idle levels (not touching the knob): A=%d B=%d\n", (r.idle_ab >> 1) & 1, r.idle_ab & 1);

    char msg[96];
    snprintf(msg, sizeof msg, "Turn the knob CLOCKWISE exactly %d clicks, slowly, within %d s.",
             KNOB_DETENTS_ASKED, KNOB_PHASE_SECONDS);
    r.cw = knob_capture(msg, r.idle_ab);
    print_knob_phase("CW ", &r.cw);

    snprintf(msg, sizeof msg, "Now turn COUNTER-clockwise exactly %d clicks, slowly, within %d s.",
             KNOB_DETENTS_ASKED, KNOB_PHASE_SECONDS);
    r.ccw = knob_capture(msg, r.idle_ab);
    print_knob_phase("CCW", &r.ccw);

    gpio_set_pull_mode(PIN_ENC_A, GPIO_FLOATING);
    gpio_set_pull_mode(PIN_ENC_B, GPIO_FLOATING);
    return r;
}

/* --------------------------------------------------- G. battery ADC ---- */
static float probe_battery(void)
{
    banner("G. Battery voltage (GPIO1 / ADC1_CH0, divider x2)");
    adc_oneshot_unit_handle_t u;
    adc_oneshot_unit_init_cfg_t uc = { .unit_id = ADC_UNIT_1 };
    if (adc_oneshot_new_unit(&uc, &u) != ESP_OK) return -1;
    adc_oneshot_chan_cfg_t cc = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    adc_oneshot_config_channel(u, ADC_CHANNEL_0, &cc);

    adc_cali_handle_t cal = NULL;
    adc_cali_curve_fitting_config_t cf = { .unit_id = ADC_UNIT_1, .chan = ADC_CHANNEL_0,
                                           .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    bool have_cal = adc_cali_create_scheme_curve_fitting(&cf, &cal) == ESP_OK;

    int sum_mv = 0, n = 0;
    for (int i = 0; i < 16; i++) {
        int raw, mv;
        if (adc_oneshot_read(u, ADC_CHANNEL_0, &raw) != ESP_OK) continue;
        if (have_cal && adc_cali_raw_to_voltage(cal, raw, &mv) == ESP_OK) sum_mv += mv;
        else sum_mv += raw * 3300 / 4095;
        n++;
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    float v = n ? (sum_mv / (float)n) * 2.0f / 1000.0f : -1;
    printf("battery: %.2f V %s\n", v,
           v < 2.5f ? "(no battery / charger output only, reading is not meaningful)" : "");
    if (have_cal) adc_cali_delete_scheme_curve_fitting(cal);
    adc_oneshot_del_unit(u);
    return v;
}

/* --------------------------------------------------------- summary ---- */
static void summary(const chip_result_t *c, const link_result_t *l, const i2c_result_t *i,
                    const knob_result_t *k)
{
    banner("SUMMARY");
    bool chip_ok = c->flash_bytes == 16u << 20 && c->psram_bytes >= 8u << 20;
    printf("[%s] S3 module: %u MB flash, %u MB PSRAM\n", chip_ok ? " OK " : "WARN",
           (unsigned)(c->flash_bytes >> 20), (unsigned)(c->psram_bytes >> 20));

    switch (l->verdict) {
    case LINK_UART_PRESENT:
        printf("[ OK ] Dual-chip revision (matches your schematic): GPIO%d receives the ESP32's UART TX",
               l->esp32_tx_pin);
        if (l->baud) printf(" at ~%d baud", l->baud);
        printf(".\n       -> 07_Audio_Test's I2S pins (39/40/41) are NOT for this board. Don't run it.\n");
        break;
    case LINK_LINES_FREE:
        printf("[INFO] GPIO39/40/41 all high-impedance and silent. Either this revision routes them to an\n"
               "       I2S amp (07_Audio_Test layout), or the ESP32 was not running. Re-run after a power\n"
               "       cycle and check that 'TAIJI_KNOB_AUDIO' shows up on your phone.\n");
        break;
    default:
        printf("[WARN] GPIO39/40 inconclusive. Treat them as RESERVED (do not drive).\n");
        break;
    }
    printf("[INFO] GPIO41 -> ESP32_EN: %s\n", l->r65_fitted ? "connected (never drive low by accident)" : "not connected");

    printf("[%s] Touch CST816 @0x15\n", i->touch_found ? " OK " : "WARN");
    printf("[%s] Haptic %s @0x5A%s\n", i->drv_found ? " OK " : "FAIL", drv_id_str(i->drv_id),
           i->diag_ran ? (i->diag_ok ? ", actuator diag OK" : ", actuator diag FAILED") : "");

    printf("\n---- paste into knob_starter/main/board_config.h ----\n");
    if (l->verdict == LINK_LINES_FREE) {
        printf("#define BOARD_REV                    BOARD_REV_S3_I2S   /* 39/40/41 silent + high-Z: S3 drives the DAC.\n"
               "                                                       Only keep this if the ESP32 WAS running (BT name visible). */\n");
    } else {
        printf("#define BOARD_REV                    BOARD_REV_UART_LINK  /* %s */\n",
               l->verdict == LINK_UART_PRESENT ? "UART link to the ESP32 detected" : "inconclusive: the safe choice");
    }
    if (l->verdict != LINK_LINES_FREE) {
        printf("#define BOARD_COPRO_EN_DRIVE    %d   /* %s */\n", l->r65_fitted ? 1 : 0,
               l->r65_fitted ? "GPIO41 reaches ESP32_EN: may hold the ESP32 in reset (saves power;\n"
                               "                                      0 if you use its Bluetooth audio)"
                             : "GPIO41 is not wired to ESP32_EN (R65 not fitted)");
    }
    printf("#define BOARD_HAPTIC_EN_DRIVE   %d   /* %s */\n",
           i->en == HEN_MUST_DRIVE_HIGH ? 1 : 0,
           i->en == HEN_MUST_DRIVE_HIGH ? "GPIO38 is DRV2605 EN, nothing else drives it" :
           i->en == HEN_NOT_NEEDED ? "EN tied on board; leave GPIO38 alone" : "unknown: leave GPIO38 alone");

    const knob_phase_t *cw = &k->cw, *ccw = &k->ccw;
    if (cw->kind == KNOB_BIDI && ccw->kind == KNOB_BIDI && cw->line != ccw->line) {
        printf("#define BOARD_KNOB_MODE         KNOB_MODE_BIDI\n");
        printf("#define BOARD_KNOB_INVERT       %d   /* CW pulses line %c */\n", cw->line == 'A' ? 0 : 1, cw->line);
    } else if (cw->kind == KNOB_QUAD && ccw->kind == KNOB_QUAD && cw->line != ccw->line) {
        int edges = cw->falls_a + cw->falls_b;
        int per = (edges * 2 + KNOB_DETENTS_ASKED / 2) / KNOB_DETENTS_ASKED;  /* transitions = 2x falls */
        if (per < 1) per = 1;
        printf("#define BOARD_KNOB_MODE         KNOB_MODE_QUAD\n");
        printf("#define BOARD_KNOB_STEPS_PER_DETENT %d\n", per);
        printf("#define BOARD_KNOB_INVERT       %d   /* CW: line %c leads */\n", cw->line == 'A' ? 0 : 1, cw->line);
    } else {
        printf("/* knob: inconclusive (CW=%d, CCW=%d). Re-run and turn slower, exactly %d clicks. */\n",
               cw->kind, ccw->kind, KNOB_DETENTS_ASKED);
    }
    if (k->idle_ab == 3 || k->idle_ab == 0) {
        printf("#define BOARD_KNOB_IDLE_LEVEL        %d   /* both lines rest %s */\n", k->idle_ab ? 1 : 0, k->idle_ab ? "HIGH" : "LOW");
    } else {
        printf("/* knob lines rest at different levels (A=%d B=%d): keep BOARD_KNOB_IDLE_LEVEL -1 (learned at boot) */\n",
               (k->idle_ab >> 1) & 1, k->idle_ab & 1);
    }
    uint32_t minw = cw->min_low_a;
    if (cw->min_low_b < minw) minw = cw->min_low_b;
    if (ccw->min_low_a < minw) minw = ccw->min_low_a;
    if (ccw->min_low_b < minw) minw = ccw->min_low_b;
    if (minw != UINT32_MAX) {
        printf("/* shortest knob pulse: %" PRIu32 " us -> keep BOARD_KNOB_DEBOUNCE_MS below %" PRIu32 " */\n",
               minw, minw / 2000 ? minw / 2000 : 1);
    }
    printf("-----------------------------------------------------\n");
    printf("Probe finished. Nothing was driven; all pins are left as inputs.\n");
}

void app_main(void)
{
    esp_log_level_set("gpio", ESP_LOG_WARN);      /* gpio_config is chatty */
    vTaskDelay(pdMS_TO_TICKS(4000));              /* give knob-flash / idf.py monitor time to attach */
    printf("\nESP32-S3 Knob 1.8\" revision probe. Inputs and weak pulls only.\n");

    chip_result_t c = probe_chip();
    probe_pins();
    link_result_t l = probe_link();
    i2c_result_t  i = probe_i2c();
    probe_haptic(&i);
    knob_result_t k = probe_knob();
    probe_battery();
    summary(&c, &l, &i, &k);
    ESP_LOGI(TAG, "done; idle");
}
