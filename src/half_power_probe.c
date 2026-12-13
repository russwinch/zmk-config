/*
 * A half's power probe (HALF_POWER_PROBE): what keeps it awake, for the
 * dongle to read and show (src/dongle_power_probe.c). For profiling only:
 * it wakes the half about 25 times a second to sample, a few microamps.
 *
 * Sampled at random moments (20-60 ms apart, so as not to beat with the
 * radio's connection events): whether the radio is on (any state but
 * disabled, ramping up included) and whether the crystal clock (HFXO) is
 * running. The share of samples each was on is the share of the time.
 * The CPU's share is Zephyr's thread usage: all but the idle thread's time.
 * Interrupts that run while idle (the radio's) count as idle, so it is low
 * by those.
 *
 * And as it is now: the link's interval and peripheral latency, as the
 * dongle set them; which peripherals are switched on; the regulators;
 * whether VCC (P0.13, the external power) is on; and the pins whose pull
 * resistor is fighting what they read (pulled up but low, or down but
 * high), each ~0.25 mA through the nRF's ~13 kOhm.
 *
 * All in one characteristic of a service of its own, 19 bytes (fits a read
 * by UUID at the smallest MTU), updated once a minute.
 */

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <nrfx.h>

#include "power_probe.h"

static struct power_probe value; // under lock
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

/* --- sampling ------------------------------------------------------------------ */

#define MINUTE_MS 60000

struct counts {
    uint32_t samples, radio, hfxo;
    uint64_t cycles, busy; // the CPU's: all, and not idle
};

static struct counts all, minute;
static uint32_t minute_from_ms;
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
static void pull_leaks(uint8_t *count, uint8_t *first) {
    NRF_GPIO_Type *const ports[] = {
        NRF_P0,
#if defined(NRF52840_XXAA)
        NRF_P1,
#endif
    };
    static const uint8_t pins[] = {32, 16};
    *count = 0;
    *first = POWER_PROBE_NO_PIN;
    for (size_t p = 0; p < ARRAY_SIZE(ports); p++) {
        const uint32_t in = ports[p]->IN;
        for (int i = 0; i < pins[p]; i++) {
            const uint32_t cnf = ports[p]->PIN_CNF[i];
            const bool input = (cnf & GPIO_PIN_CNF_DIR_Msk) == 0 &&
                               ((cnf & GPIO_PIN_CNF_INPUT_Msk) >> GPIO_PIN_CNF_INPUT_Pos) == GPIO_PIN_CNF_INPUT_Connect;
            const uint32_t pull = (cnf & GPIO_PIN_CNF_PULL_Msk) >> GPIO_PIN_CNF_PULL_Pos;
            const bool high = in & BIT(i);
            if (input && ((pull == GPIO_PIN_CNF_PULL_Pullup && !high) || (pull == GPIO_PIN_CNF_PULL_Pulldown && high))) {
                if (*count == 0) {
                    *first = (uint8_t)(p * 32 + i);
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

static void publish(void) {
    struct link_find link = {0, 0};
    bt_conn_foreach(BT_CONN_TYPE_LE, link_cb, &link);
    struct power_probe v = {
        .flags = flags_now(),
        .interval = link.interval,
        .latency = link.latency,
    };
    const bool cpu = IS_ENABLED(CONFIG_SCHED_THREAD_USAGE_ALL);
    sys_put_le16(cpu ? share(all.busy, all.cycles) : POWER_PROBE_UNKNOWN, v.cpu_all);
    sys_put_le16(share(all.radio, all.samples), v.radio_all);
    sys_put_le16(share(all.hfxo, all.samples), v.hfxo_all);
    sys_put_le16(cpu ? share(minute.busy, minute.cycles) : POWER_PROBE_UNKNOWN, v.cpu_minute);
    sys_put_le16(share(minute.radio, minute.samples), v.radio_minute);
    sys_put_le16(share(minute.hfxo, minute.samples), v.hfxo_minute);
    sys_put_le16(enabled_peripherals(), v.peripherals);
    pull_leaks(&v.leaks, &v.leak_pin);
    K_SPINLOCK(&lock) { value = v; }
}

static void sample_cb(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(sample_work, sample_cb);

static uint32_t rand_state = 0x2545f491;

static void sample_cb(struct k_work *work) {
    const bool radio = NRF_RADIO->STATE != RADIO_STATE_STATE_Disabled;
    const uint32_t hf = NRF_CLOCK->HFCLKSTAT;
    const bool hfxo = (hf & CLOCK_HFCLKSTAT_STATE_Msk) && (hf & CLOCK_HFCLKSTAT_SRC_Msk);
    all.samples++;
    all.radio += radio;
    all.hfxo += hfxo;
    minute.samples++;
    minute.radio += radio;
    minute.hfxo += hfxo;

    const uint32_t now = k_uptime_get_32();
    if (now - minute_from_ms >= MINUTE_MS) {
        cpu_take();
        publish();
        minute = (struct counts){0};
        minute_from_ms = now;
    }
    rand_state = rand_state * 1664525u + 1013904223u;
    k_work_schedule(&sample_work, K_MSEC(20 + (rand_state >> 16) % 41));
}

static int power_probe_init(void) {
    last_cycles = k_cycle_get_32();
#if IS_ENABLED(CONFIG_SCHED_THREAD_USAGE_ALL)
    k_thread_runtime_stats_t stats;
    if (k_thread_runtime_stats_all_get(&stats) == 0) {
        last_idle = stats.idle_cycles;
    }
#endif
    minute_from_ms = k_uptime_get_32();
    publish();
    k_work_schedule(&sample_work, K_MSEC(1000));
    return 0;
}

SYS_INIT(power_probe_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
