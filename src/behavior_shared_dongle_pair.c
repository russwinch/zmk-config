/*
 * The `&sd_pair` key (config/keymap.dtsi, the Config layer): on the shared
 * dongle, a new board, or a half that was reset, may pair for
 * CONFIG_SHARED_DONGLE_PAIR_WINDOW_S (src/shared_dongle.c). The keymap is
 * shared, so the behavior exists on every keyboard; anywhere else the key
 * does nothing.
 */

#define DT_DRV_COMPAT zmk_behavior_shared_dongle_pair

#include <zephyr/device.h>
#include <drivers/behavior.h>

#include <zmk/behavior.h>

#include "shared_dongle.h"

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int pair_pressed(struct zmk_behavior_binding *binding, struct zmk_behavior_binding_event event) {
    shared_dongle_pair();
    return ZMK_BEHAVIOR_OPAQUE;
}

static int pair_released(struct zmk_behavior_binding *binding, struct zmk_behavior_binding_event event) {
    return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api pair_api = {
    .binding_pressed = pair_pressed,
    .binding_released = pair_released,
    .locality = BEHAVIOR_LOCALITY_CENTRAL,
#if IS_ENABLED(CONFIG_ZMK_BEHAVIOR_METADATA)
    .get_parameter_metadata = zmk_behavior_get_empty_param_metadata,
#endif
};

BEHAVIOR_DT_INST_DEFINE(0, NULL, NULL, NULL, NULL, POST_KERNEL, CONFIG_KERNEL_INIT_PRIORITY_DEFAULT,
                        &pair_api);

#endif
