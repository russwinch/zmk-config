/*
 * A half's nice!view while its power is profiled, upright (68x160), in a
 * 3x5 pixel font, 17 characters a line:
 *
 *   LEFT     UP 2H05   which half, time since it started
 *   START OFF  DROP 0  why it started (OFF: woke from sleep), links lost
 *   3.912V 71% 90MAH   battery, ZMK's level, capacity
 *   DRAIN 1.23MW  64M  from the voltage falling, over that many minutes
 *                      (< while rough: the most it is likely to be)
 *   EST 1.10  1M 1.05  estimated from the shares below: since start, last minute
 *         ALL   1MIN
 *   CPU  0.42   0.40%  share of the time: CPU busy,
 *   RAD  3.10   3.00%  radio on,
 *   HFX  5.20   5.10%  crystal clock running
 *   LINK 7.5MS LAT 30  the link's interval and peripheral latency
 *   ON99.9% K1234 T12  share of the time connected, keys pressed, knob turns
 *   DC11H VCC1 P0000   DC-DC on REG1, REG0; H through VDDH; VCC; peripherals on
 *   LEAK2 0.22 0.02    pins whose pull fights them (port.pin, the first two)
 *   HF1- R0 F1 U1 58M  crystal started (HFCLKSTART) and clock control's
 *                      driver's status (- off, S starting, N on), requests
 *                      held through clock control (USB's, not the radio's),
 *                      holds left after unplugging that were let go (X: the
 *                      radio's, put back as the link dropped), times on USB
 *                      power, minutes since unplugged (99 at most)
 *
 * Drawn once a minute, and a second after a knob stops turning. Then four
 * graphs of the last 64 minutes, newest on the right, each scaled to its
 * largest (said beside its name): the estimate in mW (with a dot
 * under each minute keys were pressed), the radio's and CPU's shares, and
 * the battery's millivolts (lowest to highest).
 */

#include <stdio.h>
#include <string.h>

#include "half_probe_draw.h"

#define W HALF_PROBE_W
#define H HALF_PROBE_H
#define COLS 17
#define LINE 6
#define GRAPH_H 10

static uint8_t *buf;
static uint32_t pitch;
static uint8_t ink;

static void dot(int x, int y) {
    if (x >= 0 && x < W && y >= 0 && y < H) {
        buf[y * pitch + x] = ink;
    }
}

// 3x5 glyphs, a row each from the top, bit 2 the left column.
static const uint8_t *glyph(char c) {
    static const uint8_t digits[10][5] = {
        {7, 5, 5, 5, 7}, {2, 6, 2, 2, 7}, {7, 1, 7, 4, 7}, {7, 1, 3, 1, 7}, {5, 5, 7, 1, 1},
        {7, 4, 7, 1, 7}, {7, 4, 7, 5, 7}, {7, 1, 2, 2, 2}, {7, 5, 7, 5, 7}, {7, 5, 7, 1, 7},
    };
    static const uint8_t letters[26][5] = {
        {2, 5, 7, 5, 5}, {6, 5, 6, 5, 6}, {3, 4, 4, 4, 3}, {6, 5, 5, 5, 6}, {7, 4, 6, 4, 7}, // A-E
        {7, 4, 6, 4, 4}, {3, 4, 5, 5, 3}, {5, 5, 7, 5, 5}, {7, 2, 2, 2, 7}, {1, 1, 1, 5, 2}, // F-J
        {5, 5, 6, 5, 5}, {4, 4, 4, 4, 7}, {5, 7, 7, 5, 5}, {6, 5, 5, 5, 5}, {2, 5, 5, 5, 2}, // K-O
        {6, 5, 6, 4, 4}, {2, 5, 5, 7, 3}, {6, 5, 6, 5, 5}, {3, 4, 2, 1, 6}, {7, 2, 2, 2, 2}, // P-T
        {5, 5, 5, 5, 7}, {5, 5, 5, 5, 2}, {5, 5, 7, 7, 5}, {5, 5, 2, 5, 5}, {5, 5, 2, 2, 2}, // U-Y
        {7, 1, 2, 4, 7},                                                                     // Z
    };
    static const struct {
        char c;
        uint8_t rows[5];
    } others[] = {
        {'.', {0, 0, 0, 0, 2}}, {'%', {5, 1, 2, 4, 5}}, {'-', {0, 0, 7, 0, 0}}, {'/', {1, 1, 2, 4, 4}},
        {':', {0, 2, 0, 2, 0}}, {'<', {1, 2, 4, 2, 1}}, {'>', {4, 2, 1, 2, 4}}, {'+', {0, 2, 7, 2, 0}},
        {'(', {2, 4, 4, 4, 2}}, {')', {2, 1, 1, 1, 2}}, {'=', {0, 7, 0, 7, 0}}, {'?', {7, 1, 2, 0, 2}},
        {'~', {0, 3, 6, 0, 0}},
    };
    if (c >= '0' && c <= '9') {
        return digits[c - '0'];
    }
    if (c >= 'a' && c <= 'z') {
        c -= 'a' - 'A';
    }
    if (c >= 'A' && c <= 'Z') {
        return letters[c - 'A'];
    }
    for (size_t i = 0; i < sizeof(others) / sizeof(others[0]); i++) {
        if (others[i].c == c) {
            return others[i].rows;
        }
    }
    return NULL;
}

