/*
 * knob_starter — base firmware for the Waveshare ESP32-S3-Knob-Touch-LCD-1.8.
 *
 *   knob   ->  queue  ->  app task (app.c)  ->  haptic tick + dial + "set" to Home Assistant
 *   touch  ->  LVGL   ->  home (a room) / dial (a device), radial menu on a long press
 *   Home Assistant  <->  ESPHome Bluetooth proxy  <->  link.c (BLE)  <->  app.c
 *   Wi-Fi only while the setup screen is open (netcfg.c, QR codes)
 *   Radar (radar/radar.h): a mode of its own, booted into from the menu: no Bluetooth then
 *   Update (ota.h): a mode of its own too, from Settings: firmware from the GitHub releases
 *
 * The classic ESP32 co-processor is left alone (its Bluetooth speaker / BLE remote firmware
 * keeps running, the UART link pins 39/40 are reserved) unless BOARD_COPRO_EN_DRIVE holds it
 * in reset. Power: power.h (CPU clock, light sleep while the screen is off, wake sources).
 */
#include <stdio.h>
#include <inttypes.h>
#include "esp_random.h"
#include "esp_system.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "board_config.h"
#include "display.h"
#include "touch.h"
#include "haptic.h"
#include "targets.h"
#include "knob.h"
#include "ui.h"
#include "audio.h"
#include "battery.h"
#include "sdcard.h"
#include "usbdisk.h"
#include "profile.h"
#include "app.h"
#include "esp_app_desc.h"
#include "link.h"
#include "netcfg.h"
#include "settings.h"
#include "palette.h"
#include "power.h"
#include "console.h"
#include "radar/radar.h"
#include "ota.h"
#include "nvs_flash.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "lvgl.h"

static const char *TAG = "app";

/* The app task's stack: the app's own work, and LVGL's for every screen it changes (labels,
 * layouts). Its free stack goes in the log whenever it reaches a new low under APP_STACK_WARN,
 * so a stack that ran out shows in the log before the crash. */
#define APP_STACK_BYTES 6144
#define APP_STACK_WARN  1536
#define APP_STACK_EVERY_US 5000000
static TaskHandle_t s_app_task;

static unsigned app_stack_left(void)
{
    return s_app_task ? (unsigned)uxTaskGetStackHighWaterMark(s_app_task) : 0;
}

static void app_stack_check(void)
{
    static int64_t last_us;
    static unsigned low = APP_STACK_WARN;
    int64_t now = esp_timer_get_time();
    if (now - last_us < APP_STACK_EVERY_US) return;    /* the check walks the free stack */
    last_us = now;
    unsigned left = app_stack_left();
    if (left >= low) return;
    low = left;
    ESP_LOGW(TAG, "app stack: %u of %u bytes never used", left, APP_STACK_BYTES);
}

static bool s_radar;                       /* booted into the radar: no link, no ui.c screens */
static ota_boot_t s_ota;                   /* booted into update mode: no link, only its screen */
#define S_MODE_OTHER (s_radar || s_ota)    /* not the knob's normal mode */

/* ------------------------------------------------- app.c platform hooks ---- */
uint32_t plat_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
bool plat_lock(void) { return display_lock(50); }
void plat_unlock(void) { display_unlock(); }

void plat_poke(void) { knob_post(KNOB_SRC_POKE); }
void plat_home(double lat, double lon) { settings_ha_home(lat, lon); }
void plat_radar(void) { radar_request(); }
static volatile bool s_ha_wake;            /* Home Assistant wants the screen on */
void plat_wake_screen(void) { s_ha_wake = true; knob_post(KNOB_SRC_POKE); }
void plat_update(void) { ota_request(true); }   /* restarts */
int plat_battery(bool *ext, bool *charging)
{
    battery_t b = battery_get();
    *ext = b.ext;
    *charging = b.charging;
    return b.valid ? b.soc : -1;
}
const char *plat_version(void) { return esp_app_get_description()->version; }
/* A random token per boot and why the chip started: Home Assistant tells a reconnect (the same
 * token) from a restart (a new one), and a planned restart from a crash. */
