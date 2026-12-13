/*
 * A half's power probe (HALF_POWER_PROBE): what keeps it awake. Shown on
 * its own nice!view (src/half_probe_draw.c, through
 * src/half_status_screen.c) and read by the dongle (src/dongle_power_probe.c).
 * For profiling only: it wakes the half about 25 times a second to sample,
 * a few microamps, and its screen is redrawn once a minute.
 *
 * Sampled at random moments (20-60 ms apart, so as not to beat with the
 * radio's connection events): whether the radio is on (any state but
 * disabled, ramping up included), whether the crystal clock (HFXO) is
 * running and whether the half is connected. The share of samples each was
 * on is the share of the time. The CPU's share is Zephyr's thread usage: all
 * but the idle thread's time. Interrupts that run while idle (the radio's)
 * count as idle, so it is low by those.
 *
 * Once a minute, as it is then: the link's interval and peripheral latency,
 * which peripherals are switched on, the regulators, whether VCC (P0.13,
 * the external power) is on, the pins whose pull resistor is fighting what
 * they read (pulled up but low, or down but high: each ~0.25 mA through
 * the nRF's ~13 kOhm); the battery, and the draw worked out from its
 * voltage falling (a line through a reading a minute, as the dongle does:
 * src/dongle_half_drain.c), and an estimate from the shares with the
 * nRF52840's datasheet currents. And counted: keys pressed, knob turns,
 * links lost, and why the half last started (RESETREAS: OFF is waking from
 * sleep). The last HALF_PROBE_HISTORY minutes of the estimate, the radio's
 * and CPU's shares, the battery's voltage and the keys are kept for graphs.
 *
 * For the dongle: one characteristic of a service of its own, 19 bytes
 * (fits a read by UUID at the smallest MTU), updated once a minute.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <nrfx.h>
#include <zephyr/drivers/clock_control/nrf_clock_control.h>
#include <zephyr/sys/onoff.h>

#include <zmk/battery.h>
#include <zmk/event_manager.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/events/sensor_event.h>
#include <zmk/events/usb_conn_state_changed.h>
#include <zmk/usb.h>

#include "battery_curve.h"
#include "half_power_probe.h"
#include "half_status.h"
#include "power_probe.h"

static struct power_probe value;     // under lock: for the dongle
static struct half_probe_view shown; // under lock: for the screen
static struct k_spinlock lock;

static ssize_t read_value(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                          uint16_t offset) {
    struct power_probe copy;
    K_SPINLOCK(&lock) { copy = value; }
    return bt_gatt_attr_read(conn, attr, buf, len, offset, &copy, sizeof(copy));
}

BT_GATT_SERVICE_DEFINE(power_probe_svc, BT_GATT_PRIMARY_SERVICE(BT_UUID_DECLARE_128(POWER_PROBE_SERVICE_UUID)),
                       BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(POWER_PROBE_VALUE_UUID), BT_GATT_CHRC_READ,
                                              BT_GATT_PERM_READ, read_value, NULL, NULL));

void half_power_probe_view(struct half_probe_view *out) {
    K_SPINLOCK(&lock) { *out = shown; }
}

// For the screen; a left half's nice!view without the status screen has none.
__weak void half_status_screen_redraw(void) {}
// For the battery; builds without src/half_charging.c have none.
__weak uint32_t half_battery_tenths_mv(void) { return 0; }

/* --- counting ------------------------------------------------------------------- */

static atomic_t keys, keys_minute, turns, drops, conns;
static atomic_t usb_plugs, unplugged_ms; // times on USB power; uptime it last went (0: not yet)
static uint32_t reset_reason;

// A second after a knob stops turning the page is drawn again, so whether
// its contacts rest closed (LEAK) shows at once, not at the next minute.
#define TURNED_REDRAW_MS 1000
static void publish(bool minute_done);
static void turned_cb(struct k_work *work) { publish(false); }
static K_WORK_DELAYABLE_DEFINE(turned_work, turned_cb);

