/* Rest voltage (mV) -> state of charge (%) for a single LiPo cell.
 * Generic table; replace it with the one tools/batt-curve.mjs generates from a discharge log
 * of YOUR cell (much better on the flat middle part of the curve). Must be sorted descending. */
#pragma once
static const struct { int mv; int soc; } k_batt_curve[] = {
    {4200, 100}, {4150, 95}, {4110, 90}, {4080, 85}, {4020, 80}, {3980, 75}, {3950, 70},
    {3910, 65},  {3870, 60}, {3850, 55}, {3840, 50}, {3820, 45}, {3800, 40}, {3790, 35},
    {3770, 30},  {3750, 25}, {3730, 20}, {3710, 15}, {3690, 10}, {3610, 5},  {3270, 0},
};
