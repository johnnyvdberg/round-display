#include "flash_safe.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_cpu.h"
#include "esp_memory_utils.h"
#include "esp_log.h"

static const char *TAG = "flash_safe";

/* NVS work (settings, a blob of trusted proxies) needs about 2 KB of stack; the event loop
 * task already does it on 2.3 KB. Twice that, and the console's `wifi selftest` reports what
 * was left. Only while it runs: the task ends with fn. */
#define HELPER_STACK   4096
#define TRIES          25          /* no RAM for the helper: try again every 20 ms, ~0.5 s */

typedef struct {
    void (*fn)(void *);
    void *arg;
    SemaphoreHandle_t done;
} job_t;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static flash_safe_stats_t s_stats;

/* the same test ESP-IDF asserts before turning the cache off (spi_flash/cache_utils.c) */
bool flash_safe_here(void)
{
    const void *sp = (const void *)esp_cpu_get_sp();
    return esp_ptr_in_dram(sp)
#if CONFIG_ESP_SYSTEM_ALLOW_RTC_FAST_MEM_AS_HEAP
           || esp_ptr_in_rtc_dram_fast(sp)
#endif
        ;
}

static void helper(void *p)
{
    job_t *j = p;                               /* on the caller's stack: it waits for us */
    j->fn(j->arg);
    unsigned left = (unsigned)uxTaskGetStackHighWaterMark(NULL);   /* bytes, in ESP-IDF */
    portENTER_CRITICAL(&s_lock);
    if (!s_stats.min_free || left < s_stats.min_free) s_stats.min_free = left;
    portEXIT_CRITICAL(&s_lock);
    xSemaphoreGive(j->done);                    /* j may be gone from here on */
    vTaskDelete(NULL);
}

bool flash_safe_run(void (*fn)(void *arg), void *arg)
{
    if (flash_safe_here()) {
        fn(arg);
        return true;
    }
    job_t j = { .fn = fn, .arg = arg, .done = NULL };
    for (int i = 0; i < TRIES; i++) {
        if (i) vTaskDelay(pdMS_TO_TICKS(20));
        if (!j.done) j.done = xSemaphoreCreateBinary();
        if (!j.done) continue;
        /* the caller's priority, so the work keeps its place; either core */
        if (xTaskCreate(helper, "flash_safe", HELPER_STACK, &j, uxTaskPriorityGet(NULL), NULL) != pdPASS) continue;
        xSemaphoreTake(j.done, portMAX_DELAY);  /* no time-out: the helper uses j until it gives */
        vSemaphoreDelete(j.done);
        portENTER_CRITICAL(&s_lock);
        s_stats.handed_off++;
        portEXIT_CRITICAL(&s_lock);
        return true;
    }
    if (j.done) vSemaphoreDelete(j.done);
    portENTER_CRITICAL(&s_lock);
    s_stats.failed++;
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGE(TAG, "no internal RAM for a %d-byte helper task: flash work not done", HELPER_STACK);
    return false;
}

flash_safe_stats_t flash_safe_stats(void)
{
    portENTER_CRITICAL(&s_lock);
    flash_safe_stats_t s = s_stats;
    portEXIT_CRITICAL(&s_lock);
    return s;
}
