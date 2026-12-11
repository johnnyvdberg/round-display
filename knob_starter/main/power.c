/*
 * power.c — see power.h. Every part follows a switch in board_config.h ("power" section).
 */
#include "power.h"
#include "board_config.h"
#include "knob.h"
#include "touch.h"
#include "freertos/FreeRTOS.h"
#include "driver/gpio.h"
#include "esp_pm.h"
#include "esp_sleep.h"
#include "esp_log.h"
#include "driver/rtc_io.h"
#include "sdkconfig.h"

static const char *TAG = "power";

#if BOARD_PM_ENABLE && !CONFIG_PM_ENABLE
#error "BOARD_PM_ENABLE needs CONFIG_PM_ENABLE=y (sdkconfig.defaults)"
#endif
#if BOARD_PM_LIGHT_SLEEP && !CONFIG_FREERTOS_USE_TICKLESS_IDLE
#error "BOARD_PM_LIGHT_SLEEP needs CONFIG_FREERTOS_USE_TICKLESS_IDLE=y (sdkconfig.defaults)"
#endif

#if BOARD_PM_ENABLE
static esp_pm_lock_handle_t s_cpu_lock;      /* CPU_FREQ_MAX: LVGL is rendering          */
static esp_pm_lock_handle_t s_screen_lock;   /* NO_LIGHT_SLEEP: the screen is on          */
static esp_pm_lock_handle_t s_keep_lock;     /* NO_LIGHT_SLEEP: USB drive mode            */
#endif
static bool s_screen_on = true;
static bool s_touch_armed;

/* ------------------------------------------------------------ wake pins ---- */
#define WAKE_PINS (BOARD_PM_LIGHT_SLEEP || BOARD_TOUCH_INT_WAKE)
#if WAKE_PINS
/* Level interrupts (that is what light-sleep GPIO wake uses): the first one disables all of
 * them, or it would fire again at once. The app task re-arms at the next screen-off. */
static void wake_isr(void *arg)
{
    gpio_intr_disable(BOARD_KNOB_PIN_A);
    gpio_intr_disable(BOARD_KNOB_PIN_B);
#if BOARD_TOUCH_INT_WAKE
    gpio_intr_disable(BOARD_TOUCH_PIN_INT);
#endif
    BaseType_t woken = pdFALSE;
    knob_post_isr(KNOB_SRC_WAKE, &woken);
    if (woken) portYIELD_FROM_ISR();
}

/* Wake when the line leaves the level it has now. */
static void arm(gpio_num_t pin, int level)
{
    gpio_wakeup_enable(pin, level ? GPIO_INTR_LOW_LEVEL : GPIO_INTR_HIGH_LEVEL);  /* sets the intr type too */
    gpio_intr_enable(pin);
}

static void disarm(gpio_num_t pin)
{
    gpio_intr_disable(pin);
    gpio_wakeup_disable(pin);
    gpio_set_intr_type(pin, GPIO_INTR_DISABLE);
}
#endif

/* ----------------------------------------------------------------- init ---- */
void power_init(void)
{
    /* Pad holds set by power_deep_sleep() outlive the sleep: let go of them first. */
    gpio_deep_sleep_hold_dis();
    gpio_hold_dis(BOARD_LCD_PIN_BL);
    /* Dark until display_start() takes the pin for its PWM (the bootloader drove it low too):
     * a floating backlight pin lights the panel while it is still in reset, a white flash. */
    gpio_set_level(BOARD_LCD_PIN_BL, 0);
    gpio_set_direction(BOARD_LCD_PIN_BL, GPIO_MODE_OUTPUT);
#if BOARD_COPRO_EN_DRIVE
    gpio_hold_dis(BOARD_COPRO_PIN_EN);
    power_copro_run(false);
#endif
    if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT1)
        ESP_LOGI(TAG, "woken from deep sleep by the knob");

    esp_err_t e = gpio_install_isr_service(0);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) ESP_LOGE(TAG, "GPIO ISR service: %s", esp_err_to_name(e));
