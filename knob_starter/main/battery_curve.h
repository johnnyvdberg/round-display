/* Rest voltage (mV) -> state of charge (%) for a single LiPo cell.
 * Generic starting point only: batlearn.c replaces it with a curve learned from this knob's
 * own discharges (stored in NVS). Must be sorted descending. */
#pragma once
static const struct { int mv; int soc; } k_batt_curve[] = {
    {4200, 100}, {4150, 95}, {4110, 90}, {4080, 85}, {4020, 80}, {3980, 75}, {3950, 70},
    {3910, 65},  {3870, 60}, {3850, 55}, {3840, 50}, {3820, 45}, {3800, 40}, {3790, 35},
    {3770, 30},  {3750, 25}, {3730, 20}, {3710, 15}, {3690, 10}, {3610, 5},  {3270, 0},
};

/* Generic curve: mV at a given state of charge (linear between table points). */
static inline int k_batt_curve_mv_at(int soc)
{
    const int n = sizeof k_batt_curve / sizeof k_batt_curve[0];
    if (soc >= k_batt_curve[0].soc) return k_batt_curve[0].mv;
    for (int i = 1; i < n; i++) {
        if (soc >= k_batt_curve[i].soc) {
            int ds = k_batt_curve[i - 1].soc - k_batt_curve[i].soc;
            int dv = k_batt_curve[i - 1].mv - k_batt_curve[i].mv;
            return k_batt_curve[i].mv + (soc - k_batt_curve[i].soc) * dv / ds;
        }
    }
    return k_batt_curve[n - 1].mv;
}
