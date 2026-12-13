/* A half's power probe, for its own screen (HALF_POWER_PROBE):
 * src/half_power_probe.c. */
#pragma once

#include <zephyr/sys/util.h>

#include "half_probe_draw.h"
#include "half_status.h" // HALF_IS_RIGHT

// What it has found so far (updated once a minute).
void half_power_probe_view(struct half_probe_view *out);
