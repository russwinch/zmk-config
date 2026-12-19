/* Which build a half runs, and which board and side it is: a characteristic
 * of its own, read by the dongle (src/half_build.c, src/dongle_half_info.c).
 * Its value: the CI run number that built it, uint16 little endian (0 when
 * built anywhere else); then the board (HALF_BOARD_*) and the side (0 left,
 * 1 right; | HALF_SIDE_SWITCHES on a board with the dongle/Bluetooth
 * switch, zmk-dual-mode), a byte each. Halves from before build 600 or so send only the
 * first two bytes. */
#pragma once

#include <zephyr/bluetooth/uuid.h>

#define HALF_BUILD_SERVICE_UUID BT_UUID_128_ENCODE(0x7a1d0003, 0x5c3e, 0x4b8e, 0x9e2f, 0x2b6c1f0d9a01)
#define HALF_BUILD_VALUE_UUID BT_UUID_128_ENCODE(0x7a1d0004, 0x5c3e, 0x4b8e, 0x9e2f, 0x2b6c1f0d9a01)

/* The boards, as the halves say and the shared dongle keeps them
 * (src/shared_dongle.c). Saved in the dongle's settings: don't renumber. */
#define HALF_BOARD_UNKNOWN 0
#define HALF_BOARD_URCHIN 1
#define HALF_BOARD_FORAGER 2
#define HALF_BOARD_WATERFOWL 3
#define HALF_BOARD_CORNE 4
#define HALF_BOARDS 5
#define HALF_SIDE_SWITCHES 0x80
