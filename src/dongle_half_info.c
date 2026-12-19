/*
 * Prospector dongle: whether each half is on USB power, beyond what ZMK hears.
 * (Also a left half with a nice!view that is the central itself, without
 * the dongle, for its screen: there the right half is "half" 0, ZMK's only
 * peripheral slot.)
 *
 * Each half sets the battery service's Battery Level Status to "charging"
 * while on USB power (src/half_charging.c). Once a half is set up, the
 * dongle reads that characteristic and subscribes to it, so the half sends it
 * again only when it changes, in a connection event it wakes for anyway:
 * nothing is polled. The screens then show a bolt beside that half's level
 * (on a left half's nice!view, in place of the right half's).
 *
 * Keeping out of ZMK's way. ZMK sets each half's link up (finds the split
 * service, subscribes to the keys, the knobs and the battery) with requests
 * made from Bluetooth's receive path, which can't wait for a free ATT
 * request: with none free the subscription fails, and ZMK doesn't try again,
 * so a half whose key subscription failed connects, shows its battery and
 * types nothing. So this starts only once ZMK is done with that half (its
 * first battery reading has come, the last thing ZMK asks for, and two
 * seconds more; or 12 s after it connected, if no reading comes), and has at
 * most one request out at a time, for both halves together: the read, then
 * the subscription.
 *
 * No discovery. The read by UUID gives the value's handle, and the CCC is
 * the attribute after it: Zephyr's battery service (subsys/bluetooth/
 * services/bas/bas.c, on every half) declares the characteristic and then
 * its CCC, and a characteristic is two attributes, its declaration and its
 * value. So the subscription is one write. Letting Zephyr find the CCC
 * instead starts a descriptor discovery, the thing that collided with ZMK's
 * own in zmkfirmware/zmk#3156 and left a half connected but not typing.
 *
 * A request with no answer within REQUEST_TIMEOUT_S leaves that half alone
 * until it next connects (Zephyr owns the request's parameters until it
 * answers or the link goes, so they can't be used again before), and the
 * other half's goes on. Where each half got to stays on the Debug screen
 * (dongle_half_info_progress), so a half that never shows a bolt says why.
 *
 * Then, in the same queue, one read of which build the half runs
 * (src/half_build.c), once a connection, for the Debug screen; it also says
 * which board and side the half is, for the shared dongle
 * (src/shared_dongle.c).
 *
 * Kept per ZMK peripheral slot ("half" in the code below is a slot): up to
 * eight on the shared dongle. What the screens ask for (the functions in
 * dongle_half_info.h) is by half of the board in use, through
 * shared_dongle_slot().
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/bluetooth/att.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zephyr/logging/log.h>

#include <zmk/ble.h>
#include <zmk/event_manager.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/split/central.h>

#include "dongle_half_info.h"
#include "half_build.h"
#include "half_status.h"
#include "shared_dongle.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

// Battery Level Status: flags (1 byte), then power state (2, little endian),
// whose bits 5-6 are the charge state (Bluetooth's GATT Specification
// Supplement; Zephyr's subsys/bluetooth/services/bas/bas_bls.c).
#define POWER_STATE_CHARGE_SHIFT 5
#define POWER_STATE_CHARGE_MASK (BIT_MASK(2) << POWER_STATE_CHARGE_SHIFT)
#define CHARGE_STATE_CHARGING 1
// Bits 12-14, the charging fault reason: a half sets "other" (bit 14) while
// its 32 MHz crystal is held on for good (src/crystal.c).
#define POWER_STATE_FAULT_CRYSTAL BIT(14)
// Flags bit 0: an Identifier follows the power state (2, little endian):
// the half's battery in tenths of a millivolt (src/half_charging.c), or in
// whole millivolts from older halves (under 10000).
#define FLAG_IDENTIFIER BIT(0)

#define READY_AFTER_BATTERY_S 2 // after ZMK's first battery reading of the half
#define READY_AT_MOST_S 12      // after the half connected, reading or not
#define RETRY_S 5               // a failed read or subscription, again after this
#define RETRIES 5
#define REQUEST_TIMEOUT_S 10 // a request with no answer by then: that half is left alone

// Where a half has got to (the Debug screen shows it).
enum stage {
    NOT_CONNECTED,
    WAITING,     // for ZMK to finish with the half
    QUEUED,      // ready, behind the other half's request, or waiting to retry
    READING,     // the read is out
    SUBSCRIBING, // the subscription (one write to the CCC) is out
    SUBSCRIBED,  // done: the half sends changes
    NOT_FOUND,   // done: the half has no Battery Level Status (older firmware)
    FAILED,      // done: RETRIES tries failed, the last error kept
    TIMED_OUT,   // done: a request had no answer
};

struct half {
    struct bt_gatt_read_params read;
    struct bt_gatt_subscribe_params sub;
    struct bt_gatt_read_params build_read;
};

// ZMK's peripheral slots (half_of): the arrays below.
#define SLOTS ZMK_SPLIT_CENTRAL_PERIPHERAL_COUNT
BUILD_ASSERT(SLOTS <= 32, "a bit per slot");

static struct half halves[SLOTS];
static struct k_spinlock lock;
static struct bt_conn *conns[SLOTS]; // a reference to each half's link, under lock
static atomic_t stage[SLOTS];
static atomic_t tries[SLOTS];
static atomic_t last_err[SLOTS];   // ATT error, or 0x80 | errno; 0 for none
static atomic_t not_before[SLOTS]; // uptime ms: a retry waits until then
static atomic_t charging;          // bit per half
static atomic_t crystal;           // bit per half: its crystal held on
static atomic_t tenths_mv[SLOTS]; // the half's battery, as last heard; 0 when not known
#define IDLE (-1)
#define BUILD_READ SLOTS // added to a half in inflight: the request out is its build's read
static atomic_t inflight = ATOMIC_INIT(IDLE); // the half whose request is out, or IDLE

/* Which build each half runs (src/half_build.c), read once it is set up (its
 * charging state done, however that went), one try a connection. */
