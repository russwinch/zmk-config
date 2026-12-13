/*
 * The dongle's side of the halves' power probe (HALF_POWER_PROBE): reads
 * each half's probe (src/half_power_probe.c) once a minute, only while no
 * half is being set up (dongle_half_info_quiet), and words it for the
 * screen, drawn over every screen but Debug and Keys (src/dongle_screen_fx.c).
 *
 * The estimate in mW is rough: the nRF52840's datasheet currents (CPU
 * running 3.3 mA on the DC-DC, 6.3 on the LDO; radio 6.4 / 13; the crystal
 * 0.25) times the shares, plus 0.25 mA a leaking pin, at the battery's
 * voltage. Its CPU share misses interrupts run while idle.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/bluetooth/att.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include "dongle_half_info.h"
#include "dongle_power_probe.h"
#include "power_probe.h"

#define READ_EVERY_S 60
#define FIRST_AFTER_S 20

static const struct bt_uuid_128 value_uuid = BT_UUID_INIT_128(POWER_PROBE_VALUE_UUID);

static struct bt_gatt_read_params params[2];
static atomic_t busy;  // bit per half: a read out
static struct power_probe got[2];
static bool have[2];
static uint8_t err[2]; // the last read's: ATT error, or 0x80 | errno
static uint32_t got_ms[2];
static struct k_spinlock lock;

static uint8_t read_cb(struct bt_conn *conn, uint8_t att_err, struct bt_gatt_read_params *p, const void *data,
                       uint16_t length) {
    const int half = p == &params[1] ? 1 : 0;
    K_SPINLOCK(&lock) {
        if (att_err) {
            err[half] = att_err;
        } else if (data != NULL) {
            memset(&got[half], 0, sizeof(got[half]));
            memcpy(&got[half], data, MIN(length, sizeof(got[half])));
            have[half] = true;
            err[half] = length < sizeof(got[half]) ? 0x80 | EMSGSIZE : 0;
            got_ms[half] = k_uptime_get_32();
        }
    }
    atomic_clear_bit(&busy, half);
    return BT_GATT_ITER_STOP;
}

static void read_work_cb(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(read_work, read_work_cb);

static void read_work_cb(struct k_work *work) {
    if (!dongle_half_info_quiet()) {
        k_work_schedule(&read_work, K_SECONDS(5));
        return;
    }
    for (int half = 0; half < 2; half++) {
        if (atomic_test_bit(&busy, half)) {
            continue;
        }
        struct bt_conn *conn = dongle_half_info_conn(half);
        if (conn == NULL) {
            continue;
        }
        struct bt_gatt_read_params *p = &params[half];
        memset(p, 0, sizeof(*p));
        p->func = read_cb;
        p->handle_count = 0; // by UUID
        p->by_uuid.uuid = &value_uuid.uuid;
        p->by_uuid.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
        p->by_uuid.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
        atomic_set_bit(&busy, half);
        const int e = bt_gatt_read(conn, p);
        bt_conn_unref(conn);
        if (e) {
            atomic_clear_bit(&busy, half);
            K_SPINLOCK(&lock) { err[half] = 0x80 | MIN(-e, 0x7f); }
        }
    }
    k_work_schedule(&read_work, K_SECONDS(READ_EVERY_S));
}

// A read out to a half that has gone is never answered: free it.
static void disconnected(struct bt_conn *conn, uint8_t reason) {
    for (int half = 0; half < 2; half++) {
        struct bt_conn *c = dongle_half_info_conn(half);
        if (c == NULL) {
            atomic_clear_bit(&busy, half); // its link is gone (this one, or earlier)
        } else {
            bt_conn_unref(c);
        }
    }
}

BT_CONN_CB_DEFINE(dongle_power_probe_cb) = {
    .disconnected = disconnected,
};

/* --- words for the screen -------------------------------------------------------- */

static void pct(char *out, size_t size, const uint8_t le[2]) {
    const uint16_t v = sys_get_le16(le);
    if (v == POWER_PROBE_UNKNOWN) {
        snprintf(out, size, "   --");
    } else {
        snprintf(out, size, "%2u.%02u", MIN(v / 100, 99), v % 100);
    }
}

