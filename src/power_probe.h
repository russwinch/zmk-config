/* A half's power probe, as the half sends it and the dongle reads it
 * (HALF_POWER_PROBE: src/half_power_probe.c, src/dongle_power_probe.c). */
#pragma once

#include <stdint.h>
#include <zephyr/toolchain.h>
#include <zephyr/sys/util.h>
#include <zephyr/bluetooth/uuid.h>

#define POWER_PROBE_SERVICE_UUID BT_UUID_128_ENCODE(0x7a1d0001, 0x5c3e, 0x4b8e, 0x9e2f, 0x2b6c1f0d9a01)
#define POWER_PROBE_VALUE_UUID BT_UUID_128_ENCODE(0x7a1d0002, 0x5c3e, 0x4b8e, 0x9e2f, 0x2b6c1f0d9a01)

#define POWER_PROBE_VALID BIT(0)
#define POWER_PROBE_DCDC BIT(1)         // REG1 (1.3 V core) on its DC-DC converter
#define POWER_PROBE_DCDC0 BIT(2)        // REG0 (VDDH to VDD) on its DC-DC converter
#define POWER_PROBE_HIGH_VOLTAGE BIT(3) // powered through VDDH (REG0 in use)
#define POWER_PROBE_VCC BIT(4)          // external power (P0.13) on
#define POWER_PROBE_CPU_KNOWN BIT(5)

#define POWER_PROBE_UNKNOWN 0xffff
#define POWER_PROBE_NO_PIN 0xff

// Shares in hundredths of a percent, little endian; 19 bytes.
struct power_probe {
    uint8_t flags;
    uint8_t cpu_all[2], radio_all[2], hfxo_all[2];          // since the half started
    uint8_t cpu_minute[2], radio_minute[2], hfxo_minute[2]; // the last minute
    uint8_t interval; // the link's, in 1.25 ms (0: not connected)
    uint8_t latency;  // peripheral latency: connection events it may skip
    uint8_t peripherals[2]; // switched on, a bit each: UARTE0, UARTE1, SPIM/TWIM0-3, SAADC, USBD,
                            // PWM0-3, QSPI, I2S, PDM, COMP
    uint8_t leaks;    // pins whose pull fights what they read
    uint8_t leak_pin; // the first: port * 32 + pin, or POWER_PROBE_NO_PIN
} __packed;

BUILD_ASSERT(sizeof(struct power_probe) == 19, "a read by UUID carries 19 bytes at the smallest MTU");
