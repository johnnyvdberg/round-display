/*
 * targets.h — the devices the knob controls, as Home Assistant describes them.
 *
 * Home Assistant (homeassistant/knob_blueprint.yaml) sends one text line per BLE write
 * (link.h). Values have at most one decimal and are kept as tenths here (215 = 21.5):
 *
 *   L <count>                                   a new list of <count> devices follows
 *   D <slot> <min> <max> <step> <unit> <name>   describes one device ("-" = no unit)
 *   S <slot> <value>                            its current value ("-" = unavailable)
 *
 *   D 0 0 100 1 % Living room
 *   D 1 7 30 0.5 °C Hallway
 *   S 1 21.5
 *
 * The knob answers with "sync" (send me everything) and "set <slot> <value>" (link.h).
 * Until the first list arrives there is one local "Demo" device (0..100 %).
 * Only app.c changes it, from the app task, holding the display lock (the picker shows names).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>

#define TARGETS_MAX      16
#define TARGET_NAME_MAX  24      /* bytes of UTF-8 */
#define TARGET_STEPS_MAX 1000    /* a finer range gets a coarser step */

typedef struct {
    char name[TARGET_NAME_MAX + 1];
    char unit[8];
    int  min, max, step;         /* tenths */
    int  actual;                 /* step index 0..target_steps(), -1 = unknown or unavailable */
} target_t;

typedef enum { TGT_NONE, TGT_LIST, TGT_DEF, TGT_STATE } tgt_change_t;

void         targets_demo(void);
bool         targets_from_ha(void);     /* false while the demo device is shown */
int          targets_count(void);
target_t    *targets_get(int slot);     /* NULL if out of range */

/* Apply one line from Home Assistant. Returns what changed; *slot is the device it was about. */
tgt_change_t targets_apply(const char *line, int *slot);

int  target_steps(const target_t *t);                 /* highest step index */
int  target_value(const target_t *t, int index);      /* tenths */
int  target_index(const target_t *t, int tenths);     /* nearest step, clamped */
/* "42%", "21.5°C": decimals only when the step has them. with_unit = false for the protocol. */
void target_format(const target_t *t, int index, bool with_unit, char *buf, size_t n);