static const struct bt_uuid_128 build_uuid = BT_UUID_INIT_128(HALF_BUILD_VALUE_UUID);
static atomic_t build[SLOTS]; // DONGLE_HALF_BUILD_UNKNOWN from the start (dongle_half_info_init)
static atomic_t build_asked; // bit per half: its build's read has been sent this connection

bool dongle_slot_charging(int slot) {
    return slot >= 0 && slot < SLOTS && atomic_test_bit(&charging, slot);
}

bool dongle_half_charging(int half) { return dongle_slot_charging(shared_dongle_slot(half)); }

bool dongle_half_crystal_stuck(int half) {
    const int slot = shared_dongle_slot(half);
    return slot >= 0 && slot < SLOTS && atomic_test_bit(&crystal, slot);
}

int32_t dongle_half_build(int half) {
    const int slot = shared_dongle_slot(half);
    return slot >= 0 && slot < SLOTS ? (int32_t)atomic_get(&build[slot]) : DONGLE_HALF_BUILD_UNKNOWN;
}

uint32_t dongle_half_tenths_mv(int half) {
    const int slot = shared_dongle_slot(half);
    return slot >= 0 && slot < SLOTS ? (uint32_t)atomic_get(&tenths_mv[slot]) : 0;
}

uint16_t dongle_half_millivolts(int half) {
    return (uint16_t)((dongle_half_tenths_mv(half) + 5) / 10);
}

void dongle_half_info_progress(int half, char code[3], uint8_t *err) {
    static const char codes[][3] = {
        [NOT_CONNECTED] = "", [WAITING] = "WT",    [QUEUED] = "Q",   [READING] = "R",
        [SUBSCRIBING] = "S",  [SUBSCRIBED] = "OK", [NOT_FOUND] = "NF", [FAILED] = "E", [TIMED_OUT] = "TO",
    };
    code[0] = code[1] = code[2] = '\0';
    *err = 0;
    half = shared_dongle_slot(half);
    if (half < 0 || half >= SLOTS) {
        return;
    }
    const atomic_val_t s = atomic_get(&stage[half]);
    if (s < 0 || s >= (atomic_val_t)ARRAY_SIZE(codes)) {
        return;
    }
    memcpy(code, codes[s], 3);
    if (s == QUEUED || s == READING || s == SUBSCRIBING) {
        code[1] = (char)('1' + MIN(atomic_get(&tries[half]), 8)); // the try, 1 on
    }
    *err = (uint8_t)atomic_get(&last_err[half]);
}