#if BOARD_PM_LIGHT_SLEEP
    gpio_isr_handler_add(BOARD_KNOB_PIN_A, wake_isr, NULL);
    gpio_isr_handler_add(BOARD_KNOB_PIN_B, wake_isr, NULL);
#endif
#if BOARD_TOUCH_INT_WAKE
    const gpio_config_t ti = {
        .pin_bit_mask = 1ULL << BOARD_TOUCH_PIN_INT,
        .mode = GPIO_MODE_INPUT,                  /* the CST816 drives it; we only listen */
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&ti);
    gpio_isr_handler_add(BOARD_TOUCH_PIN_INT, wake_isr, NULL);
#endif

#if BOARD_PM_ENABLE
    esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "render", &s_cpu_lock);
    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "screen", &s_screen_lock);
    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "keep", &s_keep_lock);
    esp_pm_lock_acquire(s_screen_lock);           /* the screen starts on */
    const esp_pm_config_t pm = {
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = BOARD_PM_MIN_MHZ,
        .light_sleep_enable = BOARD_PM_LIGHT_SLEEP,
    };
    e = esp_pm_configure(&pm);
    if (e != ESP_OK) ESP_LOGE(TAG, "esp_pm_configure: %s", esp_err_to_name(e));
#if BOARD_PM_LIGHT_SLEEP
    esp_sleep_enable_gpio_wakeup();
#endif
    ESP_LOGI(TAG, "CPU %d-%d MHz, light sleep %s, touch INT wake %s, co-processor %s",
             BOARD_PM_MIN_MHZ, CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ, BOARD_PM_LIGHT_SLEEP ? "on" : "off",
             BOARD_TOUCH_INT_WAKE ? "on" : "off", BOARD_COPRO_EN_DRIVE ? "held in reset" : "untouched");
#endif
}

/* --------------------------------------------------------------- locks ---- */
void power_render_begin(void)
{
#if BOARD_PM_ENABLE
    esp_pm_lock_acquire(s_cpu_lock);
#endif
}

void power_render_end(void)
{
#if BOARD_PM_ENABLE
    esp_pm_lock_release(s_cpu_lock);
#endif
}

void power_keep_awake(bool on)
{
#if BOARD_PM_ENABLE
    if (on) esp_pm_lock_acquire(s_keep_lock);
    else esp_pm_lock_release(s_keep_lock);
#endif
}

/* -------------------------------------------------------------- screen ---- */
void power_screen_off(void)
{
    if (!s_screen_on) return;
    s_screen_on = false;
#if BOARD_TOUCH_INT_WAKE
    /* The CST816 may NACK here (auto-sleep); its INT setting from earlier stays. A line that
     * already reads low would wake us at once, again and again: then rely on the knob. */
    static bool told;
    bool ok = touch_enable_int();
    s_touch_armed = gpio_get_level(BOARD_TOUCH_PIN_INT) == 1;
    if (s_touch_armed) arm(BOARD_TOUCH_PIN_INT, 1);
    if (!told) {
        told = true;
        ESP_LOGI(TAG, "touch INT wake %s (IrqCtl %s)", s_touch_armed ? "armed" : "NOT armed: INT reads low",
                 ok ? "set" : "not ACKed");
    }
#endif
#if BOARD_PM_LIGHT_SLEEP
    knob_pause();
    arm(BOARD_KNOB_PIN_A, gpio_get_level(BOARD_KNOB_PIN_A));
    arm(BOARD_KNOB_PIN_B, gpio_get_level(BOARD_KNOB_PIN_B));
#endif
#if BOARD_PM_ENABLE
    esp_pm_lock_release(s_screen_lock);
#endif
}

void power_screen_on(void)
{
    if (s_screen_on) return;
    s_screen_on = true;
#if BOARD_PM_ENABLE
    esp_pm_lock_acquire(s_screen_lock);
#endif
#if BOARD_PM_LIGHT_SLEEP
    disarm(BOARD_KNOB_PIN_A);
    disarm(BOARD_KNOB_PIN_B);
    knob_resume();
#endif
#if BOARD_TOUCH_INT_WAKE
    if (s_touch_armed) disarm(BOARD_TOUCH_PIN_INT);
    s_touch_armed = false;
#endif
}