const char *plat_boot(void)
{
    static char s[32];
    if (s[0]) return s;
    const char *why;
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON:   why = "power"; break;
    case ESP_RST_SW:        why = "restart"; break;      /* esp_restart(): an update, a setting */
    case ESP_RST_DEEPSLEEP: why = "deepsleep"; break;
    case ESP_RST_PANIC:     why = "crash"; break;
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:       why = "watchdog"; break;
    case ESP_RST_BROWNOUT:  why = "brownout"; break;
    case ESP_RST_EXT:       why = "reset"; break;
    case ESP_RST_USB:       why = "usb"; break;
    default:                why = "other"; break;
    }
    snprintf(s, sizeof s, "%08" PRIx32 " %s", esp_random(), why);
    return s;
}
bool plat_list_save(const char *buf, size_t n) { return settings_list_save(buf, n); }
size_t plat_list_load(char *buf, size_t cap) { return settings_list_load(buf, cap); }

void plat_haptic(plat_haptic_t h)
{
    switch (h) {
    case PLAT_TICK:        haptic_play(HAPTIC_SHARP_TICK); break;
    case PLAT_TICK_MED:    haptic_play(HAPTIC_SHARP_TICK_80); break;
    case PLAT_TICK_FAST:   haptic_play(HAPTIC_SHARP_TICK_60); break;
    case PLAT_NAV:         haptic_play(HAPTIC_SHARP_TICK_60); break;
    case PLAT_MARK:        haptic_play(HAPTIC_SHARP_CLICK); break;
    case PLAT_LIMIT_AGAIN: haptic_play(HAPTIC_SOFT_BUMP_60); break;
    case PLAT_SELECT:      haptic_play(HAPTIC_SOFT_BUMP); break;
    case PLAT_ACTION:      haptic_play(HAPTIC_STRONG_CLICK); break;
    case PLAT_MENU:        haptic_play(HAPTIC_STRONG_CLICK_60); break;
    case PLAT_ALERT:       haptic_play(HAPTIC_BUZZ); break;
    case PLAT_LIMIT:
        haptic_play(HAPTIC_SHORT_DOUBLE);
        audio_beep(440, 60, 20);               /* no-op unless BOARD_REV_S3_I2S */
        break;
    }
}

/* ------------------------------------------------------ ui.c callbacks ---- */
/* These run in the LVGL task with the display lock held. */
static bool toggle_haptics(void)
{
    settings_t s = settings_get();
    s.haptics = !s.haptics;
    settings_put(&s);                          /* applied by the app task (apply_settings) */
    haptic_set_enabled(s.haptics);
    if (s.haptics) haptic_play(HAPTIC_SOFT_BUMP);
    return s.haptics;
}

static bool haptics_on(void) { return haptic_enabled(); }

static bool toggle_rooms(void)
{
    settings_t s = settings_get();
    s.rooms = !s.rooms;
    settings_put(&s);
    targets_show_rooms(s.rooms);               /* the home screen's titles, next time they're drawn */
    return s.rooms;
}

static bool rooms_on(void) { return targets_rooms_shown(); }

static bool toggle_wake_home(void)
{
    settings_t s = settings_get();
    s.wake_home = !s.wake_home;
    settings_put(&s);
    app_set_wake_home(s.wake_home);
    return s.wake_home;
}

static bool wake_home_on(void) { return settings_get().wake_home; }

/* Debug > Demo mode: kept, so the knob starts in it too */
static bool toggle_demo(void)
{
    settings_t s = settings_get();
    s.demo = !s.demo;
    settings_put(&s);
    app_set_demo(s.demo);
    return s.demo;
}

static bool demo_on(void) { return app_demo(); }

static void update_request(void) { ota_request(false); }   /* restarts */

#if BOARD_CONSOLE
static bool touch_log(bool toggle) { return console_touchlog(toggle ? !console_touchlog(-1) : -1); }
#endif

static uint8_t brightness_duty(int pct) { return (uint8_t)((pct * 255 + 50) / 100); }

/* Display screen: the knob moves brightness or rotation by delta (0 = read). Applied here at
 * once, saved for the next boot. */
static int brightness(int delta)
{
    settings_t s = settings_get();
    if (!delta) return s.brightness;
    int v = s.brightness + delta * BRIGHTNESS_STEP;
    if (v < BRIGHTNESS_MIN) v = BRIGHTNESS_MIN;
    if (v > 100) v = 100;
    if (v != s.brightness) {
        s.brightness = (uint8_t)v;
        settings_put(&s);
        display_set_level(brightness_duty(v));
    }
    return v;
}

static int rotation(int delta)
{
    settings_t s = settings_get();
    if (!delta) return s.rotation;
    s.rotation = (uint8_t)((s.rotation + delta) & 3);
    settings_put(&s);
    display_set_rotation(s.rotation);
    return s.rotation;
}

