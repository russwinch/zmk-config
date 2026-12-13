/*
 * A half's nice!view while its power is profiled (HALF_POWER_PROBE): what
 * it measures of itself (src/half_power_probe.c), drawn upright into a
 * HALF_PROBE_W x HALF_PROBE_H buffer of one byte a pixel. Plain
 * C, so tools/half_status_preview.py --probe can render it on a computer.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

// What a half's probe says of itself (src/power_probe.h): its flags
#define POWER_PROBE_VALID (1u << 0)
#define POWER_PROBE_DCDC (1u << 1)         // REG1 (1.3 V core) on its DC-DC converter
#define POWER_PROBE_DCDC0 (1u << 2)        // REG0 (VDDH to VDD) on its DC-DC converter
#define POWER_PROBE_HIGH_VOLTAGE (1u << 3) // powered through VDDH (REG0 in use)
#define POWER_PROBE_VCC (1u << 4)          // external power (P0.13) on
#define POWER_PROBE_CPU_KNOWN (1u << 5)
#define POWER_PROBE_UNKNOWN 0xffff
#define POWER_PROBE_NO_PIN 0xff

#define HALF_PROBE_W 68  // upright, as HALF_STATUS_DRAW_W x HALF_STATUS_DRAW_H
#define HALF_PROBE_H 160
#define HALF_PROBE_HISTORY 64 // minutes of each graph
#define HALF_PROBE_UNKNOWN 0xffff

struct half_probe_view {
    bool right;
    uint32_t uptime_s;
    uint32_t reset_reason; // NRF_POWER->RESETREAS at start
    uint16_t drops;        // links lost
    uint16_t linked;       // share of the time connected, hundredths of a percent
    uint32_t tenths_mv;    // the battery, 0 not known
    uint8_t level;         // ZMK's percent
    uint16_t capacity_mah;
    bool charging;
    int32_t drain_hmw;      // from the voltage falling: hundredths of a mW, -1 not yet
    uint16_t drain_minutes; // of readings it is from
    bool drain_rough;
    uint32_t est_hmw[2];   // estimated from the shares: since the start, the last minute
    uint16_t cpu[2], radio[2], hfxo[2]; // shares, hundredths of a percent (HALF_PROBE_UNKNOWN)
    uint8_t interval, latency; // the link's (1.25 ms units), 0 when none
    uint32_t keys, turns;      // since the start
    uint16_t keys_minute;
    uint8_t flags;         // POWER_PROBE_* (src/power_probe.h)
    uint16_t peripherals;  // switched on, a bit each (src/power_probe.h)
    uint8_t leaks, leak_pin;
    uint8_t leak_pins[2];  // the first two (POWER_PROBE_NO_PIN for none)
    bool hfclk_run;        // HFCLKSTART triggered: someone holds the crystal on
    uint8_t hf_refs;       // requests for the crystal held through Zephyr's clock control (USB's
                           // among them; not the radio's, which go their own way)
    uint8_t hf_freed;      // holds left behind after unplugging, let go (HALF_POWER_PROBE)
    bool hf_restored;      // the radio's hold, let go, was put back as the link dropped
    char hf_status;        // clock control's driver: - off, S starting, N on, U unknown
    uint16_t usb_plugs;    // times on USB power since the start
    uint32_t unplugged_s;  // seconds since USB power last went; UINT32_MAX never
    uint8_t history; // minutes in each graph, newest last
    uint16_t hist_est[HALF_PROBE_HISTORY];   // hundredths of a mW
    uint16_t hist_radio[HALF_PROBE_HISTORY]; // hundredths of a percent
    uint16_t hist_cpu[HALF_PROBE_HISTORY];
    uint16_t hist_mv[HALF_PROBE_HISTORY];    // millivolts, 0 not known
    uint8_t hist_keys[HALF_PROBE_HISTORY];   // keys pressed in the minute
};

// `fg` and `bg` are the pixel values to draw with; `stride` bytes a row.
void half_probe_draw(uint8_t *px, uint32_t stride, uint8_t fg, uint8_t bg, const struct half_probe_view *v);
