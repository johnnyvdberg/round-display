/* flash_safe.h — run code that reads or writes flash from any task, whatever its stack.
 *
 * Every flash access (NVS reads included, not only writes) turns the flash and PSRAM cache off
 * while it runs. A task whose stack is in PSRAM can't run then: ESP-IDF asserts and the knob
 * restarts. Some tasks have their stack in PSRAM to save internal RAM: the setup page's web
 * server and DNS (netcfg.c) and the radar's fetch task (radar/radar_net.c).
 *
 * So the functions that touch flash (settings_put, the Wi-Fi network and the trusted proxies in
 * NVS, ...) call flash_safe_run() themselves rather than relying on their callers: on a task
 * with an internal stack it calls fn straight away; on any other it hands fn to a short-lived
 * helper task with an internal stack and waits for it. A new caller can't get it wrong.
 *
 * Rules for fn: hold no lock across the call that fn takes (the caller waits for fn, so that
 * would never end), and don't keep pointers into the caller's stack after fn returns.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

/* true: fn ran (on this task or the helper). false: no internal RAM for the helper even after
 * waiting about half a second, so fn did not run; the caller reports the failure. */
bool flash_safe_run(void (*fn)(void *arg), void *arg);

/* the calling task's stack is in internal RAM: flash access is allowed here */
bool flash_safe_here(void);

typedef struct {
    unsigned handed_off;     /* calls that ran on the helper task */
    unsigned failed;         /* calls that could not run (no RAM for the helper) */
    unsigned min_free;       /* least stack left on the helper, in bytes (0: never ran) */
} flash_safe_stats_t;
flash_safe_stats_t flash_safe_stats(void);
