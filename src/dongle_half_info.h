/* What the dongle hears from each half (0 left, 1 right, of the board in use
 * on a shared dongle: src/shared_dongle.h) beyond ZMK's own: whether it is
 * on USB power, and its battery's voltage. src/dongle_half_info.c. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

struct bt_conn;

// On USB power, as last heard. False when not known.
bool dongle_half_charging(int half);

// Which build the half runs: the CI run number that built it (0: built
// elsewhere), as read once it connected (src/half_build.c); or one of these.
#define DONGLE_HALF_BUILD_UNKNOWN (-1) // not read (yet): not connected, or no answer
#define DONGLE_HALF_BUILD_NONE (-2)    // the half's firmware is from before it
int32_t dongle_half_build(int half);

// Its 32 MHz crystal held on for good (~0.25 mA), as the half last said
// (src/crystal.c). False when not known.
bool dongle_half_crystal_stuck(int half);

// The battery's millivolts, as last heard (the charger's while on USB
// power). 0 when not known: not connected, or the half's firmware is from
// before it sent them.
uint16_t dongle_half_millivolts(int half);

// The same in tenths of a millivolt, as the half sends it (older halves: whole
// millivolts, times ten).
uint32_t dongle_half_tenths_mv(int half);

// The half's average draw in hundredths of a milliwatt, from its voltage since it
// was last unplugged (or the dongle started), or -1 until there is enough
// of it; `rough` while it may still be well out (or settling after unplugging):
// then it is the most it is likely to be, an upper limit.
// src/dongle_half_drain.c.
int dongle_half_drain_hundredths_mw(int half, bool *rough);

// While the half charges, and after until its voltage has settled, an
// estimate of its battery's level (ZMK's reads high under the charger): with
// `estimate` set, the percent, 0 when not known (nothing heard before it was
// plugged in). Otherwise `estimate` is clear and ZMK's level is right.
// src/dongle_half_drain.c.
uint8_t dongle_half_charge_estimate(int half, bool *estimate);

// Where the dongle has got to with the half's charging state, for the Debug
// screen: up to two letters in `code` ("" when the half isn't connected):
//   WT  waiting for ZMK to finish setting the half's link up
//   Q1  queued (behind the other half, or waiting to retry), and the try
//   R1  the read is out; S1 the subscription is out
//   OK  subscribed: the half says when it changes
//   NF  the half has no such characteristic (firmware before it)
//   E   gave up after a few tries: `err` says why
//   TO  a request had no answer in 10 s: left alone until it reconnects
// and in `err` the last error: an ATT error code, or 0x80 | a Zephyr errno;
// 0 for none.
void dongle_half_info_progress(int half, char code[3], uint8_t *err);

// ZMK has finished setting the half's link up (its keys subscribed): a
// request to it can't get in ZMK's way any more. False while it isn't
// connected. src/dongle_half_info.c.
bool dongle_half_info_set_up(int half);

// No half is being set up (by ZMK or by this): another request to a half
// can't get in ZMK's way. src/dongle_half_info.c.
bool dongle_half_info_quiet(void);

// A reference to the half's link (bt_conn_unref it), or NULL when it isn't
// connected. src/dongle_half_info.c.
struct bt_conn *dongle_half_info_conn(int half);

// The same two by ZMK's peripheral slot rather than half, for what goes to
// each half (src/dongle_half_status.c).
bool dongle_slot_charging(int slot);
bool dongle_slot_info_set_up(int slot);