static void print(int x, int y, const char *s) {
    for (; *s && x < W; s++, x += 4) {
        const uint8_t *rows = glyph(*s);
        for (int r = 0; rows != NULL && r < 5; r++) {
            for (int col = 0; col < 3; col++) {
                if (rows[r] & (4 >> col)) {
                    dot(x + col, y + r);
                }
            }
        }
    }
}

static int line_y;

static void line(const char *s) {
    print(0, line_y, s);
    line_y += LINE;
}

// Hundredths as "12.34" (5 wide, "--" when not known).
static void hundredths(char *out, size_t size, uint32_t v, bool known) {
    if (!known) {
        snprintf(out, size, "   --");
    } else {
        v = v > 9999 ? 9999 : v;
        snprintf(out, size, "%2u.%02u", (unsigned)(v / 100), (unsigned)(v % 100));
    }
}

static const char *reset_name(uint32_t r) {
    static const struct {
        uint32_t bit;
        const char *name;
    } names[] = {
        {1u << 16, "OFF"},  {1u << 0, "PIN"},  {1u << 1, "DOG"},  {1u << 2, "SOFT"}, {1u << 3, "LOCK"},
        {1u << 17, "LPCMP"}, {1u << 18, "DEBUG"}, {1u << 19, "NFC"}, {1u << 20, "VBUS"},
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (r & names[i].bit) {
            return names[i].name;
        }
    }
    return "POWER";
}

// A graph of `n` values (newest last), its name and scale on a line above it.
static void graph(const char *name, const uint16_t *values, const uint8_t *keys, int n, bool millivolts) {
    uint32_t lo = 0, hi = 0;
    bool any = false;
    for (int i = 0; i < n; i++) {
        if (values[i] == HALF_PROBE_UNKNOWN || (millivolts && values[i] == 0)) {
            continue;
        }
        if (!any) {
            lo = hi = values[i];
            any = true;
        }
        lo = values[i] < lo ? values[i] : lo;
        hi = values[i] > hi ? values[i] : hi;
    }
    char label[COLS + 1];
    if (!any) {
        snprintf(label, sizeof(label), "%s --", name);
    } else if (millivolts) {
        snprintf(label, sizeof(label), "%s %u-%u", name, (unsigned)lo, (unsigned)hi);
    } else {
        char top[8];
        hundredths(top, sizeof(top), hi, true);
        snprintf(label, sizeof(label), "%s TOP%s", name, top);
    }
    print(0, line_y, label);
    const int bottom = line_y + LINE + GRAPH_H - 1;
    // the frame: a tick each 10 minutes along the bottom
    for (int x = 0; x < W; x++) {
        if (x < 2 || x > 65 || (65 - x) % 10 == 0) {
            dot(x, bottom + 1);
        }
    }
    for (int i = 0; i < n && any; i++) {
        const int x = 66 - n + i;
        if (values[i] == HALF_PROBE_UNKNOWN || (millivolts && values[i] == 0)) {
            continue;
        }
        int h;
        if (millivolts) {
            h = hi > lo ? 1 + (int)((values[i] - lo) * (GRAPH_H - 1) / (hi - lo)) : GRAPH_H / 2;
        } else {
            h = hi ? (int)((values[i] * GRAPH_H + hi - 1) / hi) : 0;
        }
        for (int y = 0; y < h; y++) {
            dot(x, bottom - y);
        }
        if (keys != NULL && keys[i]) {
            dot(x, bottom + 2);
        }
    }
    line_y += LINE + GRAPH_H + 2;
}

