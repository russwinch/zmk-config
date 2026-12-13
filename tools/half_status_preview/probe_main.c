/* tools/half_status_preview.py --probe: draws a half's power probe page
 * (src/half_probe_draw.c) for made-up readings, left and right, upright, as
 * PGMs: <out>/probe_left.pgm and probe_right.pgm. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "half_probe_draw.h"

static uint8_t px[HALF_PROBE_W * HALF_PROBE_H];

int main(int argc, char **argv) {
    for (int right = 0; right < 2; right++) {
        struct half_probe_view v;
        memset(&v, 0, sizeof(v));
        v.right = right;
        v.uptime_s = 2 * 3600 + 5 * 60;
        v.reset_reason = 1u << 16;
        v.drops = 1;
        v.linked = 9990;
        v.tenths_mv = 39124;
        v.level = 71;
        v.capacity_mah = 90;
        v.drain_hmw = right ? 98 : 123;
        v.drain_minutes = 64;
        v.drain_rough = right;
        v.est_hmw[0] = 110;
        v.est_hmw[1] = 105;
        v.cpu[0] = 42;
        v.cpu[1] = 40;
        v.radio[0] = 310;
        v.radio[1] = 300;
        v.hfxo[0] = 520;
        v.hfxo[1] = 1510;
        v.interval = 6;
        v.latency = 30;
        v.keys = 1234;
        v.turns = 12;
        v.flags = POWER_PROBE_DCDC | POWER_PROBE_HIGH_VOLTAGE | POWER_PROBE_VCC;
        v.peripherals = 0x0004;
        v.leaks = right;
        v.leak_pin = right ? 39 : POWER_PROBE_NO_PIN;
        v.leak_pins[0] = right ? 2 : 22;
        v.leak_pins[1] = right ? POWER_PROBE_NO_PIN : 2;
        v.leaks = right ? 1 : 2;
        v.hfclk_run = !right;
        v.hf_refs = 0;
        v.hf_status = right ? '-' : 'N';
        v.hf_freed = 1;
        v.hf_restored = !right;
        v.usb_plugs = 1;
        v.unplugged_s = 58 * 60;
        v.history = 50;
        for (int i = 0; i < HALF_PROBE_HISTORY; i++) {
            v.hist_est[i] = (uint16_t)(100 + 60 * sin(i / 5.0));
            v.hist_radio[i] = (uint16_t)(300 + 100 * sin(i / 3.0));
            v.hist_cpu[i] = (uint16_t)(40 + 30 * sin(i / 7.0));
            v.hist_mv[i] = (uint16_t)(3940 - i / 2);
            v.hist_keys[i] = i % 3 != 0;
        }
        half_probe_draw(px, HALF_PROBE_W, 0, 255, &v);
        char path[512];
        snprintf(path, sizeof(path), "%s/probe_%s.pgm", argv[1], right ? "right" : "left");
        FILE *f = fopen(path, "wb");
        fprintf(f, "P5\n%d %d\n255\n", HALF_PROBE_W, HALF_PROBE_H);
        fwrite(px, 1, sizeof(px), f);
        fclose(f);
    }
    return 0;
}
