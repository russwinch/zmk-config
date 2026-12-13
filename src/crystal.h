/* The 32 MHz crystal: stopped at start-up if the bootloader left it running,
 * and watched for being held on for good. src/crystal.c. */
#pragma once

#include <stdbool.h>

// The crystal was found running as the firmware started, left on by the
// bootloader, and stopped (CONFIG_CRYSTAL_OFF_AT_START).
extern bool crystal_left_on_at_start;

// The crystal is held on for good: clock control's driver stuck "starting"
// (CONFIG_CRYSTAL_WATCH).
bool crystal_stuck(void);
