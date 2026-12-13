/*
 * Which build this half runs, for the dongle's Debug screen
 * (CONFIG_HALF_BUILD_NUMBER): a read-only characteristic holding the CI run
 * number that built it (CMakeLists.txt), 0 when built anywhere else. The
 * dongle reads it once each time the half connects, after its other
 * requests (src/dongle_half_info.c); nothing is sent unasked.
 */

#include <zephyr/bluetooth/gatt.h>
#include <zephyr/sys/byteorder.h>

#include "half_build.h"

#ifdef FIRMWARE_BUILD_NUMBER
#define BUILD FIRMWARE_BUILD_NUMBER
#else
#define BUILD 0
#endif

static const struct bt_uuid_128 service_uuid = BT_UUID_INIT_128(HALF_BUILD_SERVICE_UUID);
static const struct bt_uuid_128 value_uuid = BT_UUID_INIT_128(HALF_BUILD_VALUE_UUID);

static ssize_t read_build(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                          uint16_t offset) {
    uint8_t value[2];
    sys_put_le16((uint16_t)BUILD, value);
    return bt_gatt_attr_read(conn, attr, buf, len, offset, value, sizeof(value));
}

BT_GATT_SERVICE_DEFINE(half_build_svc, BT_GATT_PRIMARY_SERVICE(&service_uuid),
                       BT_GATT_CHARACTERISTIC(&value_uuid.uuid, BT_GATT_CHRC_READ, BT_GATT_PERM_READ, read_build,
                                              NULL, NULL));
