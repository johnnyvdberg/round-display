#include "knob.h"
#include "board_config.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"

static const char *TAG = "knob";

#define KNOB_SAMPLE_US 1000

typedef struct {
    uint8_t stable;        /* debounced level */
    uint8_t cnt;           /* consecutive samples disagreeing with stable */
} line_t;

static line_t s_a, s_b;
static uint8_t s_idle_a = 1, s_idle_b = 1;   /* level of each line while resting in a detent */
static QueueHandle_t s_q;
static esp_timer_handle_t s_timer;
static bool s_paused;
static volatile int32_t s_count;
static int64_t s_last_step_us;
#if BOARD_KNOB_MODE == KNOB_MODE_QUAD
static int8_t s_quad_acc;
static uint8_t s_quad_prev;
#endif

/* returns 1 on rising edge, -1 on falling edge, 0 otherwise */
static int debounce(line_t *l, uint8_t raw)
{
    if (raw == l->stable) {
        l->cnt = 0;
        return 0;
    }
    if (++l->cnt < BOARD_KNOB_DEBOUNCE_MS) return 0;
    l->cnt = 0;
    l->stable = raw;
    return raw ? 1 : -1;
}

static void emit(int8_t d)
{
#if BOARD_KNOB_INVERT
    d = -d;
#endif
    int64_t now = esp_timer_get_time();
    int64_t dt = (now - s_last_step_us) / 1000;
    s_last_step_us = now;
    s_count += d;
    knob_event_t ev = { .delta = d, .src = KNOB_SRC_TURN, .dt_ms = dt > 65535 ? 65535 : (uint32_t)dt };
    xQueueSend(s_q, &ev, 0);            /* drop if the consumer is badly behind */
}

static void sample_cb(void *arg)
{
    int ea = debounce(&s_a, (uint8_t)gpio_get_level(BOARD_KNOB_PIN_A));
    int eb = debounce(&s_b, (uint8_t)gpio_get_level(BOARD_KNOB_PIN_B));

#if BOARD_KNOB_MODE == KNOB_MODE_BIDI
    /* Count when a line RETURNS to its resting level, i.e. at the end of a pulse, whatever the
     * polarity. (Vendor demo: idle high, low pulses. RostiMelk/knob describes the opposite;
     * this works for both and rev_probe reports which one you have.) */
    if (ea && s_a.stable == s_idle_a) emit(+1);
    if (eb && s_b.stable == s_idle_b) emit(-1);
#else
    (void)ea; (void)eb;
    /* Gray-code transition table: index = prev(2 bits) << 2 | curr(2 bits) */
    static const int8_t table[16] = { 0, -1, +1, 0,  +1, 0, 0, -1,  -1, 0, 0, +1,  0, +1, -1, 0 };
    uint8_t cur = (uint8_t)((s_a.stable << 1) | s_b.stable);
    if (cur != s_quad_prev) {
        s_quad_acc += table[(s_quad_prev << 2) | cur];
        s_quad_prev = cur;
        if (s_quad_acc >= BOARD_KNOB_STEPS_PER_DETENT)       { emit(+1); s_quad_acc = 0; }
        else if (s_quad_acc <= -BOARD_KNOB_STEPS_PER_DETENT) { emit(-1); s_quad_acc = 0; }
        if (cur == ((s_idle_a << 1) | s_idle_b)) s_quad_acc = 0;  /* resting in a detent: resync */
    }
#endif
}

esp_err_t knob_start(void)
{
    gpio_config_t c = {
        .pin_bit_mask = (1ULL << BOARD_KNOB_PIN_A) | (1ULL << BOARD_KNOB_PIN_B),
        .mode = GPIO_MODE_INPUT,                 /* shared with the classic ESP32: input only */
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&c));

    s_a.stable = (uint8_t)gpio_get_level(BOARD_KNOB_PIN_A);
    s_b.stable = (uint8_t)gpio_get_level(BOARD_KNOB_PIN_B);
#if BOARD_KNOB_IDLE_LEVEL < 0
    s_idle_a = s_a.stable;              /* learned at boot: the knob rests in a detent */
    s_idle_b = s_b.stable;
#else
    s_idle_a = s_idle_b = BOARD_KNOB_IDLE_LEVEL;
#endif
#if BOARD_KNOB_MODE == KNOB_MODE_QUAD
    s_quad_prev = (uint8_t)((s_a.stable << 1) | s_b.stable);
#endif
    s_last_step_us = esp_timer_get_time();

    s_q = xQueueCreate(32, sizeof(knob_event_t));
    if (!s_q) return ESP_ERR_NO_MEM;

    const esp_timer_create_args_t a = {
        .callback = sample_cb,
        .name = "knob",
        .dispatch_method = ESP_TIMER_TASK,
    };
    ESP_ERROR_CHECK(esp_timer_create(&a, &s_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(s_timer, KNOB_SAMPLE_US));
    ESP_LOGI(TAG, "mode=%s A=GPIO%d B=GPIO%d rest level A=%d B=%d",
             BOARD_KNOB_MODE == KNOB_MODE_BIDI ? "BIDI" : "QUAD",
             BOARD_KNOB_PIN_A, BOARD_KNOB_PIN_B, s_idle_a, s_idle_b);
    return ESP_OK;
}

QueueHandle_t knob_queue(void) { return s_q; }
int32_t knob_count(void) { return s_count; }

void knob_pause(void)
{
    if (s_paused || !s_timer) return;
    esp_timer_stop(s_timer);
    s_paused = true;
}

void knob_resume(void)
{
    if (!s_paused) return;
    /* Start from the lines as they are now. A detent that is half way through its pulse still
     * completes and is counted; the app task ignores turns just after a wake. */
    s_a.stable = (uint8_t)gpio_get_level(BOARD_KNOB_PIN_A);
    s_b.stable = (uint8_t)gpio_get_level(BOARD_KNOB_PIN_B);
    s_a.cnt = s_b.cnt = 0;
#if BOARD_KNOB_MODE == KNOB_MODE_QUAD
    s_quad_prev = (uint8_t)((s_a.stable << 1) | s_b.stable);
    s_quad_acc = 0;
#endif
    s_last_step_us = esp_timer_get_time();
    esp_timer_start_periodic(s_timer, KNOB_SAMPLE_US);
    s_paused = false;
}

void knob_post(uint8_t src)
{
    if (!s_q) return;
    if (src == KNOB_SRC_POKE && uxQueueMessagesWaiting(s_q)) return;
    knob_event_t ev = { .src = src };
    xQueueSend(s_q, &ev, 0);
}

void knob_post_isr(uint8_t src, BaseType_t *woken)
{
    if (!s_q) return;
    knob_event_t ev = { .src = src };
    xQueueSendFromISR(s_q, &ev, woken);
}