static int probe_listener(const zmk_event_t *eh) {
    if (as_zmk_usb_conn_state_changed(eh) != NULL) {
        static bool was;
        const bool now = zmk_usb_is_powered();
        if (now && !was) {
            atomic_inc(&usb_plugs);
        } else if (!now && was) {
            atomic_set(&unplugged_ms, (atomic_val_t)MAX(k_uptime_get_32(), 1));
        }
        was = now;
        return ZMK_EV_EVENT_BUBBLE;
    }
    const struct zmk_position_state_changed *pos = as_zmk_position_state_changed(eh);
    if (pos != NULL) {
        if (pos->state) {
            atomic_inc(&keys);
            atomic_inc(&keys_minute);
        }
    } else if (as_zmk_sensor_event(eh) != NULL) {
        atomic_inc(&turns);
        k_work_reschedule(&turned_work, K_MSEC(TURNED_REDRAW_MS));
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(half_power_probe, probe_listener);
ZMK_SUBSCRIPTION(half_power_probe, zmk_position_state_changed);
ZMK_SUBSCRIPTION(half_power_probe, zmk_sensor_event);
ZMK_SUBSCRIPTION(half_power_probe, zmk_usb_conn_state_changed);

static void connected(struct bt_conn *conn, uint8_t err) {
    if (!err) {
        atomic_inc(&conns);
    }
}

static void hf_watch_drop(void);

static void disconnected(struct bt_conn *conn, uint8_t reason) {
    atomic_dec(&conns);
    atomic_inc(&drops);
    hf_watch_drop();
}

BT_CONN_CB_DEFINE(half_power_probe_cb) = {
    .connected = connected,
    .disconnected = disconnected,
};

/* --- what is switched on --------------------------------------------------------- */

struct link_find {
    uint8_t interval, latency;
};

static void link_cb(struct bt_conn *conn, void *data) {
    struct link_find *f = data;
    struct bt_conn_info info;
    if (bt_conn_get_info(conn, &info) == 0 && info.role == BT_CONN_ROLE_PERIPHERAL &&
        info.state == BT_CONN_STATE_CONNECTED) {
        f->interval = (uint8_t)MIN(info.le.interval, 255);
        f->latency = (uint8_t)MIN(info.le.latency, 255);
    }
}

static uint16_t enabled_peripherals(void) {
    uint16_t m = 0;
    m |= (NRF_UARTE0->ENABLE != 0) << 0;
    m |= (NRF_SPIM0->ENABLE != 0) << 2; // SPIM0/TWIM0 and the rest sharing it
    m |= (NRF_SPIM1->ENABLE != 0) << 3;
    m |= (NRF_SPIM2->ENABLE != 0) << 4;
    m |= (NRF_SAADC->ENABLE != 0) << 6;
    m |= (NRF_PWM0->ENABLE != 0) << 8;
    m |= (NRF_PWM1->ENABLE != 0) << 9;
    m |= (NRF_PWM2->ENABLE != 0) << 10;
    m |= (NRF_I2S->ENABLE != 0) << 13;
    m |= (NRF_PDM->ENABLE != 0) << 14;
    m |= (NRF_COMP->ENABLE != 0) << 15; // COMP or LPCOMP
#if defined(NRF52840_XXAA)
    m |= (NRF_UARTE1->ENABLE != 0) << 1;
    m |= (NRF_SPIM3->ENABLE != 0) << 5;
    m |= (NRF_USBD->ENABLE != 0) << 7;
    m |= (NRF_PWM3->ENABLE != 0) << 11;
    m |= (NRF_QSPI->ENABLE != 0) << 12;
#endif
    return m;
}

// Pins whose pull fights what they read: how many, and the first (port * 32 + pin).
static void pull_leaks(uint8_t *count, uint8_t first[2]) {
    NRF_GPIO_Type *const ports[] = {
        NRF_P0,
#if defined(NRF52840_XXAA)
        NRF_P1,
#endif
    };
    static const uint8_t pins[] = {32, 16};
    *count = 0;
    first[0] = first[1] = POWER_PROBE_NO_PIN;
    for (size_t p = 0; p < ARRAY_SIZE(ports); p++) {
        const uint32_t in = ports[p]->IN;
        for (int i = 0; i < pins[p]; i++) {
            const uint32_t cnf = ports[p]->PIN_CNF[i];
            const bool input = (cnf & GPIO_PIN_CNF_DIR_Msk) == 0 &&
                               ((cnf & GPIO_PIN_CNF_INPUT_Msk) >> GPIO_PIN_CNF_INPUT_Pos) == GPIO_PIN_CNF_INPUT_Connect;
            const uint32_t pull = (cnf & GPIO_PIN_CNF_PULL_Msk) >> GPIO_PIN_CNF_PULL_Pos;
            const bool high = in & BIT(i);
            if (input && ((pull == GPIO_PIN_CNF_PULL_Pullup && !high) || (pull == GPIO_PIN_CNF_PULL_Pulldown && high))) {
                if (*count < 2) {
                    first[*count] = (uint8_t)(p * 32 + i);
                }
                *count += *count < 255;
            }
        }
    }
}

static uint8_t flags_now(void) {
    uint8_t f = POWER_PROBE_VALID;
    f |= NRF_POWER->DCDCEN ? POWER_PROBE_DCDC : 0;
#if defined(NRF52840_XXAA)
    f |= NRF_POWER->DCDCEN0 ? POWER_PROBE_DCDC0 : 0;
    f |= NRF_POWER->MAINREGSTATUS ? POWER_PROBE_HIGH_VOLTAGE : 0;
#endif
    // VCC: the nice!nano's external power switch on P0.13, driven high
    f |= (NRF_P0->DIR & BIT(13)) && (NRF_P0->OUT & BIT(13)) ? POWER_PROBE_VCC : 0;
    f |= IS_ENABLED(CONFIG_SCHED_THREAD_USAGE_ALL) ? POWER_PROBE_CPU_KNOWN : 0;
    return f;
}

/* --- the crystal ---------------------------------------------------------------- */

// Zephyr's requests for the 32 MHz crystal (USB's among them; the Bluetooth
// controller's go through z_nrf_clock_bt_ctlr_hf_request, not counted here).
static struct onoff_manager *hf_manager(void) {
    return z_nrf_clock_control_get_onoff(CLOCK_CONTROL_NRF_SUBSYS_HF);
}

static uint8_t hf_freed;
static bool hf_restored; // the radio's hold was let go, the link dropped, so it was put back

static char hf_driver_status(void) {
    switch (clock_control_get_status(DEVICE_DT_GET_ONE(nordic_nrf_clock), CLOCK_CONTROL_NRF_SUBSYS_HF)) {
    case CLOCK_CONTROL_STATUS_OFF:
        return '-';
    case CLOCK_CONTROL_STATUS_STARTING:
        return 'S';
    case CLOCK_CONTROL_STATUS_ON:
        return 'N';
    default:
        return 'U';
    }
}

/* After being on USB power the crystal stays on (99.99% of the time,
 * ~0.25 mA): seen on both halves after flashing or charging, never on a half
 * started without USB. Build 565 let go of a request left in clock control,
 * but there was none (R0): USB lets go of its own. So it is held either by
 * clock control's driver itself (its status, shown, is still on) or by the
 * radio's hold (z_nrf_clock_bt_ctlr_hf_request), which the Bluetooth
 * controller normally takes and lets go each connection event.
 *
 * Once the half has been off USB power for HF_FREE_AFTER_MIN with the USB
 * controller off, at most once each time it is unplugged:
 *  - a request left in clock control is let go (as in 565);
 *  - else, if the driver still has the crystal on, it is switched off through
 *    the driver;
 *  - else, the crystal still running, the radio's hold is let go between
 *    radio events. If the controller still takes and lets go its hold each
 *    event, it keeps working and the crystal then only runs for events. If
 *    its own count of holds was stuck it never asks again and the radio runs
 *    on the inaccurate internal clock, so the link drops: then the hold is
 *    put back (shown as FX) and the link comes back. */
#define HF_FREE_AFTER_MIN 2
#define HF_WATCH_MS 60000 // a drop this soon after letting the radio's hold go puts it back

static atomic_t hf_bt_let_go_ms; // uptime the radio's hold was let go (0: not watching)

static void hf_watch_drop(void) {
    const uint32_t at = (uint32_t)atomic_set(&hf_bt_let_go_ms, 0);
    if (at && k_uptime_get_32() - at < HF_WATCH_MS) {
        z_nrf_clock_bt_ctlr_hf_request();
        hf_restored = true;
    }
}

static void hf_free_left_behind(bool usb, uint32_t off_ms) {
    static uint32_t freed_for; // the unplugging (its uptime) already dealt with
    struct onoff_manager *mgr = hf_manager();
    if (usb || off_ms == 0 || off_ms == freed_for || k_uptime_get_32() - off_ms < HF_FREE_AFTER_MIN * 60000U) {
        return;
    }
#if defined(NRF52840_XXAA)
    if (NRF_USBD->ENABLE) {
        return; // still in use
    }
#endif
    if (!(NRF_CLOCK->HFCLKRUN & CLOCK_HFCLKRUN_STATUS_Msk)) {
        freed_for = off_ms; // nothing holds it
        return;
    }
    if (mgr->refs > 0) {
        freed_for = off_ms;
        if (onoff_release(mgr) >= 0) {
            hf_freed++;
        }
        return;
    }
    if (hf_driver_status() != '-') {
        freed_for = off_ms;
        if (clock_control_off(DEVICE_DT_GET_ONE(nordic_nrf_clock), CLOCK_CONTROL_NRF_SUBSYS_HF) == 0) {
            hf_freed++;
        }
        return;
    }
    if (atomic_get(&conns) <= 0) {
        return; // try again next minute, with the link up to show whether the radio still works
    }
    // Between radio events only: tried again next minute if one is under way.
    const unsigned int key = irq_lock();
    const bool idle = NRF_RADIO->STATE == RADIO_STATE_STATE_Disabled;
    if (idle) {
        atomic_set(&hf_bt_let_go_ms, (atomic_val_t)MAX(k_uptime_get_32(), 1));
        z_nrf_clock_bt_ctlr_hf_release();
    }
    irq_unlock(key);
    if (idle) {
        freed_for = off_ms;
        hf_freed++;
    }
}

/* --- the shares ------------------------------------------------------------------ */

struct counts {
    uint32_t samples, radio, hfxo, linked;
    uint64_t cycles, busy; // the CPU's: all, and not idle
};

static struct counts all, minute;
static uint32_t last_cycles;
static uint64_t last_idle;

static uint16_t share(uint64_t part, uint64_t whole) { // in hundredths of a percent
    return whole ? (uint16_t)MIN(part * 10000 / whole, 10000) : POWER_PROBE_UNKNOWN;
}

static void cpu_take(void) {
#if IS_ENABLED(CONFIG_SCHED_THREAD_USAGE_ALL)
    k_thread_runtime_stats_t stats;
    if (k_thread_runtime_stats_all_get(&stats) != 0) {
        return;
    }
    const uint32_t now = k_cycle_get_32();
    const uint32_t cycles = now - last_cycles;
    const uint64_t idle = stats.idle_cycles - last_idle;
    last_cycles = now;
    last_idle = stats.idle_cycles;
    const uint64_t busy = idle < cycles ? cycles - idle : 0;
    all.cycles += cycles;
    all.busy += busy;
    minute.cycles += cycles;
    minute.busy += busy;
#endif
}

/* --- the draw from the battery's voltage (as src/dongle_half_drain.c) -------------- */

#define SETTLE_MIN 20 // settling after unplugging (or starting) while it falls SETTLE_FALL_MV in this
#define SETTLE_FALL_MV 8
#define TREND_N (SETTLE_MIN + 1)
#define ROUGH_UNDER_MIN 60 // a limit (<) until the line spans this long

struct fit {
    uint32_t n;
    double t, e, tt, te; // hours and mAh, from the first reading
    double e0;
    uint32_t last_tenths;
};

static struct fit fit;
static bool settling = true;
static uint16_t trend[TREND_N]; // a reading a minute (0.1 mV)
static int trend_at;

static double charge_mah(uint32_t tenths) {
    return battery_curve_percent(tenths) / 100.0 * CONFIG_HALF_BATTERY_MAH;
}

static void drain_take(uint32_t tenths, bool usb) {
    trend[trend_at] = (uint16_t)MIN(tenths, UINT16_MAX);
    const uint16_t before = trend[(trend_at + 1) % TREND_N]; // SETTLE_MIN ago
    trend_at = (trend_at + 1) % TREND_N;
    if (usb || tenths == 0) {
        settling = true;
        fit = (struct fit){0};
        return;
    }
    if (settling) {
        if (before != 0) {
            settling = before >= tenths + SETTLE_FALL_MV * 10;
        }
        fit = (struct fit){0};
    }
    const double e = charge_mah(tenths);
    if (fit.n == 0) {
        fit.e0 = e;
    }
    const double t = fit.n / 60.0; // a reading a minute
    fit.n++;
    fit.t += t;
    fit.e += e - fit.e0;
    fit.tt += t * t;
    fit.te += t * (e - fit.e0);
    fit.last_tenths = tenths;
}

// Hundredths of a mW, or -1 while there is too little.
static int32_t drain_hmw(bool *rough) {
    *rough = settling || fit.n < ROUGH_UNDER_MIN;
    if (fit.n < 10) {
        return -1;
    }
    const double sxx = fit.tt - fit.t * fit.t / fit.n;
    if (sxx <= 0) {
        return -1;
    }
    const double ma = -(fit.te - fit.t * fit.e / fit.n) / sxx;
    return (int32_t)CLAMP(ma * fit.last_tenths / 10000.0 * 100 + 0.5, 0, 99999);
}

/* --- the minute's figures ---------------------------------------------------------- */

// Estimated draw, hundredths of a mW, from shares in hundredths of a percent.
static uint32_t estimate(uint16_t cpu, uint16_t radio, uint16_t hfxo, uint8_t leaks, bool dcdc, uint32_t tenths) {
    uint32_t ma = 0; // hundredths of a mA
    ma += cpu == POWER_PROBE_UNKNOWN ? 0 : cpu * (dcdc ? 33u : 63u) / 1000;
    ma += radio == POWER_PROBE_UNKNOWN ? 0 : radio * (dcdc ? 64u : 130u) / 1000;
    ma += hfxo == POWER_PROBE_UNKNOWN ? 0 : hfxo * 25u / 10000;
    ma += leaks * 25u;
    return ma * tenths / 10000;
}

static void push(uint16_t *h, uint16_t v) {
    memmove(h, h + 1, (HALF_PROBE_HISTORY - 1) * sizeof(*h));
    h[HALF_PROBE_HISTORY - 1] = v;
}

static void publish(bool minute_done) {
    struct link_find link = {0, 0};
    bt_conn_foreach(BT_CONN_TYPE_LE, link_cb, &link);
    const bool cpu_known = IS_ENABLED(CONFIG_SCHED_THREAD_USAGE_ALL);

    struct power_probe v = {
        .flags = flags_now(),
        .interval = link.interval,
        .latency = link.latency,
    };
    const uint16_t cpu[2] = {cpu_known ? share(all.busy, all.cycles) : POWER_PROBE_UNKNOWN,
                             cpu_known ? share(minute.busy, minute.cycles) : POWER_PROBE_UNKNOWN};
    const uint16_t radio[2] = {share(all.radio, all.samples), share(minute.radio, minute.samples)};
    const uint16_t hfxo[2] = {share(all.hfxo, all.samples), share(minute.hfxo, minute.samples)};
    sys_put_le16(cpu[0], v.cpu_all);
    sys_put_le16(radio[0], v.radio_all);
    sys_put_le16(hfxo[0], v.hfxo_all);
    sys_put_le16(cpu[1], v.cpu_minute);
    sys_put_le16(radio[1], v.radio_minute);
    sys_put_le16(hfxo[1], v.hfxo_minute);
    const uint16_t peripherals = enabled_peripherals();
    sys_put_le16(peripherals, v.peripherals);
    uint8_t leak_pins[2];
    pull_leaks(&v.leaks, leak_pins);
    v.leak_pin = leak_pins[0];
    const bool hfclk_run = NRF_CLOCK->HFCLKRUN & CLOCK_HFCLKRUN_STATUS_Msk;
    const uint8_t hf_refs = (uint8_t)MIN(hf_manager()->refs, 255);

    const uint32_t tenths = half_battery_tenths_mv();
    const bool usb = zmk_usb_is_powered();
    if (minute_done) {
        hf_free_left_behind(usb, (uint32_t)atomic_get(&unplugged_ms));
    }
    if (minute_done) {
        drain_take(tenths, usb);
    }
    const bool dcdc = v.flags & POWER_PROBE_DCDC;
    const uint32_t est_all = estimate(cpu[0], radio[0], hfxo[0], v.leaks, dcdc, tenths);
    const uint32_t est_minute = estimate(cpu[1], radio[1], hfxo[1], v.leaks, dcdc, tenths);
    const uint32_t keys_in_minute = minute_done ? (uint32_t)atomic_set(&keys_minute, 0) : 0;

    K_SPINLOCK(&lock) {
        value = v;
        struct half_probe_view *s = &shown;
        s->right = HALF_IS_RIGHT;
        s->uptime_s = k_uptime_get_32() / 1000;
        s->reset_reason = reset_reason;
        s->drops = (uint16_t)MIN(atomic_get(&drops), UINT16_MAX);
        s->linked = share(all.linked, all.samples);
        s->tenths_mv = tenths;
        s->level = zmk_battery_state_of_charge();
        s->capacity_mah = CONFIG_HALF_BATTERY_MAH;
        s->charging = usb;
        s->drain_hmw = drain_hmw(&s->drain_rough);
        s->drain_minutes = (uint16_t)fit.n;
        s->est_hmw[0] = est_all;
        s->est_hmw[1] = est_minute;
        memcpy(s->cpu, cpu, sizeof(cpu));
        memcpy(s->radio, radio, sizeof(radio));
        memcpy(s->hfxo, hfxo, sizeof(hfxo));
        s->interval = link.interval;
        s->latency = link.latency;
        s->keys = (uint32_t)atomic_get(&keys);
        s->turns = (uint32_t)atomic_get(&turns);
        s->keys_minute = (uint16_t)MIN(keys_in_minute, UINT16_MAX);
        s->flags = v.flags;
        s->peripherals = peripherals;
        s->leaks = v.leaks;
        s->leak_pin = v.leak_pin;
        memcpy(s->leak_pins, leak_pins, sizeof(leak_pins));
        s->hfclk_run = hfclk_run;
        s->hf_refs = hf_refs;
        s->hf_freed = hf_freed;
        s->hf_restored = hf_restored;
        s->hf_status = hf_driver_status();
        s->usb_plugs = (uint16_t)MIN(atomic_get(&usb_plugs), UINT16_MAX);
        const uint32_t off_ms = (uint32_t)atomic_get(&unplugged_ms);
        s->unplugged_s = s->usb_plugs && !usb && off_ms ? (k_uptime_get_32() - off_ms) / 1000 : UINT32_MAX;
        if (minute_done) {
            push(s->hist_est, (uint16_t)MIN(est_minute, 0xfffe));
            push(s->hist_radio, radio[1]);
            push(s->hist_cpu, cpu[1]);
            push(s->hist_mv, (uint16_t)((tenths + 5) / 10));
            memmove(s->hist_keys, s->hist_keys + 1, HALF_PROBE_HISTORY - 1);
            s->hist_keys[HALF_PROBE_HISTORY - 1] = (uint8_t)MIN(keys_in_minute, 255);
            s->history += s->history < HALF_PROBE_HISTORY;
        }
    }
    half_status_screen_redraw();
}

/* --- sampling ------------------------------------------------------------------- */

#define MINUTE_MS 60000

static uint32_t minute_from_ms;
static uint32_t rand_state = 0x2545f491;

static void sample_cb(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(sample_work, sample_cb);

static void sample_cb(struct k_work *work) {
    const bool radio = NRF_RADIO->STATE != RADIO_STATE_STATE_Disabled;
    const uint32_t hf = NRF_CLOCK->HFCLKSTAT;
    const bool hfxo = (hf & CLOCK_HFCLKSTAT_STATE_Msk) && (hf & CLOCK_HFCLKSTAT_SRC_Msk);
    const bool linked = atomic_get(&conns) > 0;
    all.samples++;
    all.radio += radio;
    all.hfxo += hfxo;
    all.linked += linked;
    minute.samples++;
    minute.radio += radio;
    minute.hfxo += hfxo;
    minute.linked += linked;

    const uint32_t now = k_uptime_get_32();
    static bool first = true;
    if (first) { // something on the screen before the first minute is up
        first = false;
        publish(false);
    }
    if (now - minute_from_ms >= MINUTE_MS) {
        cpu_take();
        publish(true);
        minute = (struct counts){0};
        minute_from_ms = now;
    }
    rand_state = rand_state * 1664525u + 1013904223u;
    k_work_schedule(&sample_work, K_MSEC(20 + (rand_state >> 16) % 41));
}

static int power_probe_init(void) {
    reset_reason = NRF_POWER->RESETREAS;
    NRF_POWER->RESETREAS = reset_reason; // cleared (by writing its bits), so the next start says its own
    last_cycles = k_cycle_get_32();
#if IS_ENABLED(CONFIG_SCHED_THREAD_USAGE_ALL)
    k_thread_runtime_stats_t stats;
    if (k_thread_runtime_stats_all_get(&stats) == 0) {
        last_idle = stats.idle_cycles;
    }
#endif
    minute_from_ms = k_uptime_get_32();
    for (int i = 0; i < HALF_PROBE_HISTORY; i++) {
        shown.hist_est[i] = shown.hist_radio[i] = shown.hist_cpu[i] = POWER_PROBE_UNKNOWN;
    }
    k_work_schedule(&sample_work, K_MSEC(1000));
    return 0;
}

SYS_INIT(power_probe_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
