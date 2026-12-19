/*
 * One dongle for every board (CONFIG_SHARED_DONGLE): the split central for
 * up to ZMK_SPLIT_BLE_CENTRAL_PERIPHERALS halves, whichever boards they are.
 *
 * Slots. ZMK keeps each half's address in a peripheral slot of its own
 * (settings ble/peripheral_addresses/<n>), and the slot is the source of
 * every event from that half, for good. What ZMK doesn't know is which
 * board and side a slot is: each half says so in the value it already had
 * for its build (src/half_build.c), read once a connection by
 * src/dongle_half_info.c, and it is kept here, saved (sdongle/ids), so a
 * half that connects again is known before it is read.
 *
 * The board in use is the last one typed on (or the one connected, when
 * the one in use isn't). The screens show its halves (shared_dongle_slot,
 * shared_dongle_half); typing never waits on any of this.
 *
 * Keys. Each half sends its own board's key positions and encoder numbers.
 * ZMK's handler for a half's events is wrapped at link time
 * (CMakeLists.txt) to move them onto the dongle's one keymap
 * (config/shared_dongle.keymap: the 34 core keys, then the Aurora's eight
 * more), by the slot's board (canonical_position, canonical_sensor). The
 * Urchin's and the Forager's are the keymap's own, the Aurora's come from
 * its layout's CORNE macro; the Waterfowl's table is still to come, so its
 * extra keys and encoders aren't right yet. The screens go by the board in
 * use's own numbers (shared_dongle_local_position).
 *
 * Pairing. zmk_ble_put_peripheral_addr, where ZMK takes a slot for a half it
 * has found, is wrapped too: an address the dongle has no bond with gets a
 * slot only while the pairing window is open (the Pair key, &sd_pair, for
 * CONFIG_SHARED_DONGLE_PAIR_WINDOW_S), at most two of them a window (one
 * board), and the window shuts once both have paired. Nothing is evicted:
 * a full table refuses. A half that was reset comes back with no keys
 * (Bluetooth's "PIN or key missing"); while the window is open the dongle
 * forgets its bond, keeping its slot, so it pairs again on its next try.
 * Outside the window it is left alone (anyone could copy a half's address).
 *
 * The dongle/Bluetooth switch (zmk-dual-mode). Its &dual_mode on the dongle
 * goes to the board it was pressed on only (dual_mode_same_board). On a
 * board with the switch (its halves say so), the left half decides where
 * the board is: the dongle takes its right half only while its left half is
 * connected to it, and lets go of the right half when the left half goes
 * (dual_mode_let_go too, straight after the switch). So the right half joins
 * the left half wherever that is: after a switch, after sleep, after the
 * left half was started on Bluetooth with its override key, with the dongle
 * on or not; with no pause, and nothing for the dongle to remember.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/logging/log.h>

#include <zmk/ble.h>
#include <zmk/event_manager.h>
#include <zmk/events/split_central_status_changed.h>
#include <zmk/split/central.h>
#include <zmk/split/transport/central.h>

#include "half_build.h"
#include "half_status.h"
#include "../config/splitkb_aurora_corne_layout.h"
#include "shared_dongle.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define SLOTS ZMK_SPLIT_CENTRAL_PERIPHERAL_COUNT
BUILD_ASSERT(SLOTS <= 32, "a bit per slot");

int __real_zmk_ble_put_peripheral_addr(const bt_addr_le_t *addr);
int __real_zmk_split_transport_central_peripheral_event_handler(
    const struct zmk_split_transport_central *transport, uint8_t source,
    struct zmk_split_transport_peripheral_event ev);

/* --- which slot is which board's which half ----------------------------------- */

struct slot_id {
    uint8_t board; // HALF_BOARD_*, HALF_BOARD_UNKNOWN until the half has said
    uint8_t side;  // 0 left, 1 right; | HALF_SIDE_SWITCHES: the board has the dongle/Bluetooth switch
};

#define SIDE(id) ((id).side & 1)
#define SWITCHES(id) (((id).side & HALF_SIDE_SWITCHES) != 0)

static struct slot_id ids[SLOTS]; // under lock; saved as sdongle/ids
static struct k_spinlock lock;
static atomic_t board_in_use; // HALF_BOARD_*
static atomic_t connected;    // bit per slot

static void save_cb(struct k_work *work) {
    struct slot_id copy[SLOTS];
    K_SPINLOCK(&lock) { memcpy(copy, ids, sizeof(copy)); }
    settings_save_one("sdongle/ids", copy, sizeof(copy));
}

static K_WORK_DELAYABLE_DEFINE(save_work, save_cb);