/* Display > Colours: every screen takes its colours when it is built, so a new palette
 * restarts the knob (back on home, like the radar's Exit) */
static int palette(int set)
{
    settings_t s = settings_get();
    if (set < 0) return s.palette;
    s.palette = (uint8_t)set;
    settings_put(&s);
    ESP_LOGI(TAG, "palette %s: restarting", palette_all[set % PALETTES].name);
    esp_restart();
    return set;
}

/* Settings > Knob feel: the values are in use as they are turned (feel_set); Done saves them */
static void feel_save(void)
{
    settings_t s = settings_get();
    bool changed = false;
    for (int i = 0; i < FEEL_N; i++) {
        changed |= s.feel[i] != feel_get(i);
        s.feel[i] = feel_get(i);
    }
    if (changed) settings_put(&s);
}

static void welcome_done(void)
{
    settings_t s = settings_get();
    if (!s.onboarded) { s.onboarded = true; settings_put(&s); }
}

static const ui_cb_t s_ui_cb = {
    .on_tap = app_on_tap,
    .on_back = app_on_back,
    .on_ring = app_on_ring,
    .on_wish = app_on_wish,
    .on_swipe = app_on_swipe,
    .on_menu = app_on_menu,
    .on_menu_hover = app_on_menu_hover,
    .on_menu_pick = app_on_menu_pick,
    .toggle_haptics = toggle_haptics,
    .haptics_on = haptics_on,
    .toggle_rooms = toggle_rooms,
    .rooms_on = rooms_on,
    .toggle_wake_home = toggle_wake_home,
    .wake_home_on = wake_home_on,
    .toggle_demo = toggle_demo,
    .demo_on = demo_on,
    .brightness = brightness,
    .rotation = rotation,
    .palette = palette,
    .feel_save = feel_save,
    .on_welcome_done = welcome_done,
    .on_update = update_request,
#if BOARD_CONSOLE
    .touch_log = touch_log,
#endif
};

/* Settings changed on the setup page (or here): apply them in the app task. */
static void apply_settings(void)
{
    uint32_t c = settings_take_changes();
    if (!c) return;
    settings_t s = settings_get();
    if (c & SET_CHG_HAPTICS) haptic_set_enabled(s.haptics);
    if (c & SET_CHG_FEEL) feel_set_all(s.feel);  /* no-op when Knob feel already did it */
    if ((c & SET_CHG_NAME) && !S_MODE_OTHER) link_set_name(s.name);
    if (c & SET_CHG_DISPLAY) {                 /* no-ops when the Display screen already did it */
        display_set_level(brightness_duty(s.brightness));
        display_set_rotation(s.rotation);
    }
    if ((c & SET_REQ_FORGET) && !S_MODE_OTHER) link_forget();
    if (c & SET_REQ_REBOOT) {
        ESP_LOGI(TAG, "restart requested from the setup page");
        vTaskDelay(pdMS_TO_TICKS(300));        /* let the HTTP answer go out */
        esp_restart();
    }
}

#if BOARD_SHOW_FPS
/* Once per second: refresh cycles/s, what a frame cost (display_times: average and worst,
 * V-blank waits left out), how much of the second LVGL was working, how much of the screen was
 * sent, TE sync state. Capped by drawing: load near 100%, frame time near 1000/fps. */