void half_probe_draw(uint8_t *px, uint32_t stride, uint8_t fg, uint8_t bg, const struct half_probe_view *v) {
    buf = px;
    pitch = stride;
    for (int y = 0; y < H; y++) {
        memset(px + y * stride, bg, W);
    }
    ink = fg;
    line_y = 0;
    char s[32];
    char a[8], b[8];

    const uint32_t m = v->uptime_s / 60;
    snprintf(s, sizeof(s), "%-5s  UP %3uH%02u", v->right ? "RIGHT" : "LEFT", (unsigned)(m / 60), (unsigned)(m % 60));
    line(s);
    snprintf(s, sizeof(s), "START %-5s DROP%u", reset_name(v->reset_reason), v->drops > 99 ? 99 : v->drops);
    line(s);
    if (v->charging) {
        snprintf(s, sizeof(s), "USB %u.%03uV %uMAH", (unsigned)(v->tenths_mv / 10000),
                 (unsigned)(v->tenths_mv / 10 % 1000), v->capacity_mah);
    } else if (v->tenths_mv) {
        snprintf(s, sizeof(s), "%u.%03uV %u%% %uMAH", (unsigned)(v->tenths_mv / 10000),
                 (unsigned)(v->tenths_mv / 10 % 1000), v->level, v->capacity_mah);
    } else {
        snprintf(s, sizeof(s), "BATTERY --");
    }
    line(s);
    if (v->drain_hmw < 0) {
        snprintf(s, sizeof(s), "DRAIN --     %3uM", v->drain_minutes);
    } else {
        hundredths(a, sizeof(a), (uint32_t)v->drain_hmw, true);
        snprintf(s, sizeof(s), "DRAIN%c%sMW%3uM", v->drain_rough ? '<' : ' ', a, v->drain_minutes);
    }
    line(s);
    hundredths(a, sizeof(a), v->est_hmw[0], v->tenths_mv != 0);
    hundredths(b, sizeof(b), v->est_hmw[1], v->tenths_mv != 0);
    snprintf(s, sizeof(s), "EST%s  1M%s", a, b);
    line(s);
    line("       ALL   1MIN");
    static const char *const names[] = {"CPU", "RAD", "HFX"};
    const uint16_t *shares[][2] = {{&v->cpu[0], &v->cpu[1]}, {&v->radio[0], &v->radio[1]}, {&v->hfxo[0], &v->hfxo[1]}};
    for (int i = 0; i < 3; i++) {
        hundredths(a, sizeof(a), *shares[i][0], *shares[i][0] != HALF_PROBE_UNKNOWN);
        hundredths(b, sizeof(b), *shares[i][1], *shares[i][1] != HALF_PROBE_UNKNOWN);
        snprintf(s, sizeof(s), "%s %s  %s%%", names[i], a, b);
        line(s);
    }
    if (v->interval) {
        const unsigned tenths_ms = v->interval * 125u / 10;
        snprintf(s, sizeof(s), "LINK%3u.%uMS LAT%u", tenths_ms / 10, tenths_ms % 10, v->latency);
    } else {
        snprintf(s, sizeof(s), "LINK NONE");
    }
    line(s);
    snprintf(s, sizeof(s), "ON%u.%u%% K%u T%u", (unsigned)(v->linked / 100), (unsigned)(v->linked % 100 / 10),
             (unsigned)(v->keys > 99999 ? 99999 : v->keys), (unsigned)(v->turns > 999 ? 999 : v->turns));
    line(s);
    snprintf(s, sizeof(s), "DC%u%u%c VCC%u P%04X", !!(v->flags & POWER_PROBE_DCDC), !!(v->flags & POWER_PROBE_DCDC0),
             v->flags & POWER_PROBE_HIGH_VOLTAGE ? 'H' : ' ', !!(v->flags & POWER_PROBE_VCC), v->peripherals);
    line(s);
    char pins[2][8] = {"", ""};
    for (int i = 0; i < 2; i++) {
        if (v->leak_pins[i] != POWER_PROBE_NO_PIN) {
            snprintf(pins[i], sizeof(pins[i]), "%u.%02u", v->leak_pins[i] / 32, v->leak_pins[i] % 32);
        }
    }
    snprintf(s, sizeof(s), "LEAK%u %s %s%s", v->leaks > 9 ? 9 : v->leaks, v->leaks ? pins[0] : "--", pins[1],
             v->leaks > 2 ? "+" : "");
    line(s);
    char freed = v->hf_restored ? 'X' : (char)('0' + (v->hf_freed > 9 ? 9 : v->hf_freed));
    if (v->usb_plugs == 0 || v->unplugged_s == UINT32_MAX) {
        snprintf(s, sizeof(s), "HF%u%c R%u F%c U%u", v->hfclk_run, v->hf_status ? v->hf_status : '-',
                 v->hf_refs > 9 ? 9 : v->hf_refs, freed, v->usb_plugs > 9 ? 9 : v->usb_plugs);
    } else {
        const unsigned m = v->unplugged_s / 60 > 99 ? 99 : v->unplugged_s / 60; // 17 characters at most
        snprintf(s, sizeof(s), "HF%u%c R%u F%c U%u %uM", v->hfclk_run, v->hf_status ? v->hf_status : '-',
                 v->hf_refs > 9 ? 9 : v->hf_refs, freed, v->usb_plugs > 9 ? 9 : v->usb_plugs, m);
    }
    line(s);
    line_y += 1;

    const int n = v->history;
    const int from = HALF_PROBE_HISTORY - n;
    graph("EST MW", v->hist_est + from, v->hist_keys + from, n, false);
    graph("RAD %", v->hist_radio + from, NULL, n, false);
    graph("CPU %", v->hist_cpu + from, NULL, n, false);
    graph("MV", v->hist_mv + from, NULL, n, true);
}
