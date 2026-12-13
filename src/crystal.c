/*
 * Stops the 32 MHz crystal if the bootloader left it running.
 *
 * Started with USB power there (after flashing, say), the nice!nano's
 * bootloader hands over with the crystal running. Zephyr's clock driver
 * takes it to be off, and the first request for it, USB's at start-up,
 * starts a crystal that is already running: no "started" event comes, the
 * driver stays "starting" for good and never stops it. The crystal then
 * runs all the time (~0.25 mA, about as much as the rest of a half), until
 * the next start on battery. Found with the halves' power probe (builds
 * 561-567: HFX 99.99%, the driver "starting", no request held).
 *
 * So before the clock driver starts, a crystal found running is stopped,
 * and a "started" event left behind is cleared.
 */

#include <zephyr/init.h>
#include <nrfx.h>

#include "crystal_at_start.h"

bool crystal_left_on_at_start;

static int crystal_off_at_start(void) {
    if (!(NRF_CLOCK->HFCLKSTAT & CLOCK_HFCLKSTAT_STATE_Msk) && !(NRF_CLOCK->HFCLKRUN & CLOCK_HFCLKRUN_STATUS_Msk)) {
        return 0;
    }
    crystal_left_on_at_start = true;
    NRF_CLOCK->TASKS_HFCLKSTOP = 1;
    // Stopping takes a few microseconds; give up after about a millisecond.
    for (int i = 0; i < 64000 && (NRF_CLOCK->HFCLKSTAT & CLOCK_HFCLKSTAT_STATE_Msk); i++) {
    }
    NRF_CLOCK->EVENTS_HFCLKSTARTED = 0;
    return 0;
}

// Before Zephyr's clock driver (CONFIG_CLOCK_CONTROL_INIT_PRIORITY).
SYS_INIT(crystal_off_at_start, PRE_KERNEL_1, 0);