static void update_fps(void)
{
    static uint32_t last_f, last_p, last_fus, last_bus;
    static int64_t last_t;
    int64_t now = esp_timer_get_time();
    if (now - last_t < 1000000) return;
    uint32_t f, p, fus, bus;
    bool te;
    display_stats(&f, &p, &te);
    display_times(&fus, &bus, NULL);
    uint32_t max_us = display_frame_max_take();
    float secs = (now - last_t) / 1e6f;
    uint32_t frames = f - last_f;
    unsigned fps = (unsigned)(frames / secs + 0.5f);
    unsigned screens = (unsigned)((p - last_p) * 100.0f / (BOARD_LCD_H_RES * BOARD_LCD_V_RES) / secs + 0.5f);
    unsigned avg10 = frames ? (unsigned)(((fus - last_fus) / frames + 50) / 100) : 0;   /* 0.1 ms */
    unsigned load = (unsigned)((bus - last_bus) / (secs * 1e4f) + 0.5f);              /* % */
    last_f = f; last_p = p; last_fus = fus; last_bus = bus; last_t = now;
    /* Debug > FPS counter or the stress test; in the radar, its own Settings > FPS */
    if (s_ota || (s_radar ? !radar_fps_wanted() : !ui_fps_wanted())) return;
    char txt[112];
    snprintf(txt, sizeof txt, "%u fps  %u.%u ms  max %u\nload %u%%  %u%% scr/s%s", fps, avg10 / 10,
             avg10 % 10, (unsigned)((max_us + 500) / 1000), load, screens, te ? "  TE" : "");
    if (s_radar) {
        size_t len = strlen(txt);
        radar_perf_text(txt + len, sizeof txt - len);
    }
    if (display_lock(20)) {
        if (s_radar) radar_fps(txt);              /* every line: its label has the room */
        else {                                    /* the first line: the next screen starts below */
            char line[40];
            snprintf(line, sizeof line, "%.*s", (int)strcspn(txt, "\n"), txt);
            ui_set_fps(line);
        }
        display_unlock();
    }
    /* internal RAM headroom, for sizing BOARD_LCD_BUF_LINES */
    for (char *nl = strchr(txt, '\n'); nl; nl = strchr(nl, '\n')) *nl = ' ';
    ESP_LOGI(TAG, "%s  int free/min %u/%u  lvgl stack left %u  app stack left %u", txt,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL), display_stack_left(),
             app_stack_left());
}
#endif

static int64_t s_asleep_since_us;          /* when the display went to sleep, 0 = awake */

/* Screen off: panel + backlight, slow BLE intervals, haptics off, then light sleep allowed. */
static void sleep_display(void)
{
    display_sleep();
    s_asleep_since_us = esp_timer_get_time();
    if (s_radar) radar_sleep();                /* its Wi-Fi off: nothing is fetched while dark */
    else if (!s_ota) { app_sleep(); link_set_awake(false); }
    haptic_power(false);
    power_screen_off();
}

static void wake_display(void)
{
    power_screen_on();
    haptic_power(true);
    if (s_radar) radar_wake();                 /* the scope as it was; it polls again */
    else if (!s_ota) app_wake();               /* the screen it showed, drawn again */
    display_wake();                            /* before the panel comes back on */
    if (!S_MODE_OTHER) link_set_awake(true);
    s_asleep_since_us = 0;
}

#if BOARD_CONSOLE
/* The console runs in its own task; the screen's power belongs to the app task, so it asks
 * that task, the way a knob turn or a touch does. */
static volatile bool s_console_wake, s_console_sleep;
static void console_wake(void)  { s_console_wake = true; knob_post(KNOB_SRC_POKE); vTaskDelay(pdMS_TO_TICKS(400)); }
static void console_sleep(void) { s_console_sleep = true; knob_post(KNOB_SRC_POKE); vTaskDelay(pdMS_TO_TICKS(200)); }
#endif

/* Battery icon + percentage, low / critical handling. Called every loop. */
static void update_battery(void)
{
    int64_t asleep_since_us = s_asleep_since_us;
    static int64_t last_ui_us;
    static bool warned_low;
    int64_t now = esp_timer_get_time();
    uint32_t asleep_ms = asleep_since_us ? (uint32_t)((now - asleep_since_us) / 1000) : 0;
    battery_update(asleep_ms);
    battery_t b = battery_get();
    if (!b.valid) return;

    if (b.low && !warned_low) {
        warned_low = true;
        haptic_play(HAPTIC_DOUBLE_CLICK);
        if (!S_MODE_OTHER && display_lock(20)) { ui_set_status("battery low"); display_unlock(); }
    }
    if (!b.low) warned_low = false;
    if (b.critical && !display_is_asleep()) {
        ESP_LOGW(TAG, "battery critical (%d mV at rest): screen off", b.mv_rest);
        sleep_display();
    }

    if (S_MODE_OTHER || display_is_asleep() || now - last_ui_us < 5000000) return;
    last_ui_us = now;
    if (display_lock(20)) { ui_set_battery(b.soc, b.ext, b.charging); display_unlock(); }
}