bool dongle_slot_info_set_up(int slot) {
    if (slot < 0 || slot >= SLOTS) {
        return false;
    }
    const atomic_val_t s = atomic_get(&stage[slot]);
    return s != NOT_CONNECTED && s != WAITING;
}

bool dongle_half_info_set_up(int half) { return dongle_slot_info_set_up(shared_dongle_slot(half)); }

bool dongle_half_info_quiet(void) {
    for (int half = 0; half < SLOTS; half++) {
        const atomic_val_t s = atomic_get(&stage[half]);
        if (s == WAITING || s == QUEUED || s == READING || s == SUBSCRIBING) {
            return false;
        }
        if (s != NOT_CONNECTED && !atomic_test_bit(&build_asked, half)) {
            return false; // its build still to read
        }
    }
    return atomic_get(&inflight) == IDLE;
}

struct bt_conn *dongle_half_info_conn(int half) {
    struct bt_conn *conn = NULL;
    half = shared_dongle_slot(half);
    if (half >= 0 && half < SLOTS) {
        K_SPINLOCK(&lock) {
            conn = conns[half] != NULL ? bt_conn_ref(conns[half]) : NULL;
        }
    }
    return conn;
}

static void note_err(int half, int err) {
    if (err != 0) {
        atomic_set(&last_err[half], err < 0 ? 0x80 | MIN(-err, 0x7f) : MIN(err, 0x7f));
    }
}

// Which half a connection is: the slot ZMK keeps its address in.
static int half_of(struct bt_conn *conn) {
    struct bt_conn_info info;
    if (bt_conn_get_info(conn, &info) != 0 || info.type != BT_CONN_TYPE_LE ||
        info.role != BT_CONN_ROLE_CENTRAL) {
        return -1;
    }
    const int slot = shared_dongle_slot_of_addr(bt_conn_get_dst(conn));
    return slot >= 0 && slot < SLOTS ? slot : -1;
}

// Which half a read or subscription belongs to.
static int half_for(const void *params) {
    for (int h = 0; h < SLOTS; h++) {
        if (params == &halves[h].read || params == &halves[h].sub) {
            return h;
        }
    }
    return -1;
}

/* --- the one request out at a time ------------------------------------------- */

