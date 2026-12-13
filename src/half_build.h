/* Which build a half runs: a characteristic of its own, read by the dongle
 * (src/half_build.c, src/dongle_half_info.c). Its value: the CI run number
 * that built it, uint16 little endian; 0 when built anywhere else. */
#pragma once

#include <zephyr/bluetooth/uuid.h>

#define HALF_BUILD_SERVICE_UUID BT_UUID_128_ENCODE(0x7a1d0003, 0x5c3e, 0x4b8e, 0x9e2f, 0x2b6c1f0d9a01)
#define HALF_BUILD_VALUE_UUID BT_UUID_128_ENCODE(0x7a1d0004, 0x5c3e, 0x4b8e, 0x9e2f, 0x2b6c1f0d9a01)