static void app_task(void *arg)
{
    QueueHandle_t q = knob_queue();
    int64_t last_knob_us = esp_timer_get_time();
    int64_t ignore_turns_until_us = 0;
    if (!S_MODE_OTHER) {
        app_init();
        if (radar_came_back()) app_home_radar();   /* the radar's Exit: back on its cover */
    }
    for (;;) {
        knob_event_t ev;
        /* Awake: 10 ms while something moves on screen or waits to be sent, so it is smooth;
         * else 100 ms. Asleep: the queue wakes us (knob/touch edge, a line from HA, the link
         * going up or down), so only an occasional look at the battery is needed; while
         * something waits to go to HA (paced, or the link was busy), 100 ms. Without the touch
         * INT, touch is polled every 100 ms as before. */
        bool asleep = display_is_asleep();
        uint32_t wait_ms = !asleep ? (!S_MODE_OTHER && app_busy() ? 10 : 100)
                         : (!S_MODE_OTHER && app_sending()) || !power_touch_wake_armed() ? 100
                         : BOARD_SLEEP_POLL_MS;
        bool got = xQueueReceive(q, &ev, pdMS_TO_TICKS(wait_ms)) == pdTRUE;
        bool user = got && ev.src != KNOB_SRC_POKE;          /* a turn, or a wake edge */
        if (s_ha_wake) {                       /* a message from Home Assistant: in sight a while */
            s_ha_wake = false;
            if (display_is_asleep()) user = true;
            else last_knob_us = esp_timer_get_time();
        }
#if BOARD_CONSOLE
        if (s_console_wake) { s_console_wake = false; user |= display_is_asleep(); }
        if (s_console_sleep) {
            s_console_sleep = false;
            if (!display_is_asleep()) { sleep_display(); continue; }
        }
#endif
        usbdisk_service();                     /* USB drive mode switch-over, if requested */
        update_battery();
        profile_service();                     /* BOARD_PROFILE: CSV to the SD card */
        apply_settings();
        ota_health_service();                  /* a new version that keeps running is kept */
        if (!S_MODE_OTHER) app_tick();         /* Home Assistant traffic, also while asleep */
        app_stack_check();

        if (display_is_asleep()) {
            /* Long idle: deep sleep (setting deep_h), not on USB, nothing being sent. */
            uint8_t deep_h = settings_get().deep_h;
            if (deep_h && !battery_get().usb && !usbdisk_active() && s_asleep_since_us &&
                esp_timer_get_time() - s_asleep_since_us > deep_h * 3600LL * 1000000LL) {
                power_deep_sleep();
                s_asleep_since_us = esp_timer_get_time();   /* not possible: try again later */
            }
            uint16_t x, y;
            bool touched = !power_touch_wake_armed() && touch_read(&x, &y);
            if ((user || touched) && !battery_get().critical) {
                /* The first detent or touch only wakes the screen; it doesn't change the value.
                 * A detent half way through when the knob sampling restarts still completes:
                 * turns in the next 250 ms are dropped as part of the same movement. */
                wake_display();
                haptic_play(HAPTIC_SHARP_TICK_60);   /* light: waking isn't an action */
                last_knob_us = esp_timer_get_time();
                ignore_turns_until_us = last_knob_us + 250000;
                xQueueReset(q);
            } else if (user) {
                power_rearm();                 /* woken, but staying off: wait for the next edge */
            }
            continue;
        }
        if (got && ev.src == KNOB_SRC_TURN && esp_timer_get_time() >= ignore_turns_until_us) {
            last_knob_us = esp_timer_get_time();
            if (s_radar) plat_haptic(radar_knob(ev.delta) ? PLAT_TICK : PLAT_LIMIT);
            else if (!s_ota) app_knob(ev.delta, ev.dt_ms);   /* update mode: touch only */
        }
#if BOARD_SHOW_FPS
        update_fps();
#endif
        uint32_t touch_idle_ms = 0;
        bool keep_on = usbdisk_active();       /* the USB screen tells you when to eject */
        if (display_lock(20)) {
            touch_idle_ms = lv_display_get_inactive_time(lv_display_get_default());
            keep_on |= ui_stress_running();
            display_unlock();
        }
        net_info_t ni;
        netcfg_get(&ni);
        keep_on |= ni.state != NET_OFF;        /* the setup QR code stays up */
        keep_on |= s_ota != OTA_BOOT_NONE;     /* the update's progress stays in sight */
        uint32_t knob_idle_ms = (uint32_t)((esp_timer_get_time() - last_knob_us) / 1000);
        uint32_t idle = knob_idle_ms < touch_idle_ms ? knob_idle_ms : touch_idle_ms;
        if (keep_on) idle = 0;

        uint32_t sleep_s = settings_get().sleep_s;
#if BOARD_DIM_AFTER_S
        /* Dim step before the screen goes off (only if that is later than the dim). */
        bool dim = idle > BOARD_DIM_AFTER_S * 1000u && (sleep_s == 0 || sleep_s > BOARD_DIM_AFTER_S);
        display_dim(dim, BOARD_BACKLIGHT_DIM_DUTY);  /* never brighter than the user's level */
#endif
        if (sleep_s && idle > sleep_s * 1000u) sleep_display();
    }
}

