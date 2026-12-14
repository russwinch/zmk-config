/*
 * The 32 MHz crystal, which costs ~0.25 mA while it runs: about as much again
 * as the rest of an idle half. The radio starts it for each connection event,
 * so normally it runs ~1% of the time.
 *
 * Left on at start-up. Started with USB power there (after flashing, say),
 * the nice!nano's bootloader hands over with the crystal running. Zephyr's
 * clock driver takes it to be off, and the first request for it, USB's at
 * start-up, starts a crystal that is already running: no "started" event
 * comes, the driver stays "starting" for good and never stops it. Found with
 * the halves' power probe (builds 561-567: HFX 99.99%, the driver
 * "starting", no request held). So before the clock driver starts, a crystal
 * found running is stopped, and a "started" event left behind is cleared
 * (CONFIG_CRYSTAL_OFF_AT_START).
 *
 * Watched (CONFIG_CRYSTAL_WATCH). Once a minute the half looks at the clock
 * driver: "starting", with the crystal running, at two looks in a row (a
 * start takes well under a millisecond) means it is stuck as above, however
 * it came about. The half then says so to the dongle, which shows XT in red
 * on its Debug screen: in Battery Level Status's charging fault reason
 * ("other"), which the halves have no other use for (src/half_charging.c,
 * src/dongle_half_info.c). The power-probe snippet (HALF_POWER_PROBE) shows more.
 */

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/device.h>
#include <zephyr/drivers/clock_control.h>
#include <zephyr/drivers/clock_control/nrf_clock_control.h>
#include <nrfx.h>

#if IS_ENABLED(CONFIG_CRYSTAL_WATCH)
#include <zephyr/bluetooth/services/bas.h>
#endif

#include "crystal.h"

static bool crystal_running(void) {
    const uint32_t stat = NRF_CLOCK->HFCLKSTAT;
    return (stat & CLOCK_HFCLKSTAT_STATE_Msk) &&
           (stat & CLOCK_HFCLKSTAT_SRC_Msk) == (CLOCK_HFCLKSTAT_SRC_Xtal << CLOCK_HFCLKSTAT_SRC_Pos);
}

/* --- left on at start-up ------------------------------------------------------ */

bool crystal_left_on_at_start;

#if IS_ENABLED(CONFIG_CRYSTAL_OFF_AT_START)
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
#endif

/* --- watched ------------------------------------------------------------------ */

static bool stuck;

bool crystal_stuck(void) { return stuck; }

#if IS_ENABLED(CONFIG_CRYSTAL_WATCH)
#define WATCH_EVERY K_SECONDS(60)

static void watch_cb(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(watch_work, watch_cb);

static void watch_cb(struct k_work *work) {
    static bool starting_before;
    const bool starting = clock_control_get_status(DEVICE_DT_GET_ONE(nordic_nrf_clock),
                                                   CLOCK_CONTROL_NRF_SUBSYS_HF) == CLOCK_CONTROL_STATUS_STARTING &&
                          crystal_running();
    const bool now = starting && starting_before;
    starting_before = starting;
    if (now != stuck) {
        stuck = now;
        bt_bas_bls_set_charging_fault_reason(now ? BT_BAS_BLS_FAULT_REASON_OTHER : BT_BAS_BLS_FAULT_REASON_NONE);
    }
    k_work_schedule(&watch_work, WATCH_EVERY);
}

static int crystal_watch_init(void) {
    k_work_schedule(&watch_work, WATCH_EVERY);
    return 0;
}

SYS_INIT(crystal_watch_init, APPLICATION, 99);
#endif
