/* The halves' power probe, as the dongle shows it (HALF_POWER_PROBE):
 * src/dongle_power_probe.c. */
#pragma once

#define DONGLE_POWER_PROBE_COLS 25 // 24 characters fit across the screen

// Up to `max` lines of text (at least 9 needed), how many there are.
int dongle_power_probe_text(char text[][DONGLE_POWER_PROBE_COLS], int max);