void power_rearm(void)
{
    if (s_screen_on) return;
#if BOARD_TOUCH_INT_WAKE
    s_touch_armed = s_touch_armed && gpio_get_level(BOARD_TOUCH_PIN_INT) == 1;
    if (s_touch_armed) arm(BOARD_TOUCH_PIN_INT, 1);
#endif
#if BOARD_PM_LIGHT_SLEEP
    arm(BOARD_KNOB_PIN_A, gpio_get_level(BOARD_KNOB_PIN_A));
    arm(BOARD_KNOB_PIN_B, gpio_get_level(BOARD_KNOB_PIN_B));
#endif
}

bool power_touch_wake_armed(void) { return s_touch_armed; }

/* ----------------------------------------------------------- deep sleep ---- */
void power_deep_sleep(void)
{
    /* EXT1 wakes on "any line low" or "any line high", the same for every line: wake when the
     * knob lines leave the level they rest at now. GPIO8/7 are RTC pads; their pull-ups stay
     * on through deep sleep with the RTC peripherals powered. */
    int a = gpio_get_level(BOARD_KNOB_PIN_A), b = gpio_get_level(BOARD_KNOB_PIN_B);
    if (a != b) {
        ESP_LOGW(TAG, "deep sleep skipped: knob lines rest at different levels (A=%d B=%d)", a, b);
        return;
    }
    const gpio_num_t pins[] = { BOARD_KNOB_PIN_A, BOARD_KNOB_PIN_B };
    for (int i = 0; i < 2; i++) {
        rtc_gpio_init(pins[i]);
        rtc_gpio_set_direction(pins[i], RTC_GPIO_MODE_INPUT_ONLY);
        rtc_gpio_pulldown_dis(pins[i]);
        if (a) rtc_gpio_pullup_en(pins[i]); else rtc_gpio_pullup_dis(pins[i]);
    }
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    esp_sleep_enable_ext1_wakeup((1ULL << BOARD_KNOB_PIN_A) | (1ULL << BOARD_KNOB_PIN_B),
                                 a ? ESP_EXT1_WAKEUP_ANY_LOW : ESP_EXT1_WAKEUP_ANY_HIGH);
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);

    /* Digital pads float in deep sleep unless held: keep the backlight (and the co-processor's
     * EN) low. power_init() releases the holds after the wake-up boot. */
    gpio_set_level(BOARD_LCD_PIN_BL, 0);
    gpio_set_direction(BOARD_LCD_PIN_BL, GPIO_MODE_OUTPUT);
    gpio_hold_en(BOARD_LCD_PIN_BL);
#if BOARD_COPRO_EN_DRIVE
    gpio_hold_en(BOARD_COPRO_PIN_EN);
#endif
    gpio_deep_sleep_hold_en();
    ESP_LOGI(TAG, "deep sleep: turn the knob to wake");
    vTaskDelay(pdMS_TO_TICKS(20));               /* let the log line out */
    esp_deep_sleep_start();
}

/* --------------------------------------------------------- co-processor ---- */
void power_copro_run(bool run)
{
#if BOARD_COPRO_EN_DRIVE
    if (run) {
        /* Release: the ESP32's own pull-up/RC on EN takes it out of reset. */
        gpio_set_direction(BOARD_COPRO_PIN_EN, GPIO_MODE_INPUT);
    } else {
        gpio_set_level(BOARD_COPRO_PIN_EN, 0);   /* level first, then drive: no high glitch */
        const gpio_config_t c = { .pin_bit_mask = 1ULL << BOARD_COPRO_PIN_EN, .mode = GPIO_MODE_OUTPUT };
        gpio_config(&c);
    }
    ESP_LOGI(TAG, "co-processor %s (GPIO%d)", run ? "released" : "held in reset", BOARD_COPRO_PIN_EN);
#else
    (void)run;
#endif
}
