/*
 * Prospector dongle: tell the halves the active Bluetooth profile and the
 * other half's battery (and whether it is on USB power), for the left half's
 * nice!view (src/half_status.h).
 *
 * Sent shortly after anything relevant changes (profile, output, either
 * half's battery, which also fires when a half connects, or whether a half
 * is charging, from src/dongle_half_info.c), and again every
 * WATERFOWL_DONGLE_HALF_STATUS_REFRESH_S as a catch-all.
 *
 * Not to a half ZMK is still setting up: each send is a write to it, and
 * one out while ZMK subscribes to its keys (from Bluetooth's receive path,
 * which can't wait for a free request) left the half connected and showing
 * its battery but typing nothing until the dongle restarted, often after
 * flashing it. The half gets its status once ZMK is done with it
 * (src/dongle_half_info.c).
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/logging/log.h>

#include <zmk/behavior.h>
#include <zmk/ble.h>
#include <zmk/endpoints.h>
#include <zmk/event_manager.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/events/endpoint_changed.h>
#include <zmk/split/central.h>

#include "half_build.h"
#include "half_status.h"
#include "shared_dongle.h"
#if IS_ENABLED(CONFIG_DONGLE_HALF_INFO)
#include "dongle_half_info.h"
#endif

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

// Each half is told the battery of the other half of its board (on the
// shared dongle, src/shared_dongle.c, whichever slot that is).
BUILD_ASSERT(IS_ENABLED(CONFIG_SHARED_DONGLE) || ZMK_SPLIT_CENTRAL_PERIPHERAL_COUNT == 2,
             "expects exactly two peripherals");
BUILD_ASSERT(sizeof(HALF_STATUS_BEHAVIOR_NAME) - 1 <= HALF_STATUS_BEHAVIOR_NAME_MAX,
             "behavior name too long for ZMK's Bluetooth split message");

static uint8_t other_battery(int partner) {
    uint8_t level;
    if (partner < 0 || zmk_split_central_get_peripheral_battery_level(partner, &level) < 0 || level == 0) {
        // 0 is also what ZMK reports before it has heard from that half
        return HALF_STATUS_OTHER_BATTERY_UNKNOWN;
    }
    return level;
}

// While a half charges (and until it has settled after), the dongle's
// estimate of its level: `estimate` set, and the percent, or
// HALF_STATUS_OTHER_BATTERY_UNKNOWN when not known. Only the board in use's
// halves have one (`half` -1 for another board's).
static uint8_t charge_estimate(int half, bool *estimate) {
    *estimate = false;
    uint8_t level = 0;
#if IS_ENABLED(CONFIG_DONGLE_HALF_INFO) && IS_ENABLED(CONFIG_DONGLE_SCREEN_FX)
    if (half >= 0) {
        level = dongle_half_charge_estimate(half, estimate);
    }
#endif
    return level ? level : HALF_STATUS_OTHER_BATTERY_UNKNOWN;
}

static bool other_charging(int partner) {
#if IS_ENABLED(CONFIG_DONGLE_HALF_INFO)
    return partner >= 0 && dongle_slot_charging(partner);
#else
    return false;
#endif
}

static uint32_t profiles_param(void) {
    uint32_t connected = 0, bonded = 0;
    for (int i = 0; i < MIN(ZMK_BLE_PROFILE_COUNT, HALF_STATUS_PROFILE_COUNT); i++) {
        connected |= zmk_ble_profile_is_connected(i) ? BIT(i) : 0;
        bonded |= zmk_ble_profile_is_open(i) ? 0 : BIT(i);
    }
    return FIELD_PREP(HALF_STATUS_CONNECTED_MASK, connected) |
           FIELD_PREP(HALF_STATUS_BONDED_MASK, bonded) |
           FIELD_PREP(HALF_STATUS_VERSION_MASK, HALF_STATUS_VERSION);
}

// A half with a nice!view to tell: on the shared dongle, only the Aurora's
// and the Waterfowl's (once the half has said which it is); the others have
// no handler for it.
static bool has_screen(uint8_t slot) {
#if IS_ENABLED(CONFIG_SHARED_DONGLE)
    const int board = shared_dongle_slot_board(slot);
    return board == HALF_BOARD_CORNE || board == HALF_BOARD_WATERFOWL;
#else
    return true;
#endif
}

static void send_status(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(send_work, send_status);

static void send_status(struct k_work *work) {
    const uint32_t common =
        FIELD_PREP(HALF_STATUS_PROFILE_MASK, zmk_ble_active_profile_index()) |
        (zmk_endpoint_get_selected().transport == ZMK_TRANSPORT_USB ? HALF_STATUS_OUTPUT_USB : 0);
    const uint32_t param2 = profiles_param();

    for (uint8_t source = 0; source < ZMK_SPLIT_CENTRAL_PERIPHERAL_COUNT; source++) {
        if (!has_screen(source)) {
            continue;
        }
        const int partner = shared_dongle_partner(source);
        const int half = shared_dongle_half(source);
        bool other_estimate, own_estimate;
        const uint8_t other_level = charge_estimate(half >= 0 ? half ^ 1 : -1, &other_estimate);
        const uint8_t own_level = charge_estimate(half, &own_estimate);
        struct zmk_behavior_binding binding = {
            .behavior_dev = HALF_STATUS_BEHAVIOR_NAME,
            .param1 = common |
                      FIELD_PREP(HALF_STATUS_OTHER_BATTERY_MASK,
                                 other_estimate ? other_level : other_battery(partner)) |
                      (other_charging(partner) ? HALF_STATUS_OTHER_CHARGING : 0) |
                      (other_estimate ? HALF_STATUS_OTHER_ESTIMATE : 0) |
                      (own_estimate ? HALF_STATUS_OWN_ESTIMATE | FIELD_PREP(HALF_STATUS_OWN_BATTERY_MASK, own_level) : 0),
            .param2 = param2,
        };
        struct zmk_behavior_binding_event event = {
            .position = 0,
            .timestamp = k_uptime_get(),
            .source = source,
        };
#if IS_ENABLED(CONFIG_DONGLE_HALF_INFO)
        if (!dongle_slot_info_set_up(source)) {
            continue; // not connected, or ZMK not done with it: sent once it is
        }
#endif
        // Only a "press" is sent; a half that isn't connected is skipped by ZMK.
        int err = zmk_split_central_invoke_behavior(source, &binding, event, true);
        if (err < 0) {
            LOG_DBG("half status to %d not sent (%d)", source, err);
        }
    }

    k_work_schedule(&send_work, K_SECONDS(CONFIG_WATERFOWL_DONGLE_HALF_STATUS_REFRESH_S));
}

// short delay: batches bursts of events and gives a half that has just
// connected a moment to finish setting up the split link
void dongle_half_status_send_soon(void) { k_work_reschedule(&send_work, K_MSEC(1000)); }

static int half_status_listener(const zmk_event_t *eh) {
    dongle_half_status_send_soon();
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(dongle_half_status, half_status_listener);
ZMK_SUBSCRIPTION(dongle_half_status, zmk_ble_active_profile_changed);
ZMK_SUBSCRIPTION(dongle_half_status, zmk_endpoint_changed);
ZMK_SUBSCRIPTION(dongle_half_status, zmk_peripheral_battery_state_changed);