// Estimated draw, hundredths of a mW (0 when the voltage isn't known).
static uint32_t estimate(int half, const struct power_probe *v, bool minute) {
    const bool dcdc = v->flags & POWER_PROBE_DCDC;
    const uint16_t cpu = sys_get_le16(minute ? v->cpu_minute : v->cpu_all);
    const uint16_t radio = sys_get_le16(minute ? v->radio_minute : v->radio_all);
    const uint16_t hfxo = sys_get_le16(minute ? v->hfxo_minute : v->hfxo_all);
    // hundredths of a mA
    uint32_t ma = 0;
    ma += cpu == POWER_PROBE_UNKNOWN ? 0 : cpu * (dcdc ? 33u : 63u) / 1000;
    ma += radio == POWER_PROBE_UNKNOWN ? 0 : radio * (dcdc ? 64u : 130u) / 1000;
    ma += hfxo == POWER_PROBE_UNKNOWN ? 0 : hfxo * 25u / 10000;
    ma += v->leaks * 25u;
    return ma * dongle_half_millivolts(half) / 1000;
}

int dongle_power_probe_text(char text[][DONGLE_POWER_PROBE_COLS], int max) {
    int n = 0;
    if (max < 9) {
        return 0;
    }
    snprintf(text[n++], DONGLE_POWER_PROBE_COLS, "  CPU%%  RAD%%  HFX%%  ~MW");
    for (int half = 0; half < 2; half++) {
        const char side = half ? 'R' : 'L';
        struct power_probe v;
        bool known;
        uint8_t e;
        uint32_t age_s;
        K_SPINLOCK(&lock) {
            v = got[half];
            known = have[half];
            e = err[half];
            age_s = (k_uptime_get_32() - got_ms[half]) / 1000;
        }
        if (!known) {
            snprintf(text[n++], DONGLE_POWER_PROBE_COLS, "%c NOTHING YET  ERR %02X", side, e);
            continue;
        }
        for (int minute = 0; minute < 2; minute++) {
            char c[6], r[6], h[6];
            pct(c, sizeof(c), minute ? v.cpu_minute : v.cpu_all);
            pct(r, sizeof(r), minute ? v.radio_minute : v.radio_all);
            pct(h, sizeof(h), minute ? v.hfxo_minute : v.hfxo_all);
            const uint32_t mw = estimate(half, &v, minute);
            snprintf(text[n++], DONGLE_POWER_PROBE_COLS, "%c%s %s %s %2u.%02u", minute ? side + ('a' - 'A') : side,
                     c, r, h, (unsigned)MIN(mw / 100, 99), (unsigned)(mw % 100));
        }
        const unsigned tenths_ms = v.interval * 125u / 10; // 1.25 ms units
        snprintf(text[n++], DONGLE_POWER_PROBE_COLS, "%c%3u.%uMS L%3u DC%u%u%c V%u", side, tenths_ms / 10,
                 tenths_ms % 10, v.latency, !!(v.flags & POWER_PROBE_DCDC), !!(v.flags & POWER_PROBE_DCDC0),
                 v.flags & POWER_PROBE_HIGH_VOLTAGE ? 'H' : ' ', !!(v.flags & POWER_PROBE_VCC));
        char pin[8] = "--";
        if (v.leak_pin != POWER_PROBE_NO_PIN) {
            snprintf(pin, sizeof(pin), "%u.%02u", v.leak_pin / 32, v.leak_pin % 32);
        }
        snprintf(text[n++], DONGLE_POWER_PROBE_COLS, "%cP%04X LK%u %s %3uS %02X", side, sys_get_le16(v.peripherals),
                 MIN(v.leaks, 9), pin, (unsigned)MIN(age_s, 999), e);
    }
    return n;
}

static int dongle_power_probe_init(void) {
    k_work_schedule(&read_work, K_SECONDS(FIRST_AFTER_S));
    return 0;
}

SYS_INIT(dongle_power_probe_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