static void sd_task(void *arg)
{
    sdcard_mount();
    vTaskDelete(NULL);
}

void app_main(void)
{
    s_radar = radar_boot_requested();          /* before anything: once, so a crash comes back */
    s_ota = ota_boot_requested();
    if (s_radar && s_ota) s_ota = OTA_BOOT_NONE;   /* both: can't be; the radar asked last */
    power_init();                              /* PM locks first: drivers below may take them */
#if BOARD_CONSOLE
    /* First, while there is RAM: before the display, Bluetooth and the welcome screen's Wi-Fi. */
    static const console_hooks_t hooks = { .wake = console_wake, .sleep = console_sleep,
                                            .app_stack_left = app_stack_left };
    esp_err_t ce = console_start(&hooks);
    if (ce != ESP_OK) ESP_LOGW(TAG, "serial console did not start: %s", esp_err_to_name(ce));
#endif

    /* CST816 NACKs while asleep; the I2C driver would log every polled read. */
    esp_log_level_set("i2c.master", ESP_LOG_NONE);

    i2c_master_bus_handle_t bus;
    const i2c_master_bus_config_t bc = {
        .i2c_port = BOARD_I2C_PORT,
        .sda_io_num = BOARD_I2C_PIN_SDA,
        .scl_io_num = BOARD_I2C_PIN_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bc, &bus));

    if (haptic_init(bus) != ESP_OK) {
        ESP_LOGW(TAG, "running without haptics (run rev_probe to see why)");
    }
    touch_init(bus);
    /* NVS holds the learned battery model; the SD card holds the discharge logs. */
    esp_err_t nv = nvs_flash_init();
    if (nv == ESP_ERR_NVS_NO_FREE_PAGES || nv == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    if (battery_init() != ESP_OK) ESP_LOGW(TAG, "battery ADC init failed");
    if (BOARD_HAS_S3_AUDIO && audio_init() != ESP_OK) ESP_LOGW(TAG, "audio init failed");
    ESP_ERROR_CHECK(display_start());
    ESP_ERROR_CHECK(knob_start());

    settings_load();
    settings_t set = settings_get();
    haptic_set_enabled(set.haptics);
    targets_show_rooms(set.rooms);
    app_set_wake_home(set.wake_home);
    app_set_demo(set.demo);                    /* before app_init: how the knob starts */
    feel_set_all(set.feel);
    display_set_rotation(set.rotation);        /* before the first frame: the backlight is still off */
    palette_set(set.palette);                  /* before any screen is built */
    if (!s_ota) ota_health_start();            /* a new version on trial: it has 30 s to prove itself */
    if (!s_ota) ota_selfcheck_start(!s_radar); /* the image, read back in the background */
    if (s_ota) {
        ESP_LOGI(TAG, "update mode");
        ota_start(s_ota == OTA_BOOT_INSTALL);
    } else if (s_radar) {
        ESP_LOGI(TAG, "radar mode");
        radar_loading();                       /* the map's picture, lit as soon as it is drawn ... */
        display_show(brightness_duty(set.brightness));
        radar_start();                         /* ... while the map and the scope are built behind it */
    } else if (link_start(set.name) != ESP_OK) {
        ESP_LOGW(TAG, "Bluetooth did not start");
    }

    if (!S_MODE_OTHER && display_lock(-1)) {
        ui_create(&s_ui_cb);
        if (!haptic_ready()) ui_set_status("no haptic driver");
        if (!set.onboarded) ui_open_network(true);   /* first boot: Wi-Fi setup QR code */
        display_unlock();
    }
    display_show(brightness_duty(set.brightness));   /* no power-up noise flash */
    xTaskCreate(app_task, "app", APP_STACK_BYTES, NULL, 4, &s_app_task);
    /* optional (learning is off without a card), and slow without one: after the first screen */
    xTaskCreate(sd_task, "sd", 4096, NULL, 2, NULL);
}
