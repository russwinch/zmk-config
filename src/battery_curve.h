/* A typical lithium polymer cell resting: the share of its charge left at a
 * voltage. For working out a half's draw from its battery's voltage, on the
 * dongle (src/dongle_half_drain.c) and on the half itself (its power probe,
 * src/half_power_probe.c). */
#pragma once

#include <stddef.h>
#include <stdint.h>

static const struct {
    uint16_t mv;
    uint8_t percent;
} battery_curve[] = {
    {4200, 100}, {4150, 95}, {4110, 90}, {4080, 85}, {4020, 80}, {3980, 75}, {3950, 70},
    {3910, 65},  {3870, 60}, {3850, 55}, {3840, 50}, {3820, 45}, {3800, 40}, {3790, 35},
    {3770, 30},  {3750, 25}, {3730, 20}, {3710, 15}, {3690, 10}, {3610, 5},  {3270, 0},
};

// The percent of its charge left at `tenths` of a millivolt (above the
// first point full, below the last empty).
static inline double battery_curve_percent(uint32_t tenths) {
    const double mv = tenths / 10.0;
    if (mv >= battery_curve[0].mv) {
        return 100;
    }
    for (size_t i = 1; i < sizeof(battery_curve) / sizeof(battery_curve[0]); i++) {
        if (mv >= battery_curve[i].mv) {
            const double span = battery_curve[i - 1].mv - battery_curve[i].mv;
            return battery_curve[i].percent +
                   (battery_curve[i - 1].percent - battery_curve[i].percent) * (mv - battery_curve[i].mv) / span;
        }
    }
    return 0;
}
