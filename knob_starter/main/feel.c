#include "feel.h"

const feel_param_t feel_params[FEEL_N] = {
    [FEEL_ACC_FROM]     = { "acc_from",   "Speed-up from",  "/s",     "slower turns move one step a click",
                            3, 30, 1, ACCEL_SLOW, false },
    [FEEL_ACC_FULL]     = { "acc_full",   "Full speed at",  "/s",     "from this speed, the biggest steps",
                            10, 80, 2, ACCEL_FAST, false },
    [FEEL_ACC_SPAN]     = { "acc_span",   "Fast spin",      "clicks", "a fast spin this long crosses the range",
                            6, 60, 2, ACCEL_SPAN_DETENTS, true },
    [FEEL_ACC_PAUSE]    = { "acc_pause",  "Exact after",    "ms",     "a pause this long: one step a click again",
                            100, 600, 25, ACCEL_RESET_MS, false },
    [FEEL_SETTLE]       = { "settle",     "Send after",     "ms",     "a turn goes out once the knob rests",
                            100, 1500, 50, KNOB_SETTLE_MS, false },
    [FEEL_COVER_SETTLE] = { "cov_settle", "Curtains after", "ms",     "curtains wait for the knob to rest",
                            100, 2000, 50, COVER_SETTLE_MS, false },
};

static uint16_t s_feel[FEEL_N] = {
    ACCEL_SLOW, ACCEL_FAST, ACCEL_SPAN_DETENTS, ACCEL_RESET_MS, KNOB_SETTLE_MS, COVER_SETTLE_MS,
};

static bool valid(int id) { return id >= 0 && id < FEEL_N; }

uint16_t feel_get(int id) { return valid(id) ? s_feel[id] : 0; }

int feel_clamp(int id, int v)
{
    if (!valid(id)) return 0;
    const feel_param_t *p = &feel_params[id];
    if (p->can_off && v < p->min) return 0;
    return v < p->min ? p->min : v > p->max ? p->max : v;
}

void feel_set(int id, int v)
{
    if (valid(id)) s_feel[id] = (uint16_t)feel_clamp(id, v);
}

void feel_set_all(const uint16_t v[FEEL_N])
{
    for (int i = 0; i < FEEL_N; i++) feel_set(i, v[i]);
}

void feel_defaults(uint16_t v[FEEL_N])
{
    for (int i = 0; i < FEEL_N; i++) v[i] = feel_params[i].def;
}

int feel_step(int id, int v, int dir)
{
    if (!valid(id)) return 0;
    const feel_param_t *p = &feel_params[id];
    if (p->can_off && v == 0) return dir > 0 ? p->min : 0;
    if (p->can_off && dir < 0 && v <= p->min) return 0;
    return feel_clamp(id, v + (dir > 0 ? p->step : -(int)p->step));
}
