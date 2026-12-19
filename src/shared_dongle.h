/* One dongle for every board (CONFIG_SHARED_DONGLE): which of ZMK's
 * peripheral slots is which board's which half, the board in use, and the
 * pairing window. src/shared_dongle.c.
 *
 * "half" below is 0 (left) or 1 (right) of the board in use, as the screens
 * count; "slot" is ZMK's peripheral slot (an event's source). Without
 * CONFIG_SHARED_DONGLE they are the same thing, slots 0 and 1, as before. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/bluetooth/addr.h>

#if IS_ENABLED(CONFIG_SHARED_DONGLE)

// The board in use (HALF_BOARD_*, src/half_build.h): the last one typed on,
// or the one connected; HALF_BOARD_UNKNOWN before any is known.
int shared_dongle_board(void);

// The slot of the board in use's left (0) or right (1) half; -1 if it has
// none. Before any board is known, `half` itself.
int shared_dongle_slot(int half);

// Which half of the board in use a slot is; -1 for another board's.
int shared_dongle_half(int slot);

// A slot's board (HALF_BOARD_*), HALF_BOARD_UNKNOWN until its half has said.
int shared_dongle_slot_board(int slot);

// The slot of the other half of a slot's board; -1 if not known.
int shared_dongle_partner(int slot);

// A slot's side: 0 left, 1 right (as its half said; 0 until then).
int shared_dongle_slot_side(int slot);

// A half has said which board and side it is (src/dongle_half_info.c).
void shared_dongle_identify(int slot, uint8_t board, uint8_t side);

// Seconds left of the pairing window, 0 when it is shut.
int shared_dongle_pairing_s(void);

// The Pair key: open the window (src/behavior_shared_dongle_pair.c).
void shared_dongle_pair(void);

// The slot of a connected half's address (never refused, unlike ZMK's own
// zmk_ble_put_peripheral_addr here). Only for an address ZMK already has.
int shared_dongle_slot_of_addr(const bt_addr_le_t *addr);

// A key position on the dongle's keymap (an event's), as the board in use
// numbers it, for the screens; -1 if that board has no such key.
int shared_dongle_local_position(uint32_t position);

// A slot's half's battery, mAh, and charge current, mA, by its board; this
// build's CONFIG_HALF_BATTERY_MAH and _CHARGE_MA while it isn't known.
int shared_dongle_battery_mah(int slot);
int shared_dongle_charge_ma(int slot);

#else

static inline int shared_dongle_board(void) { return 0; }
static inline int shared_dongle_slot(int half) { return half >= 0 && half < 2 ? half : -1; }
static inline int shared_dongle_half(int slot) { return slot >= 0 && slot < 2 ? slot : -1; }
static inline int shared_dongle_partner(int slot) { return slot >= 0 && slot < 2 ? slot ^ 1 : -1; }
static inline int shared_dongle_slot_side(int slot) { return slot == 1; }
static inline void shared_dongle_identify(int slot, uint8_t board, uint8_t side) {}
static inline int shared_dongle_pairing_s(void) { return 0; }
static inline void shared_dongle_pair(void) {}
int zmk_ble_put_peripheral_addr(const bt_addr_le_t *addr);
static inline int shared_dongle_slot_of_addr(const bt_addr_le_t *addr) { return zmk_ble_put_peripheral_addr(addr); }
static inline int shared_dongle_local_position(uint32_t position) { return (int)position; }
static inline int shared_dongle_battery_mah(int slot) { return CONFIG_HALF_BATTERY_MAH; }
static inline int shared_dongle_charge_ma(int slot) { return CONFIG_HALF_CHARGE_MA; }

#endif
