#pragma once

#include <stdbool.h>

// The 32 MHz crystal was found running as the firmware started, left on by
// the bootloader, and stopped (CONFIG_CRYSTAL_OFF_AT_START).
extern bool crystal_left_on_at_start;