static void step_cb(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(step_work, step_cb);
static void timeout_cb(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(timeout_work, timeout_cb);

static void step_soon(void) { k_work_reschedule(&step_work, K_NO_WAIT); }

// The request out for `half` is over: done (in `final`), or to be tried again.
static void finish(int half, enum stage final, bool retry) {
    if (!atomic_cas(&inflight, half, IDLE)) {
        return; // not the one out (its half disconnected, or it timed out)
    }
    k_work_cancel_delayable(&timeout_work);
    if (retry && atomic_inc(&tries[half]) + 1 < RETRIES) {
        atomic_set(&not_before[half], (atomic_val_t)(k_uptime_get_32() + RETRY_S * 1000));
        atomic_set(&stage[half], QUEUED);
    } else {
        atomic_set(&stage[half], retry ? FAILED : final);
    }
    step_soon();
}

// The one out has had no answer: leave its half alone until it reconnects.
static void timeout_cb(struct k_work *work) {
    const atomic_val_t half = atomic_get(&inflight);
    if (half == IDLE || !atomic_cas(&inflight, half, IDLE)) {
        return;
    }
    if (half >= BUILD_READ) {
        // the build's read: left unknown. Zephyr still owns its parameters
        // until the link goes, and it is asked once a connection anyway.
        step_soon();
        return;
    }
    atomic_set(&stage[half], TIMED_OUT);
    LOG_WRN("half %d: no answer about charging", (int)half);
    step_soon();
}

// A half's charging state has changed: what shows it elsewhere hears at once.
static void charging_changed(void) {
#if IS_ENABLED(CONFIG_WATERFOWL_DONGLE_HALF_STATUS)
    dongle_half_status_send_soon(); // the dongle: to the other half's nice!view
#endif
#if IS_ENABLED(CONFIG_WATERFOWL_HALF_STATUS_SCREEN)
    half_status_screen_redraw(); // a left half on its own: its own nice!view
#endif
}

// A value, read or notified; NULL when there is none.
static void take(int half, const void *data, uint16_t length) {
    bool on = false;
    bool stuck = false;
    if (data != NULL && length >= 3) {
        const uint16_t power = sys_get_le16((const uint8_t *)data + 1);
        on = FIELD_GET(POWER_STATE_CHARGE_MASK, power) == CHARGE_STATE_CHARGING;
        stuck = power & POWER_STATE_FAULT_CRYSTAL;
        if (length >= 5 && (((const uint8_t *)data)[0] & FLAG_IDENTIFIER)) {
            const uint16_t v = sys_get_le16((const uint8_t *)data + 3);
            atomic_set(&tenths_mv[half], v >= 10000 ? v : v * 10);
        }
    }
    atomic_set_bit_to(&crystal, half, stuck);
    const bool was = atomic_test_bit(&charging, half);
    atomic_set_bit_to(&charging, half, on);
    if (was != on) {
        charging_changed();
    }
}

static uint8_t notify_cb(struct bt_conn *conn, struct bt_gatt_subscribe_params *params,
                         const void *data, uint16_t length) {
    const int half = half_for(params);
    if (half < 0) {
        return BT_GATT_ITER_STOP;
    }
    if (data == NULL) {
        // not subscribed (writing the CCC failed), or no longer: the link
        // has gone (the subscription is volatile)
        params->value_handle = 0;
        if (atomic_get(&inflight) == half) {
            note_err(half, -ENOENT);
            finish(half, FAILED, true);
        }
        return BT_GATT_ITER_STOP;
    }
    take(half, data, length);
    return BT_GATT_ITER_CONTINUE;
}

// The CCC written (or not).
static void subscribed_cb(struct bt_conn *conn, uint8_t err, struct bt_gatt_subscribe_params *params) {
    const int half = half_for(params);
    if (half < 0) {
        return;
    }
    note_err(half, err);
    finish(half, SUBSCRIBED, err != 0);
}

static void subscribe(struct bt_conn *conn, int half, uint16_t value_handle) {
    struct half *h = &halves[half];
    memset(&h->sub, 0, sizeof(h->sub));
    h->sub.notify = notify_cb;
    h->sub.subscribe = subscribed_cb;
    h->sub.value = BT_GATT_CCC_NOTIFY;
    h->sub.value_handle = value_handle;
    h->sub.ccc_handle = value_handle + 1; // the attribute after the value (see the top)
    atomic_set_bit(h->sub.flags, BT_GATT_SUBSCRIBE_FLAG_VOLATILE); // gone with the link
    atomic_set(&stage[half], SUBSCRIBING);
    k_work_reschedule(&timeout_work, K_SECONDS(REQUEST_TIMEOUT_S)); // a new request: its own time
    const int err = bt_gatt_subscribe(conn, &h->sub);
    if (err == -EALREADY) {
        finish(half, SUBSCRIBED, false);
    } else if (err) {
        note_err(half, err);
        finish(half, FAILED, true);
    }
    // else subscribed_cb says how the write went
}

// Called once: with the value (and its handle in by_uuid), or with no data
// after an error. Zephyr only calls again after a value if asked to go on.
static uint8_t read_cb(struct bt_conn *conn, uint8_t err, struct bt_gatt_read_params *params,
                       const void *data, uint16_t length) {
    const int half = half_for(params);
    if (half < 0 || atomic_get(&inflight) != half) {
        return BT_GATT_ITER_STOP;
    }
    if (err == BT_ATT_ERR_ATTRIBUTE_NOT_FOUND || (!err && data == NULL)) {
        finish(half, NOT_FOUND, false); // older firmware
        return BT_GATT_ITER_STOP;
    }
    if (err) {
        note_err(half, err);
        finish(half, FAILED, true);
        return BT_GATT_ITER_STOP;
    }
    take(half, data, length);
    subscribe(conn, half, params->by_uuid.start_handle);
    return BT_GATT_ITER_STOP;
}

static uint8_t build_read_cb(struct bt_conn *conn, uint8_t err, struct bt_gatt_read_params *params,
                             const void *data, uint16_t length) {
    const int half = CONTAINER_OF(params, struct half, build_read) - halves;
    if (!atomic_cas(&inflight, BUILD_READ + half, IDLE)) {
        return BT_GATT_ITER_STOP; // timed out, or its half went
    }
    k_work_cancel_delayable(&timeout_work);
    if (!err && data != NULL && length >= 2) {
        atomic_set(&build[half], sys_get_le16(data));
        if (length >= 4) {
            // and which board and side it is
            shared_dongle_identify(half, ((const uint8_t *)data)[2], ((const uint8_t *)data)[3]);
        }
    } else {
        atomic_set(&build[half], err == BT_ATT_ERR_ATTRIBUTE_NOT_FOUND || (!err && data == NULL)
                                     ? DONGLE_HALF_BUILD_NONE // firmware from before it
                                     : DONGLE_HALF_BUILD_UNKNOWN);
    }
    step_soon();
    return BT_GATT_ITER_STOP;
}

// Read a set-up half's build, if one is still to read: true if a request went out.
static bool read_a_build(void) {
    for (int half = 0; half < SLOTS; half++) {
        const atomic_val_t s = atomic_get(&stage[half]);
        if (s != SUBSCRIBED && s != NOT_FOUND && s != FAILED && s != TIMED_OUT) {
            continue;
        }
        if (atomic_test_and_set_bit(&build_asked, half)) {
            continue;
        }
        struct bt_conn *conn = NULL;
        K_SPINLOCK(&lock) {
            conn = conns[half] != NULL ? bt_conn_ref(conns[half]) : NULL;
        }
        if (conn == NULL) {
            continue;
        }
        struct bt_gatt_read_params *p = &halves[half].build_read;
        memset(p, 0, sizeof(*p));
        p->func = build_read_cb;
        p->handle_count = 0; // read by UUID
        p->by_uuid.uuid = &build_uuid.uuid;
        p->by_uuid.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
        p->by_uuid.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
        atomic_set(&inflight, BUILD_READ + half);
        k_work_reschedule(&timeout_work, K_SECONDS(REQUEST_TIMEOUT_S));
        const int err = bt_gatt_read(conn, p);
        bt_conn_unref(conn);
        if (err) {
            atomic_set(&inflight, IDLE);
            k_work_cancel_delayable(&timeout_work);
            continue;
        }
        return true;
    }
    return false;
}

// On the system work queue: send the next request, if none is out.
static void step_cb(struct k_work *work) {
    if (atomic_get(&inflight) != IDLE) {
        return; // its end steps again
    }
    int32_t wait_ms = 0; // until a half waiting for a retry may go
    for (int half = 0; half < SLOTS; half++) {
        if (atomic_get(&stage[half]) != QUEUED) {
            continue;
        }
        const int32_t wait = (int32_t)((uint32_t)atomic_get(&not_before[half]) - k_uptime_get_32());
        if (wait > 0) {
            wait_ms = wait_ms == 0 ? wait : MIN(wait_ms, wait);
            continue;
        }
        struct bt_conn *conn = NULL;
        K_SPINLOCK(&lock) {
            conn = conns[half] != NULL ? bt_conn_ref(conns[half]) : NULL;
        }
        if (conn == NULL) {
            continue;
        }
        struct bt_gatt_read_params *p = &halves[half].read;
        memset(p, 0, sizeof(*p));
        p->func = read_cb;
        p->handle_count = 0; // read by UUID
        p->by_uuid.uuid = BT_UUID_BAS_BATTERY_LEVEL_STATUS;
        p->by_uuid.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
        p->by_uuid.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
        atomic_set(&inflight, half);
        atomic_set(&stage[half], READING);
        k_work_reschedule(&timeout_work, K_SECONDS(REQUEST_TIMEOUT_S));
        const int err = bt_gatt_read(conn, p);
        bt_conn_unref(conn);
        if (err) {
            note_err(half, err);
            finish(half, FAILED, true);
        }
        return; // one at a time
    }
    if (read_a_build()) {
        return; // one at a time
    }
    if (wait_ms > 0) {
        k_work_schedule(&step_work, K_MSEC(wait_ms));
    }
}

/* --- when to start: once ZMK is done with the half ----------------------------- */

static struct k_work_delayable ready_work[SLOTS];

static void ready_cb(struct k_work *work) {
    const int half = k_work_delayable_from_work(work) - ready_work;
    if (atomic_cas(&stage[half], WAITING, QUEUED)) {
        atomic_clear(&tries[half]);
        atomic_clear(&not_before[half]);
        step_soon();
#if IS_ENABLED(CONFIG_WATERFOWL_DONGLE_HALF_STATUS)
        dongle_half_status_send_soon(); // held back from it until now
#endif
    }
}

static int half_info_listener(const zmk_event_t *eh) {
    const struct zmk_peripheral_battery_state_changed *ev = as_zmk_peripheral_battery_state_changed(eh);
    if (ev == NULL || ev->source >= SLOTS) {
        return ZMK_EV_EVENT_BUBBLE;
    }
    // ZMK's first reading of a half: it is done with it. ZMK's source and
    // our half both come from ZMK's peripheral slots, so they agree; if they
    // ever didn't, READY_AT_MOST_S still starts the other.
    if (atomic_get(&stage[ev->source]) == WAITING) {
        k_work_reschedule(&ready_work[ev->source], K_SECONDS(READY_AFTER_BATTERY_S));
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(dongle_half_info, half_info_listener);
ZMK_SUBSCRIPTION(dongle_half_info, zmk_peripheral_battery_state_changed);

static void connected(struct bt_conn *conn, uint8_t err) {
    const int half = err ? -1 : half_of(conn);
    if (half < 0) {
        return;
    }
    K_SPINLOCK(&lock) {
        if (conns[half] != NULL) {
            bt_conn_unref(conns[half]);
        }
        conns[half] = bt_conn_ref(conn);
    }
    atomic_clear(&last_err[half]);
    atomic_clear_bit(&build_asked, half);
    atomic_set(&stage[half], WAITING);
    k_work_reschedule(&ready_work[half], K_SECONDS(READY_AT_MOST_S));
}

static void disconnected(struct bt_conn *conn, uint8_t reason) {
    int half = -1;
    K_SPINLOCK(&lock) {
        for (int h = 0; h < SLOTS; h++) {
            if (conns[h] == conn) {
                bt_conn_unref(conns[h]);
                conns[h] = NULL;
                half = h;
            }
        }
    }
    if (half < 0) {
        return;
    }
    k_work_cancel_delayable(&ready_work[half]);
    atomic_set(&stage[half], NOT_CONNECTED);
    atomic_clear(&tenths_mv[half]);
    atomic_clear_bit(&crystal, half);
    atomic_set_bit(&build_asked, half); // nothing to read until it is back
    if (atomic_test_and_clear_bit(&charging, half)) {
        charging_changed();
    }
    // a request out to it won't be answered: let the other half's go
    if (atomic_cas(&inflight, half, IDLE) || atomic_cas(&inflight, BUILD_READ + half, IDLE)) {
        k_work_cancel_delayable(&timeout_work);
    }
    step_soon();
}

BT_CONN_CB_DEFINE(dongle_half_info_cb) = {
    .connected = connected,
    .disconnected = disconnected,
};

static int dongle_half_info_init(void) {
    for (int half = 0; half < SLOTS; half++) {
        k_work_init_delayable(&ready_work[half], ready_cb);
        atomic_set(&build[half], DONGLE_HALF_BUILD_UNKNOWN);
    }
    return 0;
}

SYS_INIT(dongle_half_info_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
