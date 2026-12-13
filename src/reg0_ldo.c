/*
 * The nRF52840's battery-side regulator (REG0, VDDH to the 3.3 V rail) on
 * its LDO, not its DC-DC (CONFIG_REG0_LDO).
 *
 * ZMK's nice!nano v2 devicetree sets &reg0 "okay", which on Zephyr 4.1 has
 * the SoC's start-up turn REG0's DC-DC on: undoing ZMK's own fix for
 * zmkfirmware/zmk#2990, which found the LDO draws less at a keyboard's small
 * currents. The halves' power probe showed it on (DC11H). This turns it off
 * again, after the SoC's start-up has set it (PRE_KERNEL_1, 0); REG0's
 * DC-DC can be switched at any time. REG1 (the core's) keeps its DC-DC.
 *
 * Done here rather than with &reg0 "disabled" in an overlay so it is a
 * setting that can be turned off to check, after bumping ZMK, whether it is
 * still needed (Kconfig).
 */

#include <zephyr/init.h>
#include <nrfx.h>

static int reg0_ldo(void) {
    NRF_POWER->DCDCEN0 = 0;
    return 0;
}

SYS_INIT(reg0_ldo, PRE_KERNEL_1, 1);
