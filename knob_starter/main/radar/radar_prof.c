/* radar_prof.c — see radar_prof.h */
#include "radar_prof.h"
#include <stdatomic.h>
#include <stdio.h>
#if defined(ESP_PLATFORM) || defined(__wasm__)     /* the web preview has its own */
#include "esp_timer.h"
#else
#include <time.h>
#endif

volatile bool rp_on = true;

static const char *const NAME[RP_N] = {
    [RP_KNOB] = "zoom", [RP_LOCK] = "zoom lock", [RP_BG_NOW] = "bg now", [RP_BG_TASK] = "bg task",
    [RP_BASE] = " base copy", [RP_WATER] = " water", [RP_WX] = " rain", [RP_OVERLAY] = " overlay", [RP_DECLUTTER] = "labels",
    [RP_TICK] = "tick", [RP_FG] = "fg draw", [RP_SPRITE] = "symbol", [RP_FINE] = "fine sprite", [RP_BLIT] = "symbol blit",
    [RP_POLL] = "poll", [RP_WX_HTTP] = "rain http", [RP_WX_PNG] = "rain png",
};

static struct {
    _Atomic uint32_t n, total, max, last;
} s_sec[RP_N];
static _Atomic uint32_t s_since;                      /* rp_now() at the last reset */

uint32_t rp_now(void)
{
#if defined(ESP_PLATFORM) || defined(__wasm__)
    return (uint32_t)esp_timer_get_time();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)((uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u);
#endif
}

void rp_add(int k, uint32_t us)
{
    if (k < 0 || k >= RP_N) return;
    atomic_fetch_add(&s_sec[k].n, 1);
    atomic_fetch_add(&s_sec[k].total, us);
    atomic_store(&s_sec[k].last, us);
    uint32_t m = atomic_load(&s_sec[k].max);
    while (us > m && !atomic_compare_exchange_weak(&s_sec[k].max, &m, us)) {}
}

void rp_reset(void)
{
    for (int k = 0; k < RP_N; k++) {
        atomic_store(&s_sec[k].n, 0);
        atomic_store(&s_sec[k].total, 0);
        atomic_store(&s_sec[k].max, 0);
        atomic_store(&s_sec[k].last, 0);
    }
    atomic_store(&s_since, rp_now());
}

uint32_t rp_count(int k) { return k >= 0 && k < RP_N ? atomic_load(&s_sec[k].n) : 0; }
uint32_t rp_total_us(int k) { return k >= 0 && k < RP_N ? atomic_load(&s_sec[k].total) : 0; }

static size_t put(char *buf, size_t n, size_t k, int w)
{
    if (w < 0) return k;
    return k + (size_t)w < n ? k + (size_t)w : (n ? n - 1 : 0);
}

size_t rp_text(char *buf, size_t n, bool reset)
{
    if (!n) return 0;
    buf[0] = 0;
    uint32_t window = rp_now() - atomic_load(&s_since);
    size_t k = put(buf, n, 0, snprintf(buf, n, "radar prof%s, %.1f s:\n%-12s %7s %9s %9s %9s %6s\n", rp_on ? "" : " (off)",
                                       window / 1e6, "section", "runs", "avg ms", "max ms", "last ms", "% time"));
    for (int s = 0; s < RP_N; s++) {
        uint32_t c = atomic_load(&s_sec[s].n);
        if (!c) continue;
        uint32_t tot = atomic_load(&s_sec[s].total);
        k = put(buf, n, k, snprintf(buf + k, n - k, "%-12s %7lu %9.2f %9.2f %9.2f %5.1f%%\n", NAME[s], (unsigned long)c,
                                    tot / 1e3 / c, atomic_load(&s_sec[s].max) / 1e3, atomic_load(&s_sec[s].last) / 1e3,
                                    window ? 100.0 * tot / window : 0));
    }
    if (reset) rp_reset();
    return k;
}

size_t rp_line(char *buf, size_t n, bool reset)
{
    if (!n) return 0;
    buf[0] = 0;
    size_t k = 0;
    for (int s = 0; s < RP_N; s++) {
        uint32_t c = atomic_load(&s_sec[s].n);
        if (!c) continue;
        k = put(buf, n, k, snprintf(buf + k, n - k, "%s%s %lu %.1f/%.1f", k ? "  " : "", NAME[s] + (NAME[s][0] == ' '), (unsigned long)c,
                                    atomic_load(&s_sec[s].total) / 1e3 / c, atomic_load(&s_sec[s].max) / 1e3));
    }
    if (!k) k = put(buf, n, 0, snprintf(buf, n, "(nothing ran)"));
    if (reset) rp_reset();
    return k;
}