static int ids_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg) {
    if (strcmp(name, "ids") != 0) {
        return -ENOENT;
    }
    struct slot_id loaded[SLOTS] = {0};
    const ssize_t got = read_cb(cb_arg, loaded, MIN(len, sizeof(loaded)));
    if (got < 0) {
        return (int)got;
    }
    K_SPINLOCK(&lock) { memcpy(ids, loaded, sizeof(ids)); }
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(shared_dongle, "sdongle", NULL, ids_set, NULL, NULL);

static struct slot_id id_of(int slot) {
    struct slot_id id = {0};
    if (slot >= 0 && slot < SLOTS) {
        K_SPINLOCK(&lock) { id = ids[slot]; }
    }
    return id;
}

static bool board_connected(int board) {
    for (int slot = 0; slot < SLOTS; slot++) {
        if (atomic_test_bit(&connected, slot) && id_of(slot).board == board) {
            return true;
        }
    }
    return false;
}

// A board's left half is connected to the dongle.
static bool left_connected(int board) {
    for (int slot = 0; slot < SLOTS; slot++) {
        const struct slot_id id = id_of(slot);
        if (atomic_test_bit(&connected, slot) && id.board == board && SIDE(id) == 0) {
            return true;
        }
    }
    return false;
}

static void use_board(int board) {
    if (board != HALF_BOARD_UNKNOWN && atomic_set(&board_in_use, board) != board) {
        LOG_INF("shared dongle: board %d in use", board);
    }
}

// The board in use has no half connected: take a connected one's.
static void use_a_connected_board(void) {
    const int in_use = (int)atomic_get(&board_in_use);
    if (in_use != HALF_BOARD_UNKNOWN && board_connected(in_use)) {
        return;
    }
    for (int slot = 0; slot < SLOTS; slot++) {
        const int board = id_of(slot).board;
        if (atomic_test_bit(&connected, slot) && board != HALF_BOARD_UNKNOWN) {
            use_board(board);
            return;
        }
    }
}

int shared_dongle_board(void) { return (int)atomic_get(&board_in_use); }

int shared_dongle_slot(int half) {
    if (half < 0 || half > 1) {
        return -1;
    }
    const int board = shared_dongle_board();
    if (board == HALF_BOARD_UNKNOWN) {
        return half < SLOTS ? half : -1;
    }
    int found = -1;
    for (int slot = 0; slot < SLOTS; slot++) {
        const struct slot_id id = id_of(slot);
        if (id.board == board && SIDE(id) == half) {
            if (atomic_test_bit(&connected, slot)) {
                return slot; // a connected one before one that isn't
            }
            found = found < 0 ? slot : found;
        }
    }
    return found;
}

int shared_dongle_half(int slot) {
    if (slot < 0 || slot >= SLOTS) {
        return -1;
    }
    const int board = shared_dongle_board();
    if (board == HALF_BOARD_UNKNOWN) {
        return slot < 2 ? slot : -1;
    }
    const struct slot_id id = id_of(slot);
    return id.board == board ? SIDE(id) : -1;
}

int shared_dongle_slot_board(int slot) { return id_of(slot).board; }

int shared_dongle_slot_side(int slot) { return SIDE(id_of(slot)); }

int shared_dongle_partner(int slot) {
    const struct slot_id id = id_of(slot);
    if (id.board == HALF_BOARD_UNKNOWN) {
        return slot >= 0 && slot < 2 ? slot ^ 1 : -1;
    }
    for (int other = 0; other < SLOTS; other++) {
        const struct slot_id o = id_of(other);
        if (other != slot && o.board == id.board && SIDE(o) != SIDE(id)) {
            return other;
        }
    }
    return -1;
}

void shared_dongle_identify(int slot, uint8_t board, uint8_t side) {
    if (slot < 0 || slot >= SLOTS || board == HALF_BOARD_UNKNOWN || board >= HALF_BOARDS ||
        (side & ~(1 | HALF_SIDE_SWITCHES)) != 0) {
        return;
    }
    bool changed = false;
    K_SPINLOCK(&lock) {
        changed = ids[slot].board != board || ids[slot].side != side;
        ids[slot] = (struct slot_id){.board = board, .side = side};
    }
    if (changed) {
        LOG_INF("shared dongle: slot %d is board %d's %s half", slot, board, side & 1 ? "right" : "left");
        k_work_reschedule(&save_work, K_SECONDS(1));
#if IS_ENABLED(CONFIG_WATERFOWL_DONGLE_HALF_STATUS)
        dongle_half_status_send_soon(); // its nice!view, now it is known to have one
#endif
    }
    use_a_connected_board();
}

static void let_go_of_right_halves(int board);

static int status_listener(const zmk_event_t *eh) {
    const struct zmk_split_central_status_changed *ev = as_zmk_split_central_status_changed(eh);
    if (ev == NULL || ev->slot >= SLOTS) {
        return ZMK_EV_EVENT_BUBBLE;
    }
    atomic_set_bit_to(&connected, ev->slot, ev->connected);
    const struct slot_id id = id_of(ev->slot);
    if (!ev->connected && SWITCHES(id) && SIDE(id) == 0) {
        let_go_of_right_halves(id.board); // they go where the left half has gone
    }
    use_a_connected_board();
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(shared_dongle, status_listener);
ZMK_SUBSCRIPTION(shared_dongle, zmk_split_central_status_changed);

/* --- keys: each board's onto the one keymap ------------------------------------ */

// The Aurora's 42 positions on the dongle's keymap: CORNE() with each of
// its arguments' place in config/shared_dongle.keymap (the core keys 0-33,
// then the outer columns and the thumbs' outer keys, 34-41).
#define AT(n) n,
static const uint8_t corne_positions[] = {CORNE(AT(34), AT(35), AT(36), AT(37), AT(38), AT(39), AT(40), AT(41),
    AT(0), AT(1), AT(2), AT(3), AT(4), AT(5), AT(6), AT(7), AT(8), AT(9), AT(10), AT(11),
    AT(12), AT(13), AT(14), AT(15), AT(16), AT(17), AT(18), AT(19), AT(20), AT(21), AT(22),
    AT(23), AT(24), AT(25), AT(26), AT(27), AT(28), AT(29), AT(30), AT(31), AT(32), AT(33))};
#undef AT
BUILD_ASSERT(ARRAY_SIZE(corne_positions) == 42, "the Aurora's 42 keys");

// A key position as the half sends it, on the dongle's keymap. The Urchin's
// and the Forager's 34 are already the keymap's (keymap.dtsi's core order).
// The Waterfowl's table is still to come: it passes through as it is.
static uint8_t canonical_position(struct slot_id id, uint8_t position) {
    switch (id.board) {
    case HALF_BOARD_CORNE:
        return position < ARRAY_SIZE(corne_positions) ? corne_positions[position] : position;
    default:
        return position;
    }
}

int shared_dongle_local_position(uint32_t position) {
    switch (shared_dongle_board()) {
    case HALF_BOARD_CORNE:
        for (int local = 0; local < ARRAY_SIZE(corne_positions); local++) {
            if (corne_positions[local] == position) {
                return local;
            }
        }
        return -1;
    case HALF_BOARD_URCHIN:
    case HALF_BOARD_FORAGER:
        return position < 34 ? (int)position : -1;
    default:
        return (int)position;
    }
}

// Each board's battery and charger, as in its config/<keyboard>.conf (the
// dongle reads none of those).
int shared_dongle_battery_mah(int slot) {
    switch (id_of(slot).board) {
    case HALF_BOARD_URCHIN:
    case HALF_BOARD_WATERFOWL:
        return 200;
    case HALF_BOARD_FORAGER:
        return 120;
    case HALF_BOARD_CORNE:
        return 90;
    default:
        return CONFIG_HALF_BATTERY_MAH;
    }
}

int shared_dongle_charge_ma(int slot) {
    switch (id_of(slot).board) {
    case HALF_BOARD_URCHIN:
    case HALF_BOARD_WATERFOWL:
    case HALF_BOARD_CORNE:
        return 100;
    case HALF_BOARD_FORAGER:
        return 50;
    default:
        return CONFIG_HALF_CHARGE_MA;
    }
}

// An encoder's number as the half sends it, on the dongle's keymap. The
// Aurora's two are the keymap's first two (config/shared_dongle.keymap).
static uint8_t canonical_sensor(struct slot_id id, uint8_t sensor_index) {
    switch (id.board) {
    default:
        return sensor_index;
    }
}

int __wrap_zmk_split_transport_central_peripheral_event_handler(
    const struct zmk_split_transport_central *transport, uint8_t source,
    struct zmk_split_transport_peripheral_event ev) {
    if (source < SLOTS) {
        const struct slot_id id = id_of(source);
        switch (ev.type) {
        case ZMK_SPLIT_TRANSPORT_PERIPHERAL_EVENT_TYPE_KEY_POSITION_EVENT:
            if (ev.data.key_position_event.pressed) {
                use_board(id.board);
            }
            ev.data.key_position_event.position = canonical_position(id, ev.data.key_position_event.position);
            break;
        case ZMK_SPLIT_TRANSPORT_PERIPHERAL_EVENT_TYPE_SENSOR_EVENT:
            use_board(id.board);
            ev.data.sensor_event.sensor_index = canonical_sensor(id, ev.data.sensor_event.sensor_index);
            break;
        default:
            break;
        }
    }
    return __real_zmk_split_transport_central_peripheral_event_handler(transport, source, ev);
}

/* --- the pairing window -------------------------------------------------------- */

#define NEWCOMERS 2 // one board's halves a window

static atomic_t window_until; // uptime ms it shuts at; 0 shut
static bt_addr_le_t newcomers[NEWCOMERS]; // under lock: let in this window
static uint8_t newcomers_used;             // under lock: bit per place in newcomers
static uint8_t newcomers_paired;           // under lock: bit per place: paired

static bool window_open(void) {
    const uint32_t until = (uint32_t)atomic_get(&window_until);
    return until != 0 && (int32_t)(until - k_uptime_get_32()) > 0;
}

int shared_dongle_pairing_s(void) {
    const uint32_t until = (uint32_t)atomic_get(&window_until);
    const int32_t left = until == 0 ? 0 : (int32_t)(until - k_uptime_get_32());
    return left > 0 ? (left + 999) / 1000 : 0;
}

void shared_dongle_pair(void) {
    K_SPINLOCK(&lock) {
        newcomers_used = 0;
        newcomers_paired = 0;
    }
    atomic_set(&window_until, (atomic_val_t)(k_uptime_get_32() + CONFIG_SHARED_DONGLE_PAIR_WINDOW_S * 1000U) | 1);
    LOG_INF("shared dongle: pairing for %d s", CONFIG_SHARED_DONGLE_PAIR_WINDOW_S);
}

static void shut_window(void) {
    atomic_clear(&window_until);
    LOG_INF("shared dongle: pairing shut");
}

struct bond_find {
    const bt_addr_le_t *addr;
    bool found;
};

static void bond_find_cb(const struct bt_bond_info *info, void *data) {
    struct bond_find *find = data;
    find->found = find->found || bt_addr_le_eq(&info->addr, find->addr);
}

static bool bonded(const bt_addr_le_t *addr) {
    struct bond_find find = {.addr = addr};
    bt_foreach_bond(BT_ID_DEFAULT, bond_find_cb, &find);
    return find.found;
}

int shared_dongle_slot_of_addr(const bt_addr_le_t *addr) {
    return __real_zmk_ble_put_peripheral_addr(addr);
}

// ZMK taking a slot for a half it found (and the Prospector module asking
// which slot a connected half is).
int __wrap_zmk_ble_put_peripheral_addr(const bt_addr_le_t *addr) {
    if (bonded(addr)) {
        const int slot = __real_zmk_ble_put_peripheral_addr(addr);
        const struct slot_id id = id_of(slot);
        if (slot >= 0 && SWITCHES(id) && SIDE(id) == 1 && !left_connected(id.board)) {
            return -EAGAIN; // its left half isn't here: the board is elsewhere (or not up yet)
        }
        return slot;
    }
    if (!window_open()) {
        return -EACCES;
    }
    int err = -ENOSPC; // one board a window
    K_SPINLOCK(&lock) {
        int free = -1;
        for (int i = 0; i < NEWCOMERS; i++) {
            if (!(newcomers_used & BIT(i))) {
                free = free < 0 ? i : free;
            } else if (bt_addr_le_eq(&newcomers[i], addr)) {
                err = 0; // already let in
                K_SPINLOCK_BREAK;
            }
        }
        if (free >= 0) {
            bt_addr_le_copy(&newcomers[free], addr);
            newcomers_used |= BIT(free);
            err = 0;
        }
    }
    return err ? err : __real_zmk_ble_put_peripheral_addr(addr);
}

static int newcomer(const bt_addr_le_t *addr) {
    int which = -1;
    K_SPINLOCK(&lock) {
        for (int i = 0; i < NEWCOMERS; i++) {
            if ((newcomers_used & BIT(i)) && bt_addr_le_eq(&newcomers[i], addr)) {
                which = i;
            }
        }
    }
    return which;
}

static bool central_role(struct bt_conn *conn) {
    struct bt_conn_info info;
    return bt_conn_get_info(conn, &info) == 0 && info.role == BT_CONN_ROLE_CENTRAL;
}

static void pairing_complete(struct bt_conn *conn, bool bond) {
    const int which = central_role(conn) ? newcomer(bt_conn_get_dst(conn)) : -1;
    if (which < 0 || !bond) {
        return;
    }
    bool both = false;
    K_SPINLOCK(&lock) {
        newcomers_paired |= BIT(which);
        both = newcomers_paired == BIT_MASK(NEWCOMERS);
    }
    LOG_INF("shared dongle: a newcomer paired");
    if (both) {
        shut_window();
    }
}

// A failed attempt frees its place in the window (ZMK keeps the slot it took).
static void pairing_failed(struct bt_conn *conn, enum bt_security_err reason) {
    const int which = central_role(conn) ? newcomer(bt_conn_get_dst(conn)) : -1;
    if (which < 0) {
        return;
    }
    K_SPINLOCK(&lock) {
        newcomers_used &= ~BIT(which);
        newcomers_paired &= ~BIT(which);
    }
    LOG_INF("shared dongle: a newcomer's pairing failed (%d)", reason);
}

static struct bt_conn_auth_info_cb auth_info = {
    .pairing_complete = pairing_complete,
    .pairing_failed = pairing_failed,
};

/* A half that was reset: the dongle still has its bond, it hasn't. Forget
 * the bond (not the slot) while the window is open, and it pairs again on
 * its next connection. bt_unpair also drops the link. */
static bt_addr_le_t forget;
static void forget_cb(struct k_work *work) {
    bt_addr_le_t addr;
    K_SPINLOCK(&lock) { bt_addr_le_copy(&addr, &forget); }
    const int err = bt_unpair(BT_ID_DEFAULT, &addr);
    LOG_INF("shared dongle: forgot a reset half's bond to pair it again (%d)", err);
}

static K_WORK_DEFINE(forget_work, forget_cb);

static void security_changed(struct bt_conn *conn, bt_security_t level, enum bt_security_err err) {
    if (err != BT_SECURITY_ERR_PIN_OR_KEY_MISSING || !central_role(conn)) {
        return;
    }
    if (!window_open()) {
        LOG_WRN("shared dongle: a half has lost its keys; press Pair to pair it again");
        return;
    }
    K_SPINLOCK(&lock) { bt_addr_le_copy(&forget, bt_conn_get_dst(conn)); }
    k_work_submit(&forget_work);
}

BT_CONN_CB_DEFINE(shared_dongle_conn_cb) = {
    .security_changed = security_changed,
};

/* --- zmk-dual-mode's switch, one board at a time --------------------------------- */

// &dual_mode pressed on the half in slot `from`: send it on to `slot`?
// Only to the same board's halves, and only on a board with the switch
// (all of them while `from`'s isn't known). Replaces zmk-dual-mode's own
// (every slot).
bool dual_mode_same_board(uint8_t from, uint8_t slot) {
    const struct slot_id a = id_of(from), b = id_of(slot);
    return a.board == HALF_BOARD_UNKNOWN || (SWITCHES(a) && a.board == b.board);
}

static atomic_t letting_go; // bit per board: its right halves to let go of

static void drop_right_half(struct bt_conn *conn, void *data) {
    if (!central_role(conn)) {
        return;
    }
    const struct slot_id id = id_of(shared_dongle_slot_of_addr(bt_conn_get_dst(conn)));
    if (id.board != HALF_BOARD_UNKNOWN && SIDE(id) == 1 && atomic_test_bit(&letting_go, id.board)) {
        bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
    }
}

static void let_go_cb(struct k_work *work) {
    bt_conn_foreach(BT_CONN_TYPE_LE, drop_right_half, NULL);
    atomic_clear(&letting_go);
}

static K_WORK_DEFINE(let_go_work, let_go_cb);

static void let_go_of_right_halves(int board) {
    if (board != HALF_BOARD_UNKNOWN) {
        atomic_set_bit(&letting_go, board);
        k_work_submit(&let_go_work);
    }
}

// After the switch from the dongle: the board's left half is restarting as
// its own central, so its right half goes now, and isn't taken back while
// the left half is away. No pause: `seconds` is zmk-dual-mode's, for its
// own way of doing it. Replaces zmk-dual-mode's own (every half let go of
// for that long).
void dual_mode_let_go(uint8_t from, int seconds) {
    ARG_UNUSED(seconds);
    const struct slot_id id = id_of(from);
    if (!SWITCHES(id)) {
        return; // the key on a board without the switch: nothing went anywhere
    }
    LOG_INF("shared dongle: board %d switching to Bluetooth", id.board);
    let_go_of_right_halves(id.board);
}

static int shared_dongle_init(void) {
    return bt_conn_auth_info_cb_register(&auth_info);
}

SYS_INIT(shared_dongle_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
