/*
 * Prospector dongle: full-screen animations that react to typing, as extra
 * "screens" next to the Prospector module's own (src/screen_fx/fx.c draws
 * them; the &scr_next and &scr_prev keys step through them, see config/keymap.dtsi).
 *
 * The Prospector module's own status screen is only shown with
 * DONGLE_SCREEN_FX_MODULE_SCREEN; for ours LVGL is parked on an empty
 * screen, so it has nothing to redraw, and the frames are written straight
 * to the panel from here. Frames are drawn on ZMK's display work queue, the
 * thread LVGL draws from; they are sent from the sending and wire threads
 * (below), which everything else that touches the panel waits for
 * (wait_sent). Readings that wait on hardware or a half run on queues of
 * their own (readings_q, dongle_readings_q).
 *
 * A frame is 140x120 palette indexes, sent doubled (280x240) in bands of 16
 * panel rows: as 2x2 blocks, or for the 3D screens smoothed (fx_smooths). Only the part of a band that changed since the last frame is
 * sent: the SPI link is what limits the frame rate (a whole frame takes
 * about 35 ms at 32 MHz, config/prospector_adapter.overlay). The sending
 * runs on a thread of its own, while the next frame is drawn.
 *
 * The pictures need about 60 KB, which the dongle doesn't have free. LVGL's
 * drawing buffers are bigger than that and sit unused while it is parked on
 * the empty screen, so the animation's memory is borrowed from one of them
 * (borrow_memory). Nothing has to be handed back: LVGL simply draws over it
 * when its own screen returns.
 *
 * The batteries and the output are drawn over the picture in the fonts of
 * the module's Field screen (src/screen_fx/status_overlay.c), in colours
 * that suit each animation. If the borrowed buffer has no room for that
 * text, the animations run without it.
 *
 * The screen chosen with the keys is kept in ZMK's settings, by name, and
 * shown again after a restart (see "the chosen screen" below). So is the
 * colour theme, which the &scr_theme key steps through: the Typist, Status, Debug,
 * Terminal and Board screens are drawn in its colours (colors.h has the list), and its
 * name shows for a moment when it is turned to.
 *
 * Some of the animations are screensavers instead (fx_saver_way_in): the
 * keys skip them, and when no key has been pressed for a while
 * (DONGLE_SCREEN_FX_SAVER_MINUTES) one takes over, until a key brings the
 * chosen screen back: see "the screensaver" below.
 *
 * When the keyboard goes idle the panel is switched off
 * (src/dongle_idle_backlight.c): the picture first closes to a dot like an
 * old television's, and when the panel comes back on, and at power-up, the
 * picture comes through white noise: see "the panel going off and on" below.
 *
 * Settings: Kconfig at the repo root.
 */

#include <stdio.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/device.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/fatal.h>
#include <zephyr/linker/section_tags.h> /* __noinit */
#include <zephyr/sys/reboot.h>
#include <hal/nrf_power.h> /* NRF_POWER->GPREGRET2 */
#include <hal/nrf_temp.h>  /* read_temp */
#include <zephyr/drivers/usb/usb_dc.h>
#include <zephyr/sys/mem_stats.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/display.h>
#include <zephyr/drivers/mipi_dbi.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/dt-bindings/adc/nrf-saadc-v2.h> /* NRF_SAADC_VDD */
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <lvgl.h>
/* the display's second drawing buffer (see borrow_memory): Zephyr puts
 * LVGL's src/ on the include path */
#if __has_include(<display/lv_display_private.h>)
#include <display/lv_display_private.h>
#define HAS_SECOND_BUFFER
#elif __has_include(<src/display/lv_display_private.h>)
#include <src/display/lv_display_private.h>
#define HAS_SECOND_BUFFER
#endif

#include <zmk/activity.h>
#include <zmk/ble.h>
#include <zmk/display.h>
#include <zmk/keymap.h>
#include <zmk/events/sensor_event.h>
#include <zmk/endpoints.h>
#include <zmk/hid.h>
#include <dt-bindings/zmk/hid_usage.h>
#include <dt-bindings/zmk/hid_usage_pages.h>
#include <dt-bindings/zmk/modifiers.h>
#include <zmk/event_manager.h>
#include <zmk/events/activity_state_changed.h>
#include <zmk/events/keycode_state_changed.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/events/split_central_status_changed.h>
#include <zmk/events/wpm_state_changed.h>
#include <zmk/split/central.h>
#include <zmk/usb.h>

#include "dongle_backlight.h"
#include "dongle_wpm.h"
#include "half_goodbye.h"
#include "half_build.h"
#include "shared_dongle.h"
#if IS_ENABLED(CONFIG_DONGLE_HALF_INFO)
#include "dongle_half_info.h"
#if IS_ENABLED(CONFIG_HALF_POWER_PROBE)
#include "dongle_power_probe.h"
#endif
#endif
#if IS_ENABLED(CONFIG_ZMK_USB)
#include "dongle_usb_count.h"
#endif
#include "dongle_screen_fx.h"
#include "screen_fx/fx.h"

#include "screen_fx/status_overlay.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define PANEL_W (FX_W * 2)
#define PANEL_H (FX_H * 2)
#define BAND_ROWS 8 /* frame rows sent per write */
#define FRAME_MS 33
#define DEBUG_FRAME_MS 100
#define STATUS_MS 500
#define NOTICE_MS 1500 /* a theme's name, or the brightness, stays up this long after it is turned to */
/* after leaving the module's screen: time for LVGL to finish with the panel */
#define TAKEOVER_MS 300

static const struct device *panel = DEVICE_DT_GET(DT_CHOSEN(zephyr_display));

#define PIXELS (FX_W * FX_H)
#define BAND_PIXELS (PANEL_W * BAND_ROWS * 2)

/* borrowed from LVGL while an animation shows: see borrow_memory */
static uint8_t *frame;
static uint8_t *shown; /* what the panel has now */
static uint16_t *band;
/* from LVGL's other drawing buffer, if there is room: a transition's frame
 * kept (fx_transition_keep) for the sending thread to work its rows out
 * from while the next is drawn; else they are worked out and sent on the
 * display queue, the frame waiting */
static void *keep;

static uint16_t palette[256]; /* RGB565 in the panel's byte order */
/* the same as fx.c gave it, and the one of the picture a transition has as
 * its still: see "the screensaver" */
static uint16_t native_palette[256], old_palette[256];

/* --- what the rest of the keyboard tells us (any thread) -------------------- */

static atomic_t wanted_screen; /* 0 = the module's, 1.. = animation */
static atomic_t wanted_theme;  /* colors.h's schemes, from 0 */
static atomic_t chosen;        /* a key has picked the screen since power-up */
static atomic_t paused;        /* keyboard idle: the panel is off */
static atomic_t sleep_wanted;  /* keyboard idle: the picture is to close, and then that */
/* the next picture comes through static: the first, and the one after the panel was off */
static atomic_t static_wanted = ATOMIC_INIT(1);
static atomic_t last_key_at;   /* uptime, ms */
static atomic_t saver_drop;    /* the panel went off with the screensaver showing */
static atomic_t wpm;
static atomic_t halves_connected; /* bit per ZMK peripheral slot */
static uint8_t half_away[2];       /* FX_AWAY_*: why each half went, if it said (under debug_lock) */

static struct k_spinlock keys_lock;
static uint8_t keys[FX_MAX_KEYS];
static uint8_t n_keys;
static uint8_t combo_mods; /* the last shortcut since the last frame, for Board */
static char combo_key[4];

/*
 * For the Debug screen (fx_is_debug), kept up whichever screen shows, so
 * that it has the history when it is turned to: the last few events, the
 * keys held, and what has gone wrong with the Bluetooth links. The rest of
 * what it shows is read when it is drawn (read_debug).
 */
#define BOUNCE_KEYS 40
#define BOUNCE_WITHIN_MS 1000 /* a key back down sooner than this after going up is timed */

static struct k_spinlock debug_lock;
static struct fx_debug debug;
static uint32_t last_event_at;
static uint32_t released_at[BOUNCE_KEYS]; /* 0: not yet */
static const struct bt_conn *half_conn[2]; /* only ever compared, never used */

/*
 * What a held key is holding, for the Keys and Debug screens to colour it
 * by. Worked out from the keymap when the key goes down (key_pressed): a
 * modifier (&kp LSHIFT, or the hold side of a hold-tap such as a home row
 * mod) or a layer (&mo, &lt). The key only takes the colour while those
 * modifiers are really down or that layer is really on, so a hold-tap that
 * is tapped doesn't.
 */
enum { HOLDS_NOTHING, HOLDS_MODS, HOLDS_LAYER, FALLS_THROUGH /* &trans */ };
#define KEY_INFOS 64
static uint8_t key_holds[KEY_INFOS], key_holds_what[KEY_INFOS]; /* modifier bits, or a layer */

/* Each behavior that can hold something, by the name keymap bindings have it under. */
#define BEHAVIOR_KIND(node, kind) {DEVICE_DT_NAME(node), kind},
#define HOLD_OF(node) DT_PHANDLE_BY_IDX(node, bindings, 0)
#define HOLD_TAP_KIND(node)                                                                                  \
    BEHAVIOR_KIND(node, DT_NODE_HAS_COMPAT(HOLD_OF(node), zmk_behavior_momentary_layer) ? HOLDS_LAYER        \
                        : DT_NODE_HAS_COMPAT(HOLD_OF(node), zmk_behavior_key_press) ? HOLDS_MODS             \
                                                                                    : HOLDS_NOTHING)
static const struct {
    const char *name;
    uint8_t kind;
} behavior_kinds[] = {
    DT_FOREACH_STATUS_OKAY(zmk_behavior_hold_tap, HOLD_TAP_KIND)
    DT_FOREACH_STATUS_OKAY_VARGS(zmk_behavior_key_press, BEHAVIOR_KIND, HOLDS_MODS)
    DT_FOREACH_STATUS_OKAY_VARGS(zmk_behavior_momentary_layer, BEHAVIOR_KIND, HOLDS_LAYER)
    DT_FOREACH_STATUS_OKAY_VARGS(zmk_behavior_transparent, BEHAVIOR_KIND, FALLS_THROUGH)
};

/* --- display work queue only ------------------------------------------------- */

static int screen; /* the one showing */
static lv_obj_t *module_screen;
static lv_obj_t *empty_screen;
static bool start_pending; /* the animation has still to be set up */
static bool redraw_all;
static float energy;
static uint32_t last_frame_at, status_at;
static struct fx_status status;
static bool overlay;    /* there was room for the status text */
/* the frame columns in which that text has changed since it was last sent (none: text_x1 < text_x0) */
static int text_x0 = FX_W, text_x1 = -1;
static bool is_debug;        /* the Debug screen is the one showing */
static bool plain;           /* that or the Keys screen: the readings, and no status text over them */
static struct fx_debug debug_shown;
static uint32_t frames_since, fps_at;
/* the notice that is up, until notice_until: the theme's name or the brightness */
enum { NOTICE_NONE, NOTICE_THEME, NOTICE_BRIGHTNESS };
static int notice;
static uint32_t notice_until;

/*
 * The screensaver. `wanted_screen` stays the screen that was chosen;
 * `screen` is the screensaver's animation while this isn't SAVER_OFF.
 *
 *   SAVER_IN   its way in (fx_saver_way_in), over the still of what was showing
 *   SAVER_ON   just the animation
 *   SAVER_OUT  a key was pressed: it reacts to the typing, then breaks up
 *              into snow
 *   SAVER_CUT  the wanted screen is running again and rolls in over the
 *              screensaver's still
 *
 * Only one animation can run (they share their memory), so the other
 * picture in a transition is always a still: the last frame sent, which
 * `shown` holds anyway, with the palette it had (old_palette). While a
 * transition shows, every frame is sent whole and `shown` is left alone.
 * The animation that comes back starts afresh.
 *
 * Over the module's own screen there is no still to be had: the way in is
 * over black, and the way out ends with that screen simply coming back.
 */
enum { SAVER_OFF, SAVER_IN, SAVER_ON, SAVER_OUT, SAVER_CUT };
static int saver;
static bool saver_over_module; /* SAVER_IN: no still, it started from the module's screen */
static uint32_t saver_began_at; /* keys after this end it */
static uint32_t stage_at;       /* when this stage began */
static uint32_t stage_frames;

/*
 * The panel going off and on. The keyboard going idle switches the panel
 * off (src/dongle_idle_backlight.c, which waits FX_POWER_OFF_MS before it
 * does). In that time the picture closes to a line and a dot
 * (FX_TR_CRT_OFF), ending black: so black is what the panel still holds
 * when it is switched on again, and not the last picture. The next picture,
 * like the first after power-up, comes through static (FX_TR_STATIC) while
 * the backlight comes up. These go over whatever the screensaver is doing.
 */
enum { POWER_STEADY, POWER_GOING_OFF, POWER_COMING_ON };
static int power;
static uint32_t power_at;
static bool lit; /* the backlight has been asked up for the first picture */

/* Only if idle means off: a dimmed panel keeps its picture. */
#if defined(CONFIG_WATERFOWL_DONGLE_IDLE_BACKLIGHT) && CONFIG_WATERFOWL_DONGLE_IDLE_BRIGHTNESS == 0
#define CLOSES_WHEN_IDLE 1
#else
#define CLOSES_WHEN_IDLE 0
#endif

static void frame_cb(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(frame_work, frame_cb);
static void saver_cb(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(saver_work, saver_cb);

#define BOLT_FLASH_MS 1000 /* a charging half's bolt: on three fifths of this, off the rest */

static void follow_board(void);

static void read_status(void) {
    follow_board();
    for (int half = 0; half < 2; half++) {
        uint8_t level = 0;
        const int slot = shared_dongle_slot(half); /* of the board in use */
        if (slot >= 0 && slot < ZMK_SPLIT_CENTRAL_PERIPHERAL_COUNT) {
            zmk_split_central_get_peripheral_battery_level(slot, &level);
        }
        status.battery[half] = level;
        status.half_connected[half] = slot >= 0 && (atomic_get(&halves_connected) & BIT(slot)) != 0;
        K_SPINLOCK(&debug_lock) {
            status.half_away[half] = half_away[half];
        }
#if IS_ENABLED(CONFIG_DONGLE_HALF_INFO)
        status.charging[half] = dongle_half_charging(half);
        /* the bolt beside it flashes until the level shown reads 100 (the
         * estimate, if any, stops at 99) */
        bool estimate;
        const uint8_t estimated = dongle_half_charge_estimate(half, &estimate);
        const uint8_t shown = estimate ? estimated : level;
        status.bolt_off[half] = status.charging[half] && shown > 0 && shown < 100 &&
                                k_uptime_get_32() % BOLT_FLASH_MS >= BOLT_FLASH_MS * 3 / 5;
#endif
    }

    status.pairing = shared_dongle_pairing_s() > 0;
    status.usb = zmk_endpoint_get_selected().transport == ZMK_TRANSPORT_USB;
    status.profile = CLAMP(zmk_ble_active_profile_index(), 0, 8);
    status.host_open = zmk_ble_active_profile_is_open();
    status.profile_connected = zmk_ble_active_profile_is_connected();
    status.host_connected = status.usb ? zmk_usb_is_hid_ready() : status.profile_connected;
}

/* --- the Debug screen's readings ---------------------------------------------- */

#if IS_ENABLED(CONFIG_BT_CTLR_CONN_RSSI)
/* How strongly the dongle hears the other end of a link, from the radio:
 * 0, or why not, for the Debug screen (fx_link.rssi_err). */
static uint8_t read_rssi(uint16_t handle, int8_t *rssi) {
    struct net_buf *buf = bt_hci_cmd_create(BT_HCI_OP_READ_RSSI, sizeof(struct bt_hci_cp_read_rssi));
    struct net_buf *rsp = NULL;
    if (buf == NULL) {
        return FX_RSSI_ERR_BUFFER;
    }
    struct bt_hci_cp_read_rssi *cp = net_buf_add(buf, sizeof(*cp));
    cp->handle = sys_cpu_to_le16(handle);
    const int err = bt_hci_cmd_send_sync(BT_HCI_OP_READ_RSSI, buf, &rsp);
    if (err != 0) {
        return (uint8_t)CLAMP(-err, 1, 99); /* -EIO etc.: the radio refused it */
    }
    if (rsp == NULL || rsp->len < sizeof(struct bt_hci_rp_read_rssi)) {
        if (rsp != NULL) {
            net_buf_unref(rsp);
        }
        return FX_RSSI_ERR_BUFFER;
    }
    const struct bt_hci_rp_read_rssi *rp = (const void *)rsp->data;
    const uint8_t status = rp->status;
    *rssi = rp->rssi;
    net_buf_unref(rsp);
    return status;
}
#endif

struct link_reading {
    struct fx_link *link[3]; /* left, right, the computer */
    uint16_t handle[3];
    bool found[3];
};

static void read_link(struct bt_conn *conn, void *data) {
    struct link_reading *reading = data;
    struct bt_conn_info info;
    if (bt_conn_get_info(conn, &info) != 0 || info.state != BT_CONN_STATE_CONNECTED) {
        return;
    }
    int which = -1;
    if (info.role == BT_CONN_ROLE_CENTRAL) {
        K_SPINLOCK(&debug_lock) {
            which = conn == half_conn[0] ? 0 : conn == half_conn[1] ? 1 : -1;
        }
    } else if (bt_addr_le_eq(info.le.dst, zmk_ble_active_profile_addr())) {
        which = 2;
    }
    if (which < 0) {
        return;
    }
    struct fx_link *link = reading->link[which];
    link->up = true;
    reading->found[which] = bt_hci_get_conn_handle(conn, &reading->handle[which]) == 0;
}

static void read_keys(struct fx_debug *d);

/* The build, for the Debug screen: CI's run number (CMakeLists.txt), the
 * one in its release's name, build-149; DEV when built anywhere else. */
#ifdef FIRMWARE_BUILD_NUMBER
#define FIRMWARE_BUILD "B" STRINGIFY(FIRMWARE_BUILD_NUMBER)
#else
#define FIRMWARE_BUILD "DEV"
#endif

/* What lvgl_heap_stats fills in needs CONFIG_SYS_HEAP_RUNTIME_STATS. */
void lvgl_heap_stats(struct sys_memory_stats *stats);

static uint32_t reset_cause;

/*
 * A start that never shows a picture. More than once the dongle has come up
 * from a flash with the panel black and the backlight off, for good: the
 * display queue stuck, or the system halted after a crash (Zephyr halts on
 * a fatal error unless told otherwise). So: no first picture within
 * FIRST_PICTURE_BY_MS of power-up restarts the dongle, and so does a
 * crash, each noted in RAM that a restart keeps (boot_note) for the Debug
 * screen to show (HANG, or CRASH and Zephyr's reason). After such a
 * restart the dongle starts on the first animation rather than the saved
 * screen, in case that screen is what stops it (the saved one stays saved).
 * After HANG_RESTARTS_MAX of them in a row without a picture it stops
 * trying, and the backlight comes up anyway (src/dongle_idle_backlight.c).
 *
 * The note is also kept in GPREGRET2, a register a restart keeps, as
 * kind (2 bits), restarts in a row (2) and code (4, 15 for 15 and over):
 * the restart goes through the bootloader, which can overwrite the RAM, and
 * then the Debug screen said only SOFT. ZMK's boot mode uses GPREGRET.
 */
#define FIRST_PICTURE_BY_MS 15000
#define HANG_RESTARTS_MAX 3
#define BOOT_NOTE_MAGIC 0x5c3ee17aU

static __noinit struct {
    uint32_t magic;
    uint8_t crash, code; /* how this run ended, if it did: FX_CRASH_* */
    uint8_t troubled;    /* restarts in a row before a first picture */
} boot_note;
static uint8_t last_crash, last_crash_code; /* how the run before this one ended */

/*
 * Where a crash happened (the program counter), for the Debug screen to show
 * beside the reason, to look up in that build. Kept in the first KB of RAM,
 * which the dongle's Zephyr leaves out (config/prospector_adapter.overlay):
 * the Adafruit bootloader the restart goes through only uses RAM from
 * 0x20007F7C up (and the MBR the first 8 bytes), so this lasts through it
 * where boot_note in .noinit may not.
 */
#if DT_NODE_EXISTS(DT_NODELABEL(crash_spot_ram))
#define CRASH_SPOT_MAGIC 0xc5a5f0a7U
struct crash_spot {
    uint32_t magic, pc;
};
#define CRASH_SPOT ((volatile struct crash_spot *)DT_REG_ADDR(DT_NODELABEL(crash_spot_ram)))
BUILD_ASSERT(sizeof(struct crash_spot) <= DT_REG_SIZE(DT_NODELABEL(crash_spot_ram)));
BUILD_ASSERT(DT_REG_ADDR(DT_NODELABEL(crash_spot_ram)) + DT_REG_SIZE(DT_NODELABEL(crash_spot_ram)) <=
                 CONFIG_SRAM_BASE_ADDRESS,
             "crash_spot_ram must be outside Zephyr's RAM");
#endif
static uint32_t last_crash_pc; /* where the run before this one crashed, 0 not known */
static bool safe_start;                     /* that run never showed a picture */
static atomic_t pictured;                   /* this run has shown one */

static void boot_note_valid(void) {
    if (boot_note.magic != BOOT_NOTE_MAGIC) { /* power-on, or the bootloader used the RAM */
        memset(&boot_note, 0, sizeof(boot_note));
        boot_note.magic = BOOT_NOTE_MAGIC;
        /* what the register kept, if anything */
        const uint8_t kept = (uint8_t)NRF_POWER->GPREGRET2;
        boot_note.crash = kept >> 6;
        boot_note.troubled = (kept >> 4) & 3;
        boot_note.code = kept & 0xf;
    }
}

/* The note into the register too, before a restart. */
static void boot_note_keep(void) {
    NRF_POWER->GPREGRET2 = (uint32_t)((boot_note.crash & 3) << 6 | MIN(boot_note.troubled, 3) << 4 |
                                      MIN(boot_note.code, 0xf));
}

static void boot_note_take(void) {
    boot_note_valid();
    last_crash = boot_note.crash;
    last_crash_code = boot_note.code;
    boot_note.crash = boot_note.code = 0;
#ifdef CRASH_SPOT
    if (last_crash == FX_CRASH_FAULT && CRASH_SPOT->magic == CRASH_SPOT_MAGIC) {
        last_crash_pc = CRASH_SPOT->pc;
    }
    CRASH_SPOT->magic = 0;
#endif
    safe_start = boot_note.troubled > 0;
    boot_note_keep(); /* just the restarts in a row, now */
}

/* The first picture is out (or the module's screen is showing instead). */
static void first_picture(void) {
    if (!atomic_set(&pictured, 1)) {
        boot_note.troubled = 0;
        boot_note_keep();
    }
}

static void picture_watch_cb(struct k_work *work) {
    if (atomic_get(&pictured) || boot_note.troubled >= HANG_RESTARTS_MAX) {
        return;
    }
    boot_note.crash = FX_CRASH_HANG;
    boot_note.code = FX_HANG_AT_START;
    boot_note.troubled++;
    boot_note_keep();
    sys_reboot(SYS_REBOOT_WARM);
}

static K_WORK_DELAYABLE_DEFINE(picture_watch_work, picture_watch_cb);

/*
 * The same after waking: the panel has been off while the keyboard was idle,
 * and the first key after brings it back, its backlight fading up and the
 * frames starting again, all on the display queue. Once (after a lunch
 * break) it stayed black and dark. So if no frame has begun within
 * FIRST_PICTURE_BY_MS of waking, while still awake and on one of these
 * screens, the dongle restarts (HANG 2 on the Debug screen), and starts
 * on the first animation once.
 */
static atomic_t frames_begun; /* frame_cb runs that got past the panel being off */
static atomic_t frames_at_wake;

static void wake_watch_cb(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(wake_watch_work, wake_watch_cb);

/* In place of Zephyr's, which halts: note it and restart. Any context. */
void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf) {
    boot_note_valid();
#ifdef CRASH_SPOT
    CRASH_SPOT->pc = esf != NULL ? esf->basic.pc : 0;
    CRASH_SPOT->magic = CRASH_SPOT_MAGIC;
#else
    ARG_UNUSED(esf);
#endif
    boot_note.crash = FX_CRASH_FAULT;
    boot_note.code = (uint8_t)MIN(reason, 0xff);
    if (!atomic_get(&pictured)) {
        boot_note.troubled++;
    }
    boot_note_keep();
    if (atomic_get(&pictured) || boot_note.troubled <= HANG_RESTARTS_MAX) {
        sys_reboot(SYS_REBOOT_WARM);
    }
    k_fatal_halt(reason);
}

/* The dongle's own supply, for the Debug screen: the XIAO's 3.3 V regulator,
 * read by the SAADC on its VDD input (channel 6, which nothing else in this
 * firmware sets up). The USB 5 V isn't wired to anything the chip can
 * measure, only detected. */
#if IS_ENABLED(CONFIG_ADC) && DT_NODE_HAS_STATUS(DT_NODELABEL(adc), okay)
#define VDD_CHANNEL 6
static uint16_t read_vdd_mv(uint8_t *err) {
    static const struct device *const adc = DEVICE_DT_GET(DT_NODELABEL(adc));
    static bool set_up;
    if (!device_is_ready(adc)) {
        *err = 1;
        return 0;
    }
    if (!set_up) {
        const struct adc_channel_cfg cfg = {
            .gain = ADC_GAIN_1_6,
            .reference = ADC_REF_INTERNAL,
            .acquisition_time = ADC_ACQ_TIME(ADC_ACQ_TIME_MICROSECONDS, 10),
            .channel_id = VDD_CHANNEL,
            .input_positive = NRF_SAADC_VDD,
        };
        if (adc_channel_setup(adc, &cfg) != 0) {
            *err = 2;
            return 0;
        }
        set_up = true;
    }
    int16_t raw = 0;
    const struct adc_sequence seq = {
        .channels = BIT(VDD_CHANNEL),
        .buffer = &raw,
        .buffer_size = sizeof(raw),
        .resolution = 12,
    };
    if (adc_read(adc, &seq) != 0) {
        *err = 3;
        return 0;
    }
    int32_t mv = raw;
    if (adc_raw_to_millivolts(adc_ref_internal(adc), ADC_GAIN_1_6, 12, &mv) != 0 || mv <= 0) {
        *err = 4;
        return 0;
    }
    return (uint16_t)mv;
}
#else
static uint16_t read_vdd_mv(uint8_t *err) {
    *err = 9; /* not built in */
    return 0;
}
#endif

/* The dongle's own chip temperature, for the Debug screen: read from the
 * chip's sensor here, waiting for it at most a millisecond (a reading takes
 * ~36 us). Zephyr's driver (switched off in prospector_adapter.overlay)
 * asked for the crystal clock and waited for an interrupt with no time
 * limit, and after the restart a flash does that wait never ended, until
 * the dongle was unplugged. */
#if DT_NODE_EXISTS(DT_NODELABEL(temp)) && !DT_NODE_HAS_STATUS(DT_NODELABEL(temp), okay)
static bool read_temp(int8_t *celsius, uint8_t *err) {
    nrf_temp_event_clear(NRF_TEMP, NRF_TEMP_EVENT_DATARDY);
    nrf_temp_task_trigger(NRF_TEMP, NRF_TEMP_TASK_START);
    bool ready = false;
    for (int us = 0; us < 1000 && !(ready = nrf_temp_event_check(NRF_TEMP, NRF_TEMP_EVENT_DATARDY)); us += 10) {
        k_busy_wait(10);
    }
    nrf_temp_task_trigger(NRF_TEMP, NRF_TEMP_TASK_STOP);
    nrf_temp_event_clear(NRF_TEMP, NRF_TEMP_EVENT_DATARDY);
    if (!ready) {
        *err = 2; /* no reading */
        return false;
    }
    *err = 0;
    *celsius = (int8_t)CLAMP(nrf_temp_result_get(NRF_TEMP) / 4, INT8_MIN, INT8_MAX); /* quarters of a degree */
    return true;
}
#else
static bool read_temp(int8_t *celsius, uint8_t *err) {
    *err = 9; /* not built in */
    return false;
}
#endif

/*
 * The dongle's own supply and temperature, for the Debug screen, each on a
 * thread of its own: the temperature read through Zephyr's driver sometimes
 * never came back after a flash (until the dongle was unplugged), and one
 * that is stuck must blank only itself, never the other or anything else.
 * Every few seconds while the readings are wanted.
 */
#define DONGLE_READINGS_EVERY_MS 5000
#define DONGLE_READINGS_STACK 768 /* an ADC or temperature read: ~256 B used (build 524) */
#define DONGLE_READ_STUCK_MS 2000 /* a read not back after this shows TO */

enum { DONGLE_MV, DONGLE_TEMP, DONGLE_READINGS };

static struct {
    uint16_t mv;
    bool temp_known;
    int8_t temp_c;
    uint8_t err[DONGLE_READINGS]; /* why not, as read_vdd_mv and read_temp say */
} dongle_readings; /* under debug_lock */
static atomic_t dongle_read_at[DONGLE_READINGS]; /* uptime ms of the last, 0 before the first */
/* a read under way (to tell one that never came back), and since when (uptime ms) */
static atomic_t dongle_reading[DONGLE_READINGS], dongle_reading_since[DONGLE_READINGS];

static K_THREAD_STACK_ARRAY_DEFINE(dongle_readings_stack, DONGLE_READINGS, DONGLE_READINGS_STACK);
static struct k_work_q dongle_readings_q[DONGLE_READINGS];
static void dongle_readings_cb(struct k_work *work);
static struct k_work_delayable dongle_readings_work[DONGLE_READINGS];

static void dongle_readings_cb(struct k_work *work) {
    const int which = k_work_delayable_from_work(work) == &dongle_readings_work[DONGLE_TEMP] ? DONGLE_TEMP : DONGLE_MV;
    atomic_set(&dongle_reading_since[which], (atomic_val_t)k_uptime_get_32());
    atomic_set(&dongle_reading[which], 1);
    uint8_t err = 0;
    if (which == DONGLE_TEMP) {
        int8_t temp_c = 0;
        const bool known = read_temp(&temp_c, &err);
        K_SPINLOCK(&debug_lock) {
            dongle_readings.temp_known = known;
            dongle_readings.temp_c = temp_c;
            dongle_readings.err[which] = err;
        }
    } else {
        const uint16_t mv = read_vdd_mv(&err);
        K_SPINLOCK(&debug_lock) {
            dongle_readings.mv = mv;
            dongle_readings.err[which] = err;
        }
    }
    atomic_set(&dongle_reading[which], 0);
    atomic_set(&dongle_read_at[which], (atomic_val_t)MAX(k_uptime_get_32(), 1));
}

/*
 * The readings that ask something else and wait for the answer: each link's
 * signal strength (a command to the radio), and how far the dongle has got
 * with each half's charging state. Taken once a second on a
 * thread of their own, so a slow or stuck answer can't hold up a frame on
 * the display queue (a frame drawn after a stuck one would never come,
 * leaving the screen blank). Always, whichever screen shows, so that the
 * signal and the typing speed have a history (FX_HISTORY seconds) when the
 * Keys or Status screen is turned to; but not while the keyboard is idle.
 */
#define READINGS_EVERY_MS 1000
#define READINGS_STACK 1536 /* ~340 B used (build 524) */

static struct {
    struct fx_link link[3]; /* left, right, the computer: up, rssi_known, rssi */
    char half_reads[2][3];
    uint8_t half_err[2];
    bool half_crystal[2];
    int32_t half_build[2];
    int8_t signal_log[3][FX_HISTORY];
    uint8_t wpm_log[FX_HISTORY];
    int8_t conn_log[3][FX_CONN_HISTORY];
    uint16_t conn_seconds; /* into the newest slot */
    int16_t conn_sum[3];   /* its signal readings so far, for their average */
    uint8_t conn_n[3];
    uint16_t mv_log[3][FX_MV_HISTORY];
    uint16_t mv_seconds; /* into the newest slot */
} readings; /* under debug_lock */

static K_THREAD_STACK_DEFINE(readings_stack, READINGS_STACK);
static struct k_work_q readings_q;
static void readings_cb(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(readings_work, readings_cb);

static void readings_cb(struct k_work *work) {
    struct fx_link link[3] = {0};
    struct link_reading reading = {.link = {&link[0], &link[1], &link[2]}};
    bt_conn_foreach(BT_CONN_TYPE_LE, read_link, &reading);
    for (int i = 0; i < 3; i++) {
#if IS_ENABLED(CONFIG_BT_CTLR_CONN_RSSI)
        if (link[i].up) {
            link[i].rssi_err = reading.found[i] ? read_rssi(reading.handle[i], &link[i].rssi) : FX_RSSI_ERR_HANDLE;
            link[i].rssi_known = link[i].rssi_err == 0;
        }
#endif
    }
    /* where the dongle has got to with each half's charging state */
    char half_reads[2][3] = {{0}};
    uint8_t half_err[2] = {0};
#if IS_ENABLED(CONFIG_DONGLE_HALF_INFO)
    dongle_half_info_progress(0, half_reads[0], &half_err[0]);
    dongle_half_info_progress(1, half_reads[1], &half_err[1]);
    const bool half_crystal[2] = {dongle_half_crystal_stuck(0), dongle_half_crystal_stuck(1)};
    const int32_t half_build[2] = {dongle_half_build(0), dongle_half_build(1)};
#else
    const bool half_crystal[2] = {false, false};
    const int32_t half_build[2] = {-1, -1};
#endif
    const bool usb_out = zmk_endpoint_get_selected().transport == ZMK_TRANSPORT_USB;
    /* while the keyboard is idle the panel is off and the halves go on to
     * sleep, dropping their links: the histories wait, rather than fill
     * with links that are only down because the halves are asleep */
    /* a computer asleep counts as idle in the connection history */
    const bool active = zmk_activity_get_state() == ZMK_ACTIVITY_ACTIVE &&
                        !(usb_out && zmk_usb_get_status() == USB_DC_SUSPEND);
    const enum zmk_usb_conn_state usb_state = zmk_usb_get_conn_state();
    uint16_t mv[3] = {0};
#if IS_ENABLED(CONFIG_DONGLE_HALF_INFO)
    mv[0] = dongle_half_millivolts(0);
    mv[1] = dongle_half_millivolts(1);
#endif
    K_SPINLOCK(&debug_lock) {
        memcpy(readings.link, link, sizeof(link));
        memcpy(readings.half_reads, half_reads, sizeof(half_reads));
        memcpy(readings.half_err, half_err, sizeof(half_err));
        memcpy(readings.half_crystal, half_crystal, sizeof(half_crystal));
        memcpy(readings.half_build, half_build, sizeof(half_build));
        /* this second in the histories */
        /* a half away (asleep, updating) is a gap in them, not trouble */
        const bool away[3] = {half_away[0] && !link[0].up, half_away[1] && !link[1].up, false};
        for (int i = 0; i < 3 && active; i++) {
            memmove(readings.signal_log[i], readings.signal_log[i] + 1, FX_HISTORY - 1);
            readings.signal_log[i][FX_HISTORY - 1] = (i == 2 && usb_out) || away[i] ? 0
                                                     : !link[i].up     ? FX_SIGNAL_DOWN
                                                     : link[i].rssi_known ? (int8_t)CLAMP(link[i].rssi, -127, -1)
                                                                          : 0;
        }
        if (active) {
            memmove(readings.wpm_log, readings.wpm_log + 1, FX_HISTORY - 1);
            readings.wpm_log[FX_HISTORY - 1] = (uint8_t)MIN(atomic_get(&wpm), 255);
        }
        /* and in the longer connection history, idle seconds too */
        if (++readings.conn_seconds > FX_CONN_SLOT_S) {
            readings.conn_seconds = 1;
            for (int i = 0; i < 3; i++) {
                memmove(readings.conn_log[i], readings.conn_log[i] + 1, FX_CONN_HISTORY - 1);
                readings.conn_log[i][FX_CONN_HISTORY - 1] = 0;
                readings.conn_sum[i] = 0;
                readings.conn_n[i] = 0;
            }
        }
        for (int i = 0; i < 3; i++) {
            const int8_t now = !active || away[i]     ? FX_CONN_IDLE
                               : i == 2 && usb_out ? (usb_state == ZMK_USB_CONN_HID ? FX_CONN_USB : FX_SIGNAL_DOWN)
                               : !link[i].up          ? FX_SIGNAL_DOWN
                               : link[i].rssi_known   ? (int8_t)CLAMP(link[i].rssi, -127, -2)
                                                      : 0;
            int8_t *slot = &readings.conn_log[i][FX_CONN_HISTORY - 1];
            if (now <= -2 && now != FX_SIGNAL_DOWN && *slot != FX_SIGNAL_DOWN) {
                /* a signal: the slot's average of them, the same readings
                 * the number shows, so the strip agrees with it rather
                 * than catching the one weak second in a minute */
                readings.conn_sum[i] += now;
                readings.conn_n[i]++;
                *slot = (int8_t)((readings.conn_sum[i] - readings.conn_n[i] / 2) / readings.conn_n[i]);
            } else {
                *slot = fx_conn_worse(*slot, now);
            }
        }
        /* and the volts, the latest known in each slot, idle or not */
        if (++readings.mv_seconds > FX_MV_SLOT_S) {
            readings.mv_seconds = 1;
            for (int i = 0; i < 3; i++) {
                memmove(readings.mv_log[i], readings.mv_log[i] + 1, sizeof(readings.mv_log[i][0]) * (FX_MV_HISTORY - 1));
                readings.mv_log[i][FX_MV_HISTORY - 1] = 0;
            }
        }
        mv[2] = dongle_readings.mv;
        for (int i = 0; i < 3; i++) {
            if (mv[i]) {
                readings.mv_log[i][FX_MV_HISTORY - 1] = mv[i];
            }
        }
    }
    k_work_schedule_for_queue(&readings_q, &readings_work, K_MSEC(READINGS_EVERY_MS));
}

/* Each Debug, Keys or Status frame: keep the dongle's own readings coming. */
static void readings_wanted(void) {
    /* the dongle's own: the first at once, then every few seconds (no change if already due) */
    for (int i = 0; i < DONGLE_READINGS; i++) {
        const uint32_t read_at = (uint32_t)atomic_get(&dongle_read_at[i]);
        const uint32_t since = k_uptime_get_32() - read_at;
        k_work_schedule_for_queue(&dongle_readings_q[i], &dongle_readings_work[i],
                                  read_at == 0 || since >= DONGLE_READINGS_EVERY_MS
                                      ? K_NO_WAIT
                                      : K_MSEC(DONGLE_READINGS_EVERY_MS - since));
    }
}

/* A link as read, over what the Debug screen keeps of it (its drops and their reason). */
static struct fx_link mix_link(struct fx_link kept, struct fx_link read) {
    kept.up = read.up;
    kept.rssi_known = read.rssi_known;
    kept.rssi = read.rssi;
    kept.rssi_err = read.rssi_err;
    return kept;
}

/* Why the dongle's own reading `which` isn't shown, for the Debug screen:
 * "TO" under way and not back, "WT" not read yet, "E1".. failed (see
 * read_temp, read_vdd_mv), "NB" not built in; "" when it was read. */
static void dongle_why(char why[3], uint8_t err, int which) {
    const uint32_t since = k_uptime_get_32() - (uint32_t)atomic_get(&dongle_reading_since[which]);
    if (atomic_get(&dongle_reading[which]) && since >= DONGLE_READ_STUCK_MS) {
        strcpy(why, "TO");
    } else if (atomic_get(&dongle_read_at[which]) == 0) {
        strcpy(why, "WT");
    } else if (err == 9) {
        strcpy(why, "NB");
    } else if (err) {
        why[0] = 'E', why[1] = (char)('0' + err % 10), why[2] = '\0';
    } else {
        why[0] = '\0';
    }
}

static void read_stacks(struct fx_debug *d);

static void read_debug(void) {
    K_SPINLOCK(&debug_lock) {
        debug_shown = debug;
    }
    struct fx_debug *d = &debug_shown;
    d->uptime_s = (uint32_t)(k_uptime_get() / 1000);
    d->firmware = FIRMWARE_BUILD;
    d->reset_cause = reset_cause;
    d->crash = last_crash;
    d->crash_code = last_crash_code;
    d->crash_pc = last_crash_pc;
    d->activity = (uint8_t)zmk_activity_get_state();
    d->wpm = (uint16_t)atomic_get(&wpm);
    read_keys(d);
    d->usb = (uint8_t)zmk_usb_get_conn_state();
    d->usb_asleep = zmk_usb_get_status() == USB_DC_SUSPEND;

#if IS_ENABLED(CONFIG_SYS_HEAP_RUNTIME_STATS) && !IS_ENABLED(CONFIG_LV_Z_MEM_POOL_HEAP_LIB_C)
    struct sys_memory_stats heap = {0};
    lvgl_heap_stats(&heap);
    const size_t total = heap.allocated_bytes + heap.free_bytes;
    if (total > 0) {
        d->heap_known = true;
        d->heap_used = (uint8_t)(heap.allocated_bytes * 100 / total);
        d->heap_peak = (uint8_t)MIN(heap.max_allocated_bytes * 100 / total, 100);
    }
#endif
    read_stacks(d);

    /* the links, signal strengths and the halves' charging reads: from the
     * readings thread, as last read */
    K_SPINLOCK(&debug_lock) {
        d->half[0] = mix_link(d->half[0], readings.link[0]);
        d->half[1] = mix_link(d->half[1], readings.link[1]);
        d->host = mix_link(d->host, readings.link[2]);
        memcpy(d->half_reads, readings.half_reads, sizeof(d->half_reads));
        memcpy(d->half_err, readings.half_err, sizeof(d->half_err));
        memcpy(d->half_crystal, readings.half_crystal, sizeof(d->half_crystal));
        memcpy(d->half_build, readings.half_build, sizeof(d->half_build));
        memcpy(d->signal_log, readings.signal_log, sizeof(d->signal_log));
        memcpy(d->wpm_log, readings.wpm_log, sizeof(d->wpm_log));
        memcpy(d->conn_log, readings.conn_log, sizeof(d->conn_log));
        memcpy(d->mv_log, readings.mv_log, sizeof(d->mv_log));
        d->dongle_mv = dongle_readings.mv;
        d->dongle_temp_known = dongle_readings.temp_known;
        d->dongle_temp_c = dongle_readings.temp_c;
        dongle_why(d->dongle_temp_why, dongle_readings.err[DONGLE_TEMP], DONGLE_TEMP);
        dongle_why(d->dongle_mv_why, dongle_readings.err[DONGLE_MV], DONGLE_MV);
    }
    readings_wanted();
    /* each half's battery volts and average draw */
    for (int half = 0; half < 2; half++) {
#if IS_ENABLED(CONFIG_DONGLE_HALF_INFO)
        d->half_mv[half] = dongle_half_millivolts(half);
        d->drain_hundredths_mw[half] = dongle_half_drain_hundredths_mw(half, &d->drain_rough[half]);
        d->battery_estimate[half] = dongle_half_charge_estimate(half, &d->estimating[half]);
#else
        d->drain_hundredths_mw[half] = -1;
#endif
    }
#if IS_ENABLED(CONFIG_ZMK_USB)
    d->usb_reports = dongle_usb_reports_sent();
    d->usb_errors = (uint16_t)MIN(dongle_usb_reports_failed(), UINT16_MAX);
#endif
}

#if IS_ENABLED(CONFIG_DONGLE_SCREEN_FX_FRAME_RATE)
static uint32_t clock_us(void) { return k_cyc_to_us_floor32(k_cycle_get_32()); }
#endif

/*
 * The panel's link. The bands go to the ST7789 straight through its MIPI
 * DBI bus, not display_write: from a thread of their own (the wire), so
 * that one band is on the wire while the sending thread doubles the next
 * into the other half of `band`, and a frame's sending takes the longer of
 * the two, not both. Bands one under the other with the same columns go in
 * one window (one CASET/RASET/RAMWR), the panel carrying on down it.
 * Nothing else writes to the panel meanwhile: LVGL is parked, and waits
 * for wait_sent like everything else.
 */
#define PANEL_NODE DT_CHOSEN(zephyr_display)
BUILD_ASSERT(DT_NODE_HAS_COMPAT(PANEL_NODE, sitronix_st7789v), "the panel's link is written for the ST7789V");
#define PANEL_CASET 0x2a
#define PANEL_RASET 0x2b
#define PANEL_RAMWR 0x2c
#define WIRE_STACK 1024
#define PART_ROWS (BAND_ROWS / 2) /* frame rows in each half of `band` */
#define PART_PIXELS (BAND_PIXELS / 2)

static const struct device *const panel_bus = DEVICE_DT_GET(DT_PARENT(PANEL_NODE));
static const struct mipi_dbi_config panel_bus_config = MIPI_DBI_CONFIG_DT(
    PANEL_NODE,
    SPI_OP_MODE_MASTER | (DT_STRING_UPPER_TOKEN(PANEL_NODE, mipi_mode) == MIPI_DBI_MODE_SPI_4WIRE ? SPI_WORD_SET(8)
                                                                                                 : SPI_WORD_SET(9)),
    0);

struct wire_job {
    const uint16_t *pixels;
    uint16_t x, y, width, height; /* panel pixels */
    bool window;                  /* a new one, from here down */
};

K_MSGQ_DEFINE(wire_jobs, sizeof(struct wire_job), 2, 4);
/* the halves of `band` free to fill, taken in turn */
static K_SEM_DEFINE(wire_free, 2, 2);
static K_THREAD_STACK_DEFINE(wire_stack, WIRE_STACK);
static struct k_thread wire_thread;
static int wire_next;                   /* the half to fill next */
/* where the picture starts in the panel's memory: the devicetree's
 * offsets, swapped while the panel is turned a quarter (the module turns
 * it at start-up, and its driver swaps them so) */
static uint16_t wire_off_x, wire_off_y;
static int16_t wire_x = -1, wire_w, wire_y; /* the window open, and where the panel is down it */
#if IS_ENABLED(CONFIG_DONGLE_SCREEN_FX_FRAME_RATE)
/* this frame's sending, microseconds: the wire busy, the sending thread
 * waiting for a half of `band` */
static uint32_t spi_us, stall_us;
#endif

static int panel_command(uint8_t command, uint16_t from, uint16_t to) {
    const uint16_t range[2] = {sys_cpu_to_be16(from), sys_cpu_to_be16(to)};
    return mipi_dbi_command_write(panel_bus, &panel_bus_config, command, (const uint8_t *)range, sizeof(range));
}

static void wire_loop(void *a, void *b, void *c) {
    for (;;) {
        struct wire_job job;
        k_msgq_get(&wire_jobs, &job, K_FOREVER);
#if IS_ENABLED(CONFIG_DONGLE_SCREEN_FX_FRAME_RATE)
        const uint32_t from = clock_us();
#endif
        if (job.window) {
            const uint16_t x = job.x + wire_off_x, y = job.y + wire_off_y;
            panel_command(PANEL_CASET, x, x + job.width - 1);
            panel_command(PANEL_RASET, y, wire_off_y + PANEL_H - 1);
            mipi_dbi_command_write(panel_bus, &panel_bus_config, PANEL_RAMWR, NULL, 0);
        }
        struct display_buffer_descriptor desc = {
            .buf_size = job.width * job.height * sizeof(*band),
            .width = job.width,
            .height = job.height,
            .pitch = job.width,
        };
        mipi_dbi_write_display(panel_bus, &panel_bus_config, (const uint8_t *)job.pixels, &desc,
                               PIXEL_FORMAT_RGB_565);
#if IS_ENABLED(CONFIG_DONGLE_SCREEN_FX_FRAME_RATE)
        spi_us += clock_us() - from;
#endif
        k_sem_give(&wire_free);
    }
}

/* A half of `band` to fill with the next pixels, once the wire is done with it. */
static uint16_t *wire_take(void) {
#if IS_ENABLED(CONFIG_DONGLE_SCREEN_FX_FRAME_RATE)
    const uint32_t from = clock_us();
    k_sem_take(&wire_free, K_FOREVER);
    stall_us += clock_us() - from;
#else
    k_sem_take(&wire_free, K_FOREVER);
#endif
    uint16_t *half = band + wire_next * PART_PIXELS;
    wire_next ^= 1;
    return half;
}

/* Onto the wire with it: width x height panel pixels at (x, y). */
static void wire_put(const uint16_t *pixels, int x, int y, int width, int height) {
    const struct wire_job job = {
        .pixels = pixels,
        .x = x,
        .y = y,
        .width = width,
        .height = height,
        .window = x != wire_x || width != wire_w || y != wire_y,
    };
    wire_x = x;
    wire_w = width;
    wire_y = y + height;
    k_msgq_put(&wire_jobs, &job, K_FOREVER);
}

/* Until all of it is out; the next goes in a window of its own (something
 * else may talk to the panel in between). */
static void wire_wait(void) {
    k_sem_take(&wire_free, K_FOREVER);
    k_sem_take(&wire_free, K_FOREVER);
    k_sem_give(&wire_free);
    k_sem_give(&wire_free);
    wire_x = -1;
}

/*
 * Sending a frame. The SPI link takes ~34 ms a frame, most of it waiting on
 * the panel, so the frame is sent from a thread of its own while the
 * display queue draws the next one. What it sends is `shown` (copied from
 * the frame first), so the next frame can be drawn into `frame`
 * meanwhile. Anything else that touches `shown`, the palette, the status
 * text, `band` or the panel (LVGL included: our memory is its buffer)
 * waits for it first (wait_sent).
 */
#define BANDS (FX_H / BAND_ROWS)
#define SEND_STACK 1024

static struct {
    int16_t x0, x1; /* the frame columns to send, none if x1 < x0 */
    bool text;      /* with the status text over them */
    bool smooth;    /* doubled with fx_smooth_rows, not as blocks */
} send_band[BANDS];

static K_SEM_DEFINE(send_go, 0, 1);
static K_SEM_DEFINE(send_idle, 1, 1);
static K_THREAD_STACK_DEFINE(send_stack, SEND_STACK);
static struct k_thread send_thread;
#if IS_ENABLED(CONFIG_DONGLE_SCREEN_FX_FRAME_RATE)
/* the last frame's sending, microseconds: all of it, the wire busy, and
 * the sending thread waiting on the wire */
static uint32_t sent_us, sent_spi_us, sent_stall_us;
#endif

/* Until the frame being sent is out. */
static void wait_sent(void) {
    k_sem_take(&send_idle, K_FOREVER);
    k_sem_give(&send_idle);
}

static void send_bands(void) {
    for (int b = 0; b < BANDS; b++) {
        const int x0 = send_band[b].x0, x1 = send_band[b].x1;
        if (x1 < x0) {
            continue;
        }
        const int width = (x1 - x0 + 1) * 2;
        for (int top = b * BAND_ROWS; top < (b + 1) * BAND_ROWS; top += PART_ROWS) {
            uint16_t *const half = wire_take();
            uint16_t *out = half;
            for (int y = top; y < top + PART_ROWS; y++) {
                const uint8_t *in = &shown[y * FX_W + x0];
                /* each pixel twice across and twice down: one 32-bit word (the
                 * same colour twice) into each of the two rows. band's halves
                 * are 4-byte aligned and width is even, so both rows are too */
                uint32_t *row0 = (uint32_t *)out, *row1 = (uint32_t *)(out + width);
                if (send_band[b].smooth) {
                    fx_smooth_rows(shown, y, x0, x1, palette, out, out + width);
                } else {
                    for (int x = 0; x < width / 2; x++) {
                        const uint32_t c = palette[in[x]];
                        row0[x] = row1[x] = c | c << 16;
                    }
                }
                if (send_band[b].text) {
                    overlay_blend_row(out, x0 * 2, y * 2, width);
                    overlay_blend_row(out + width, x0 * 2, y * 2 + 1, width);
                }
                out += width * 2;
            }
            wire_put(half, x0 * 2, top * 2, width, PART_ROWS * 2);
        }
    }
    wire_wait();
}

/* The whole frame as a transition has it: its rows worked out band by band
 * and sent. */
static void transition_bands(const struct fx_transition *tr) {
    static uint16_t line[FX_W];

    for (int top = 0; top < FX_H; top += PART_ROWS) {
        /* the text stays where it is, so not over a picture that is closing */
        const bool text = overlay && !plain && tr->kind != FX_TR_CRT_OFF && top <= overlay_frame_row1() &&
                          top + PART_ROWS > overlay_frame_row0();
        uint16_t *const half = wire_take();
        uint16_t *out = half;
        for (int y = top; y < top + PART_ROWS; y++) {
            fx_transition_row(tr, y, line);
            uint32_t *row0 = (uint32_t *)out, *row1 = (uint32_t *)(out + PANEL_W);
            for (int x = 0; x < FX_W; x++) {
                const uint32_t c = sys_cpu_to_be16(line[x]);
                row0[x] = row1[x] = c | c << 16;
            }
            if (text) {
                overlay_blend_row(out, 0, y * 2, PANEL_W);
                overlay_blend_row(out + PANEL_W, 0, y * 2 + 1, PANEL_W);
            }
            out += PANEL_W * 2;
        }
        wire_put(half, 0, top * 2, PANEL_W, PART_ROWS * 2);
    }
    wire_wait();
}

/* what the sending thread is to send next: send_bands, or this transition */
static struct fx_transition send_tr;
static bool send_transition;

static void send_any(void) {
    if (send_transition) {
        transition_bands(&send_tr);
    } else {
        send_bands();
    }
}

static void send_loop(void *a, void *b, void *c) {
    for (;;) {
        k_sem_take(&send_go, K_FOREVER);
#if IS_ENABLED(CONFIG_DONGLE_SCREEN_FX_FRAME_RATE)
        const uint32_t from = clock_us();
        spi_us = stall_us = 0;
        send_any();
        sent_us = clock_us() - from;
        sent_spi_us = spi_us;
        sent_stall_us = stall_us;
#else
        send_any();
#endif
        k_sem_give(&send_idle);
    }
}

/* Started once: the sending thread just above the display queue's
 * priority, so that it gets the CPU back as soon as the wire takes a half
 * of `band`, and the wire above that, to start the next half the moment
 * the last is out. */
static bool sending_started;

static void start_sending(void) {
    if (sending_started) {
        return;
    }
    sending_started = true;
    struct display_capabilities caps;
    display_get_capabilities(panel, &caps);
    const bool turned = caps.current_orientation == DISPLAY_ORIENTATION_ROTATED_90 ||
                        caps.current_orientation == DISPLAY_ORIENTATION_ROTATED_270;
    wire_off_x = turned ? DT_PROP_OR(PANEL_NODE, y_offset, 0) : DT_PROP_OR(PANEL_NODE, x_offset, 0);
    wire_off_y = turned ? DT_PROP_OR(PANEL_NODE, x_offset, 0) : DT_PROP_OR(PANEL_NODE, y_offset, 0);
    const int prio = k_thread_priority_get(&zmk_display_work_q()->thread) - 1;
    k_thread_create(&wire_thread, wire_stack, K_THREAD_STACK_SIZEOF(wire_stack), wire_loop, NULL, NULL, NULL,
                    prio - 1, 0, K_NO_WAIT);
    k_thread_name_set(&wire_thread, "screen_fx_wire");
    k_thread_create(&send_thread, send_stack, K_THREAD_STACK_SIZEOF(send_stack), send_loop, NULL, NULL, NULL,
                    prio, 0, K_NO_WAIT);
    k_thread_name_set(&send_thread, "screen_fx_send");
}

/* How much of each of our own threads' stacks has been used at its
 * deepest, for Debug (fx_debug.stack_used, in FX_STACK_* order): the
 * stacks are filled with a pattern at the start (CONFIG_INIT_STACKS) and
 * looked through for how far it has been written over, once a second. */
static void read_stacks(struct fx_debug *d) {
#if IS_ENABLED(CONFIG_INIT_STACKS) && IS_ENABLED(CONFIG_THREAD_STACK_INFO)
    static uint32_t read_at;
    static uint8_t used[FX_STACKS];
    const uint32_t now = k_uptime_get_32();
    if (read_at == 0 || now - read_at >= 1000) {
        read_at = MAX(now, 1);
        const struct k_thread *const threads[FX_STACKS] = {
            [FX_STACK_DISPLAY] = &zmk_display_work_q()->thread,
            [FX_STACK_SEND] = sending_started ? &send_thread : NULL,
            [FX_STACK_WIRE] = sending_started ? &wire_thread : NULL,
            [FX_STACK_READ] = &readings_q.thread,
            [FX_STACK_MV] = &dongle_readings_q[DONGLE_MV].thread,
            [FX_STACK_TEMP] = &dongle_readings_q[DONGLE_TEMP].thread,
        };
        for (int i = 0; i < FX_STACKS; i++) {
            size_t unused;
            const size_t size = threads[i] != NULL ? threads[i]->stack_info.size : 0;
            used[i] = size > 0 && k_thread_stack_space_get(threads[i], &unused) == 0
                          ? (uint8_t)MAX((size - unused) * 100 / size, 1)
                          : 0;
        }
    }
    memcpy(d->stack_used, used, sizeof(used));
#endif
}

/* Send what changed in the frame (or all of it) to the panel, from the
 * sending thread: only after wait_sent. */
static void show_frame(void) {
    const bool smooth = fx_smooths(screen - 1);
    /* smoothed or not, every pixel of the panel can change */
    static bool was_smooth;
    redraw_all |= smooth != was_smooth;
    was_smooth = smooth;
    for (int b = 0; b < BANDS; b++) {
        const int top = b * BAND_ROWS;
        int x0 = 0, x1 = FX_W - 1;
        const bool text = overlay && !plain && top <= overlay_frame_row1() && top + BAND_ROWS > overlay_frame_row0();

        if (!redraw_all) {
            /* the columns this band differs in */
            x0 = FX_W;
            x1 = -1;
            /* smoothed, a pixel's look also hangs on the rows above and below it */
            const int from = smooth && top > 0 ? top - 1 : top;
            const int to = smooth && top + BAND_ROWS < FX_H ? top + BAND_ROWS + 1 : top + BAND_ROWS;
            for (int y = from; y < to; y++) {
                const uint8_t *now = &frame[y * FX_W], *was = &shown[y * FX_W];
                for (int x = 0; x < x0; x++) {
                    if (now[x] != was[x]) {
                        x0 = x;
                        break;
                    }
                }
                for (int x = FX_W - 1; x > x1; x--) {
                    if (now[x] != was[x]) {
                        x1 = x;
                        break;
                    }
                }
            }
            /* and on the columns either side */
            if (smooth && x1 >= x0) {
                x0 = MAX(x0 - 1, 0);
                x1 = MIN(x1 + 1, FX_W - 1);
            }
            /* text that pulses, flashes or fades changes with the picture under it still */
            if (text) {
                x0 = MIN(x0, text_x0);
                x1 = MAX(x1, text_x1);
            }
        }
        send_band[b].x0 = x0;
        send_band[b].x1 = x1;
        send_band[b].text = text;
        send_band[b].smooth = smooth;
    }
    fx_copy(shown, frame, PIXELS);
    redraw_all = false;
    text_x0 = FX_W;
    text_x1 = -1;
    send_transition = false;
    k_sem_take(&send_idle, K_FOREVER);
    k_sem_give(&send_go);
}

/* The transition the frame is shown through, if it is: the panel going off
 * or coming on, or else a screensaver stage's. On the way out `tr` is filled
 * in from the first key, for the screensaver to film its own way there
 * (fx_transition_step), though the frame only goes through it from
 * FX_SAVER_DETUNE_FROM_MS. */
static bool stage_transition(uint32_t now, struct fx_transition *tr) {
    uint32_t into = now - stage_at;
    uint32_t length;

    *tr = (struct fx_transition){0};

    if (power != POWER_STEADY) {
        tr->kind = power == POWER_GOING_OFF ? FX_TR_CRT_OFF : FX_TR_STATIC;
        length = power == POWER_GOING_OFF ? FX_POWER_OFF_MS : FX_POWER_ON_MS;
        tr->t = MIN((float)(now - power_at) / length, 1.0f);
        tr->frame = stage_frames;
        tr->fb = frame;
        tr->old = shown;
        tr->palette = native_palette;
        tr->old_palette = old_palette;
        return true;
    }
    switch (saver) {
    case SAVER_IN:
        tr->kind = fx_saver_way_in(screen - 1);
        length = FX_SAVER_IN_MS;
        break;
    case SAVER_OUT:
        tr->kind = FX_TR_DETUNE;
        length = FX_SAVER_OUT_MS;
        break;
    case SAVER_CUT:
        tr->kind = FX_TR_TUNE;
        length = FX_SAVER_TUNE_MS;
        break;
    default:
        return false;
    }
    tr->t = MIN((float)into / length, 1.0f);
    tr->frame = stage_frames;
    tr->fb = frame;
    tr->old = shown;
    tr->palette = native_palette;
    tr->old_palette = old_palette;
    /* before the breakup nothing shows: the ordinary way is quicker */
    return saver != SAVER_OUT || into >= FX_SAVER_DETUNE_FROM_MS;
}

/* Send the whole frame to the panel as a transition has it: from the
 * sending thread, from a copy, if there is memory for one; else here. Only
 * after wait_sent. Every pixel can change, and `shown` is left alone. */
static void show_transition(struct fx_transition *tr) {
    if (keep != NULL) {
        fx_transition_keep(tr, keep);
        send_tr = *tr;
        send_transition = true;
        k_sem_take(&send_idle, K_FOREVER);
        k_sem_give(&send_go);
    } else {
        transition_bands(tr);
    }
    text_x0 = FX_W;
    text_x1 = -1;
    redraw_all = true; /* for the first frame after it */
}

/* Send the frame: through the transition, if one is showing. */
static void present(uint32_t now) {
    struct fx_transition tr;
    wait_sent();
    if (stage_transition(now, &tr)) {
        show_transition(&tr);
    } else {
        show_frame();
    }
    stage_frames++;
}

static void schedule_frame(uint32_t delay_ms) {
    k_work_reschedule_for_queue(zmk_display_work_q(), &frame_work, K_MSEC(delay_ms));
}

/*
 * Lay the animation's pictures out in the LVGL drawing buffer that is free.
 * Only once LVGL has finished drawing and sending the empty screen (the
 * TAKEOVER_MS wait): after that it has no reason to touch either buffer.
 */
static bool borrow_memory(void) {
    lv_display_t *display = lv_display_get_default();
    lv_draw_buf_t *buf = display != NULL ? lv_display_get_buf_active(display) : NULL;
    const size_t needed = 3 * PIXELS + BAND_PIXELS * sizeof(*band);

    if (buf == NULL || buf->data == NULL || buf->data_size < needed) {
        LOG_ERR("screen fx: no LVGL buffer of %u bytes to borrow", (unsigned int)needed);
        return false;
    }
    start_sending();
    keep = NULL;
#ifdef HAS_SECOND_BUFFER
    /* LVGL draws in neither of its buffers while it is parked */
    lv_draw_buf_t *other = display->buf_1 == buf ? display->buf_2 : display->buf_1;
    if (other != NULL && other != buf && other->data != NULL && other->data_size >= fx_transition_keep_bytes()) {
        keep = (void *)ROUND_UP((uintptr_t)other->data, 4);
        if ((uint8_t *)keep + fx_transition_keep_bytes() > other->data + other->data_size) {
            keep = NULL;
        }
    }
#endif
    if (keep == NULL) {
        LOG_WRN("screen fx: no second LVGL buffer, transitions wait on the panel");
    }
    /* and after the transitions' copy, room for a picture an animation keeps
     * (Showroom's backdrop); LVGL drew here since it was last set, so again */
    uint8_t *spare = NULL;
#ifdef HAS_SECOND_BUFFER
    if (keep != NULL) {
        spare = (uint8_t *)ROUND_UP((uintptr_t)keep + fx_transition_keep_bytes(), 4);
        if (spare + PIXELS > other->data + other->data_size) {
            spare = NULL;
        }
    }
#endif
    fx_set_spare(spare);
    frame = buf->data;
    shown = frame + PIXELS;
    fx_set_canvas(shown + PIXELS);
#if IS_ENABLED(CONFIG_DONGLE_SCREEN_FX_FRAME_RATE)
    fx_set_clock(clock_us);
#endif
    band = (uint16_t *)(shown + 2 * PIXELS); /* 3 * PIXELS is a multiple of 4 */
    /* the frame rate (measuring) takes the status text's place at the bottom */
    overlay = !IS_ENABLED(CONFIG_DONGLE_SCREEN_FX_FRAME_RATE) && buf->data_size >= needed + OVERLAY_BYTES;
    if (overlay) {
        overlay_set_memory(buf->data + needed);
    } else if (!IS_ENABLED(CONFIG_DONGLE_SCREEN_FX_FRAME_RATE)) {
        LOG_WRN("screen fx: no room for the status text");
    }
    return true;
}

/* The board as it is, for the Keys and Status screens (boards.h): this
 * dongle's own, or on a shared dongle the board in use (board_shape). */
#if IS_ENABLED(CONFIG_SHIELD_WATERFOWL_DONGLE)
#define BOARD_SHAPE FX_BOARD_WATERFOWL
#elif IS_ENABLED(CONFIG_SHIELD_SPLITKB_AURORA_CORNE_DONGLE)
#define BOARD_SHAPE FX_BOARD_CORNE
#elif IS_ENABLED(CONFIG_SHIELD_FORAGER_DONGLE)
#define BOARD_SHAPE FX_BOARD_FORAGER
#else
#define BOARD_SHAPE FX_BOARD_URCHIN
#endif

/* A board as the halves name it (HALF_BOARD_*) as the screens do (FX_BOARD_*). */
static int shape_of(int half_board) {
    switch (half_board) {
    case HALF_BOARD_URCHIN:
        return FX_BOARD_URCHIN;
    case HALF_BOARD_FORAGER:
        return FX_BOARD_FORAGER;
    case HALF_BOARD_WATERFOWL:
        return FX_BOARD_WATERFOWL;
    case HALF_BOARD_CORNE:
        return FX_BOARD_CORNE;
    default:
        return -1;
    }
}

static int board_shape(void) {
    const int shape = shape_of(shared_dongle_board());
    return shape >= 0 ? shape : BOARD_SHAPE;
}

#if IS_ENABLED(CONFIG_SHARED_DONGLE)
/* Every board the shared dongle has, for the Boards screen: by its slots,
 * in their order, a half the dongle has been told the board of. */
static struct fx_boards boards_seen;

static void read_boards(void) {
    struct fx_boards *bs = &boards_seen;
    memset(bs, 0, sizeof(*bs));
    const int in_use = shared_dongle_board();
    for (int slot = 0; slot < ZMK_SPLIT_CENTRAL_PERIPHERAL_COUNT; slot++) {
        const int board = shared_dongle_slot_board(slot), shape = shape_of(board);
        if (shape < 0) {
            continue;
        }
        struct fx_board_seen *b = NULL;
        for (int i = 0; i < bs->n; i++) {
            b = bs->board[i].board == shape ? &bs->board[i] : b;
        }
        if (b == NULL) {
            if (bs->n == FX_MAX_BOARDS) {
                continue;
            }
            b = &bs->board[bs->n++];
            b->board = (int8_t)shape;
            b->in_use = board == in_use;
        }
        const int side = shared_dongle_slot_side(slot);
        const bool up = (atomic_get(&halves_connected) & BIT(slot)) != 0;
        if (b->up[side] && !up) {
            continue; /* a connected one before one that isn't */
        }
        b->paired[side] = true;
        b->up[side] = up;
        uint8_t level = 0;
        zmk_split_central_get_peripheral_battery_level(slot, &level);
        b->battery[side] = level;
#if IS_ENABLED(CONFIG_DONGLE_HALF_INFO)
        b->charging[side] = dongle_slot_charging(slot);
#endif
    }
    const int pairing_s = shared_dongle_pairing_s();
    bs->pairing_s = (uint8_t)MIN(pairing_s, 255);
}
#endif

/* Where each key position is on the board (row << 8 | column), so the
 * animations put a key on the side of the screen it is on; and which key
 * position pressing each encoder is, in the order of its &sensors (the
 * halves' own order), so the Keys and Debug screens draw those keys as
 * knobs, -1 for an encoder with no push. The positions are the board's own:
 * on a shared dongle, the board in use's, which the screens get keys in
 * (shared_dongle_local_position). */
#define PLACE(row, col) ((row) << 8 | (col))
/* left, right: in place of the outer thumb keys */
static const int8_t corne_encoders[] = {36, 41};
#if IS_ENABLED(CONFIG_SHARED_DONGLE)
/* the Urchin's and the Forager's: three rows of ten, two thumb keys a side */
static const uint16_t places_34[] = {
    PLACE(0, 0), PLACE(0, 1), PLACE(0, 2), PLACE(0, 3), PLACE(0, 4), PLACE(0, 5), PLACE(0, 6), PLACE(0, 7), PLACE(0, 8), PLACE(0, 9),
    PLACE(1, 0), PLACE(1, 1), PLACE(1, 2), PLACE(1, 3), PLACE(1, 4), PLACE(1, 5), PLACE(1, 6), PLACE(1, 7), PLACE(1, 8), PLACE(1, 9),
    PLACE(2, 0), PLACE(2, 1), PLACE(2, 2), PLACE(2, 3), PLACE(2, 4), PLACE(2, 5), PLACE(2, 6), PLACE(2, 7), PLACE(2, 8), PLACE(2, 9),
    PLACE(3, 3), PLACE(3, 4), PLACE(3, 5), PLACE(3, 6),
};
/* the Aurora's: three rows of twelve, three thumb keys a side
 * (splitkb_aurora_corne_dongle.overlay's 6-column transform) */
static const uint16_t places_corne[] = {
    PLACE(0, 0), PLACE(0, 1), PLACE(0, 2), PLACE(0, 3), PLACE(0, 4), PLACE(0, 5),
    PLACE(0, 6), PLACE(0, 7), PLACE(0, 8), PLACE(0, 9), PLACE(0, 10), PLACE(0, 11),
    PLACE(1, 0), PLACE(1, 1), PLACE(1, 2), PLACE(1, 3), PLACE(1, 4), PLACE(1, 5),
    PLACE(1, 6), PLACE(1, 7), PLACE(1, 8), PLACE(1, 9), PLACE(1, 10), PLACE(1, 11),
    PLACE(2, 0), PLACE(2, 1), PLACE(2, 2), PLACE(2, 3), PLACE(2, 4), PLACE(2, 5),
    PLACE(2, 6), PLACE(2, 7), PLACE(2, 8), PLACE(2, 9), PLACE(2, 10), PLACE(2, 11),
    PLACE(3, 3), PLACE(3, 4), PLACE(3, 5), PLACE(3, 6), PLACE(3, 7), PLACE(3, 8),
};
static const uint16_t *key_places_of(int shape, int *count) {
    if (shape == FX_BOARD_CORNE) {
        *count = ARRAY_SIZE(places_corne);
        return places_corne;
    }
    /* the Waterfowl's isn't mapped on the shared dongle yet */
    *count = ARRAY_SIZE(places_34);
    return places_34;
}
#else
/* from the matrix transform this dongle's keymap goes by (the physical
 * layout's if it has one, as ZMK does) */
#if DT_HAS_CHOSEN(zmk_physical_layout)
#define KEY_TRANSFORM DT_PHANDLE(DT_CHOSEN(zmk_physical_layout), transform)
#elif DT_HAS_CHOSEN(zmk_matrix_transform)
#define KEY_TRANSFORM DT_CHOSEN(zmk_matrix_transform)
#endif
#ifdef KEY_TRANSFORM
static const uint16_t key_places[] = DT_PROP(KEY_TRANSFORM, map);
static const uint16_t *key_places_of(int shape, int *count) {
    *count = ARRAY_SIZE(key_places);
    return key_places;
}
#else
static const uint16_t *key_places_of(int shape, int *count) {
    *count = 0;
    return NULL;
}
#endif
/* left roller, left dial, right dial, right roller: the rollers' pushes at
 * the outer ends of the bottom row, the dials' inside them */
static const int8_t waterfowl_encoders[] = {30, 34, 35, 39};
#endif
#undef PLACE

static const int8_t *encoder_keys_of(int shape, int *count) {
    switch (shape) {
    case FX_BOARD_CORNE:
        *count = ARRAY_SIZE(corne_encoders);
        return corne_encoders;
#if !IS_ENABLED(CONFIG_SHARED_DONGLE)
    case FX_BOARD_WATERFOWL:
        *count = ARRAY_SIZE(waterfowl_encoders);
        return waterfowl_encoders;
#endif
    default:
        *count = 0;
        return NULL;
    }
}

/* ZMK's positive turn is anticlockwise on the Waterfowl's, as the knob is seen */
static int encoder_turn_sign(int shape) { return shape == FX_BOARD_WATERFOWL ? -1 : 1; }

static int board_shown = -1; /* the shape the animation showing was started with */

static void begin_animation(void) {
    if (saver == SAVER_IN) {
        /* the still it comes in over: what was showing, or black */
        if (saver_over_module) {
            memset(shown, 0, PIXELS);
            memset(old_palette, 0, sizeof(old_palette));
        } else {
            memcpy(old_palette, native_palette, sizeof(old_palette));
        }
    }
    uint16_t *const native = native_palette;
    board_shown = board_shape();
    int count;
    const uint16_t *const places = key_places_of(board_shown, &count);
    fx_set_keys(places, count);
    fx_set_board(board_shown);
    const int8_t *const knobs = encoder_keys_of(board_shown, &count);
    fx_set_encoders(knobs, count);
    fx_set_scheme(atomic_get(&wanted_theme));
    fx_start(screen - 1, native);
    overlay_set_theme(fx_theme(screen - 1));
    is_debug = fx_is_debug(screen - 1);
    plain = is_debug || fx_shows_keys(screen - 1);
    for (int i = 0; i < 256; i++) {
        palette[i] = sys_cpu_to_be16(native[i]);
    }
    /* nothing typed before this screen came up belongs on it */
    K_SPINLOCK(&keys_lock) {
        n_keys = 0;
    }
    redraw_all = true;
    last_frame_at = fps_at = k_uptime_get_32();
    frames_since = 0;
    status_at = last_frame_at - STATUS_MS;
    if (saver == SAVER_IN) {
        energy = 0;
    }
    if (saver != SAVER_OFF) {
        stage_at = last_frame_at;
        stage_frames = 0;
        fx_transition_begin(saver == SAVER_IN ? fx_saver_way_in(screen - 1) : FX_TR_TUNE);
    }
}

static void apply_cb(struct k_work *work);
static K_WORK_DEFINE(apply_work, apply_cb);

static void request_apply(void);

/* The screensaver is over. A Screen key may have moved on meanwhile. */
static void saver_done(void) {
    saver = SAVER_OFF;
    redraw_all = true;
    if (atomic_get(&wanted_screen) != screen) {
        request_apply();
    }
}

/* The wanted screen comes back: an animation cuts in over the still in
 * `shown` (whose palette is in old_palette); the module's screen just does. */
static void saver_cut(void) {
    wait_sent(); /* the panel may go back to LVGL, and `shown` is the still */
    screen = atomic_get(&wanted_screen);
    if (screen == 0) {
        saver = SAVER_OFF;
        lv_screen_load(module_screen);
        lv_obj_invalidate(module_screen);
        return;
    }
    saver = SAVER_CUT;
    start_pending = true;
    schedule_frame(0);
}

/* Move the screensaver on a stage when it is time. True if this frame
 * isn't to be drawn: another screen is being started. */
static bool saver_step(uint32_t now) {
    const uint32_t into = now - stage_at;
    const bool key = (int32_t)((uint32_t)atomic_get(&last_key_at) - saver_began_at) > 0;

    switch (saver) {
    case SAVER_IN:
        if (key) {
            /* what is left of the screen's own picture is the still */
            saver_cut();
            return true;
        }
        if (into >= FX_SAVER_IN_MS) {
            saver = SAVER_ON;
        }
        break;
    case SAVER_ON:
        if (key) {
            saver = SAVER_OUT;
            stage_at = now;
            stage_frames = 0;
            fx_transition_begin(FX_TR_DETUNE);
        }
        break;
    case SAVER_OUT:
        if (into >= FX_SAVER_OUT_MS) {
            wait_sent(); /* nothing being sent may still read them */
            memcpy(shown, frame, PIXELS);
            memcpy(old_palette, native_palette, sizeof(old_palette));
            saver_cut();
            return true;
        }
        break;
    case SAVER_CUT:
        if (into >= FX_SAVER_TUNE_MS) {
            saver_done();
        }
        break;
    }
    return false;
}

static void frame_cb(struct k_work *work) {
    if (screen == 0 || atomic_get(&paused)) {
        return;
    }
    atomic_inc(&frames_begun);
#if IS_ENABLED(CONFIG_SHARED_DONGLE)
    if (!start_pending && saver == SAVER_OFF && board_shown >= 0 && board_shape() != board_shown) {
        start_pending = true; /* another board in use: the animation again, with it */
    }
#endif
    if (start_pending) {
        /* that changes `shown`, the palette and the panel's owner; the
         * screensaver's stages wait where they do (saver_step), so that the
         * screensaver and its transitions are drawn while the last frame is
         * still being sent, as the other screens are */
        wait_sent();
    }

    if (start_pending) {
        if (!borrow_memory()) {
            /* back to the module's screen */
            first_picture();
            saver = SAVER_OFF;
            atomic_set(&wanted_screen, 0);
            k_work_submit_to_queue(zmk_display_work_q(), &apply_work);
            return;
        }
        begin_animation();
        start_pending = false;
    }

    const uint32_t now = k_uptime_get_32();
    if (saver != SAVER_OFF && saver_step(now)) {
        return;
    }
    if (atomic_set(&static_wanted, 0)) {
        power = POWER_COMING_ON;
        power_at = now;
        fx_transition_begin(FX_TR_STATIC);
        if (!lit) {
            /* the first picture: the backlight has waited for it */
            lit = true;
            dongle_backlight_on();
        }
    }
    struct fx_input in = {.step = CLAMP(now - last_frame_at, 10, 200) / 33.3f};
    last_frame_at = now;

    K_SPINLOCK(&keys_lock) {
        in.n_keys = n_keys;
        memcpy(in.keys, keys, n_keys);
        n_keys = 0;
        in.combo_mods = combo_mods;
        memcpy(in.combo_key, combo_key, sizeof(combo_key));
        combo_mods = 0;
    }
    K_SPINLOCK(&debug_lock) {
        in.held = debug.held;
        memcpy(in.turned, debug.turned, sizeof(in.turned));
    }

    /* energy: follows words per minute (quick up, slow down), and each key
     * nudges it straight away, since the speed is only worked out once a second */
    const float target = MIN(1.0f, atomic_get(&wpm) / (float)CONFIG_DONGLE_SCREEN_FX_WPM_REFERENCE);
    const float rate = (target > energy ? 0.12f : 0.03f) * in.step;
    energy += (target - energy) * MIN(rate, 1.0f) + in.n_keys * 0.03f;
    energy = CLAMP(energy, 0.0f, 1.0f);
    struct fx_transition tr;
    stage_transition(now, &tr);
    if (tr.kind != FX_TR_NONE) {
        /* a way in may drive the animation itself, and feed it */
        const float driven = fx_transition_energy(tr.kind, tr.t);
        energy = driven >= 0 ? driven : energy;
        fx_transition_step(&tr);
    }
    in.energy = energy;
    in.wpm = (uint16_t)atomic_get(&wpm);

    if (now - status_at >= STATUS_MS) {
        status_at = now;
        read_status();
    }
    in.status = &status;
    if (plain) {
        /* the Debug and Keys screens: the readings, and nothing over them */
        static uint8_t fps;
        if (now - fps_at >= 1000) {
            fps = (uint8_t)MIN(frames_since * 1000 / (now - fps_at), 99);
            fps_at = now;
            frames_since = 0;
        }
        const uint8_t frame_ms = debug_shown.frame_ms;
        read_debug();
        debug_shown.fps = fps;
        debug_shown.frame_ms = frame_ms;
        in.debug = &debug_shown;
#if IS_ENABLED(CONFIG_SHARED_DONGLE)
        if (fx_is_boards(screen - 1)) {
            read_boards();
            in.boards = &boards_seen;
        }
#endif
    }

    fx_frame(screen - 1, frame, &in);
    /* the frame rate of every screen but Debug, a slot every FX_FPS_SLOT_S seconds, for Debug */
    static uint32_t slot_from, slot_frames, slot_ms;
    if (!is_debug) {
        slot_frames++;
        slot_ms += (uint32_t)(in.step * 33.3f);
    }
    if (now - slot_from >= FX_FPS_SLOT_S * 1000) {
        K_SPINLOCK(&debug_lock) {
            memmove(debug.fps_log, debug.fps_log + 1, FX_FPS_HISTORY - 1);
            debug.fps_log[FX_FPS_HISTORY - 1] = slot_ms >= 2000 ? (uint8_t)MIN(slot_frames * 1000 / slot_ms, 255) : 0;
        }
        slot_from = now;
        slot_frames = slot_ms = 0;
    }
#if IS_ENABLED(CONFIG_DONGLE_SCREEN_FX_FRAME_RATE)
    /* frames a second, then each frame's time drawing it and waiting for
     * the one before to be sent, ms; under it, its stages' (Board's), and
     * the sending's: all of it, the CPU's work (all but waiting for the
     * wire), the wire busy. Averaged over a second and changing once a
     * second, so that they can be read. */
    enum { T_DRAW, T_WAIT, T_SEND, T_SPI, T_STALL, TIMES };
    static uint32_t fps_from, fps_frames, wait_us, sum_us[TIMES], avg_ms[TIMES];
    static uint8_t fps_shown;
    const uint32_t drawn = k_uptime_get_32();
    sum_us[T_DRAW] += (drawn - now) * 1000;
    sum_us[T_WAIT] += wait_us;
    sum_us[T_SEND] += sent_us;
    sum_us[T_SPI] += sent_spi_us;
    sum_us[T_STALL] += sent_stall_us;
    fps_frames++;
    if (drawn - fps_from >= 1000) {
        fps_shown = (uint8_t)MIN(fps_frames * 1000 / (drawn - fps_from), 99);
        for (int i = 0; i < TIMES; i++) {
            avg_ms[i] = MIN((sum_us[i] / fps_frames + 500) / 1000, 999);
            sum_us[i] = 0;
        }
        fps_from = drawn;
        fps_frames = 0;
    }
    if (!plain) {
        char text[4][28];
        int lines = 0;
        snprintf(text[lines++], sizeof(text[0]), "%2uFPS DRAW%2u WAIT%2u", fps_shown, (unsigned)avg_ms[T_DRAW],
                 (unsigned)avg_ms[T_WAIT]);
        for (int part = 0; part < 2; part++) {
            fx_stage_text(text[lines], sizeof(text[0]), part);
            lines += text[lines][0] != 0;
        }
        snprintf(text[lines++], sizeof(text[0]), "SEND%2u CPU%2u SPI%2u", (unsigned)avg_ms[T_SEND],
                 (unsigned)(avg_ms[T_SEND] > avg_ms[T_STALL] ? avg_ms[T_SEND] - avg_ms[T_STALL] : 0),
                 (unsigned)avg_ms[T_SPI]);
        for (int line = 0; line < lines; line++) {
            fx_draw_rate(frame, line, lines, false, text[line]);
        }
        /* at the top: the build, the RAM never used (fixed when built), how
         * much of LVGL's pool is in use; then each of our threads' stack at
         * its deepest yet, percent (as on Debug): Drawing, Sending, Wire,
         * Readings, MV (the supply), Temperature */
        extern char _end[];
        const unsigned free_ram = (unsigned)(CONFIG_SRAM_BASE_ADDRESS + CONFIG_SRAM_SIZE * 1024 - (uintptr_t)_end);
        snprintf(text[0], sizeof(text[0]), "%s RAM%5u", FIRMWARE_BUILD, free_ram);
#if IS_ENABLED(CONFIG_SYS_HEAP_RUNTIME_STATS) && !IS_ENABLED(CONFIG_LV_Z_MEM_POOL_HEAP_LIB_C)
        struct sys_memory_stats heap = {0};
        lvgl_heap_stats(&heap);
        const size_t total = heap.allocated_bytes + heap.free_bytes;
        if (total > 0) {
            snprintf(text[0], sizeof(text[0]), "%s RAM%5u LVGL%3u%%", FIRMWARE_BUILD, free_ram,
                     (unsigned)(heap.allocated_bytes * 100 / total));
        }
#endif
        struct fx_debug *const d = &debug_shown; /* only its stacks: Debug isn't showing */
        read_stacks(d);
        const uint8_t *const st = d->stack_used;
        snprintf(text[1], sizeof(text[1]), "D%2u S%2u W%2u R%2u M%2u T%2u", st[FX_STACK_DISPLAY], st[FX_STACK_SEND],
                 st[FX_STACK_WIRE], st[FX_STACK_READ], st[FX_STACK_MV], st[FX_STACK_TEMP]);
        for (int line = 0; line < 2; line++) {
            fx_draw_rate(frame, line, 2, true, text[line]);
        }
    }
#endif
#if IS_ENABLED(CONFIG_HALF_POWER_PROBE) && IS_ENABLED(CONFIG_DONGLE_HALF_INFO)
    if (!plain) {
        /* the halves' power probe, at the top (src/dongle_power_probe.c) */
        static char probe[9][DONGLE_POWER_PROBE_COLS]; /* off the drawing thread's stack */
        const int lines = dongle_power_probe_text(probe, ARRAY_SIZE(probe));
        for (int line = 0; line < lines; line++) {
            fx_draw_rate(frame, line, lines, true, probe[line]);
        }
    }
#endif
    if (notice != NOTICE_NONE && (int32_t)(notice_until - now) <= 0) {
        notice = NOTICE_NONE;
    }
    if (notice == NOTICE_THEME) {
        const int theme = atomic_get(&wanted_theme);
        char place[8];
        snprintf(place, sizeof(place), "%d/%d", theme + 1, fx_scheme_count());
        fx_draw_notice(frame, fx_scheme_name(theme), place);
    } else if (notice == NOTICE_BRIGHTNESS) {
        static const char *const names[DONGLE_BACKLIGHT_LEVELS] = {"LOW", "MEDIUM", "HIGH"};
        fx_draw_notice(frame, names[dongle_backlight_level()], "BRIGHTNESS");
    }
    /* the last frame has to be out before the status text over it changes */
#if IS_ENABLED(CONFIG_DONGLE_SCREEN_FX_FRAME_RATE)
    const uint32_t waiting = clock_us();
    wait_sent();
    wait_us = clock_us() - waiting;
#else
    wait_sent();
#endif
    if (!plain && overlay) {
        /* the text is only worked out again when it changes, and only the
         * parts of it that look different are sent again */
        const unsigned changed = overlay_update(&status, now);
        for (int area = 0; area < OVERLAY_AREAS; area++) {
            if (changed & BIT(area)) {
                int x, width;
                overlay_area_span(area, &x, &width);
                text_x0 = MIN(text_x0, MAX(x, 0) / 2);
                text_x1 = MAX(text_x1, MIN(x + width - 1, PANEL_W - 1) / 2);
            }
        }
    }
    present(now);
    first_picture();
    frames_since++;
    const uint32_t took = k_uptime_get_32() - now;
    debug_shown.frame_ms = (uint8_t)MIN(took, 255);

    if (power == POWER_GOING_OFF && now - power_at >= FX_POWER_OFF_MS) {
        /* that frame was black: nothing more until the panel is back on */
        power = POWER_STEADY;
        if (atomic_get(&sleep_wanted)) {
            wait_sent();
            atomic_set(&paused, 1);
            return;
        }
    } else if (power == POWER_COMING_ON && now - power_at >= FX_POWER_ON_MS) {
        power = POWER_STEADY;
    }

    if (is_debug && power == POWER_STEADY) {
        /* text doesn't need the animations' frame rate */
        schedule_frame(DEBUG_FRAME_MS);
        return;
    }
    /* always leave the queue a moment for LVGL's own tick and the backlight:
     * anything waiting on it runs first, so a millisecond is enough */
    schedule_frame(took + 1 < FRAME_MS ? FRAME_MS - took : 1);
}

/* The animation itself is set up by the first frame, once LVGL is done. */
static void start_animation(uint32_t delay_ms) {
    start_pending = true;
    schedule_frame(delay_ms);
}

/* Switch to the wanted screen, or pick up again after the keyboard was idle. */
/* Park LVGL on an empty screen: nothing on it ever needs redrawing. */
static bool leave_module_screen(void) {
    struct display_capabilities caps;
    display_get_capabilities(panel, &caps);
    if (caps.x_resolution != PANEL_W || caps.y_resolution != PANEL_H) {
        LOG_ERR("screen fx: expected a %dx%d panel, not %dx%d", PANEL_W, PANEL_H, caps.x_resolution,
                caps.y_resolution);
        return false;
    }
    module_screen = lv_screen_active();
    if (empty_screen == NULL) {
        empty_screen = lv_obj_create(NULL);
        lv_obj_set_style_bg_color(empty_screen, lv_color_black(), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(empty_screen, LV_OPA_COVER, LV_PART_MAIN);
    }
    lv_screen_load(empty_screen);
    return true;
}

static void apply_cb(struct k_work *work) {
    const int want = atomic_get(&wanted_screen);

    wait_sent(); /* LVGL may take its buffer, our memory, back */

    const bool dropped = atomic_set(&saver_drop, 0);
    if (dropped) {
        /* the keyboard has been idle, so the panel off (or on its way):
         * whatever shows next comes through static */
        power = POWER_STEADY;
        atomic_set(&static_wanted, 1);
    }
    if (saver != SAVER_OFF) {
        if (!dropped) {
            return; /* its way out ends on the wanted screen */
        }
        /* the panel has been off since: no show, straight to the screen */
        saver = SAVER_OFF;
    }

    if (want == screen) {
        if (screen != 0 && !atomic_get(&paused)) {
            /* the panel was off: send the whole picture again */
            redraw_all = true;
            last_frame_at = k_uptime_get_32();
            schedule_frame(0);
        }
        return;
    }

    uint32_t delay_ms = 0;
    if (screen == 0) {
        if (!leave_module_screen()) {
            atomic_set(&wanted_screen, 0);
            return;
        }
        delay_ms = TAKEOVER_MS;
    }

    screen = want;
    if (screen == 0) {
        k_work_cancel_delayable(&frame_work);
        lv_screen_load(module_screen);
        lv_obj_invalidate(module_screen);
        return;
    }
    start_animation(delay_ms);
}

static void request_apply(void) {
    if (zmk_display_is_initialized()) {
        k_work_submit_to_queue(zmk_display_work_q(), &apply_work);
    }
}

/* --- the colour theme ------------------------------------------------------------- */

/* The Theme key: the screen showing takes the new colours as it is, if it
 * is one of those drawn in them, and the theme's name goes up on any. */
static void theme_cb(struct k_work *work) {
    fx_set_scheme(atomic_get(&wanted_theme));
    notice = NOTICE_THEME;
    notice_until = k_uptime_get_32() + NOTICE_MS;
    if (screen == 0 || start_pending || frame == NULL) {
        return; /* nothing of ours showing yet: begin_animation sets the theme too */
    }
    wait_sent();
    if (fx_recolor(screen - 1, native_palette)) {
        for (int i = 0; i < 256; i++) {
            palette[i] = sys_cpu_to_be16(native_palette[i]);
        }
        overlay_set_theme(fx_theme(screen - 1));
        redraw_all = true;
    }
}

static K_WORK_DEFINE(theme_work, theme_cb);

/* The Bright key: the backlight has changed already, this says to what. */
static void brightness_cb(struct k_work *work) {
    notice = NOTICE_BRIGHTNESS;
    notice_until = k_uptime_get_32() + NOTICE_MS;
}

static K_WORK_DEFINE(brightness_work, brightness_cb);

/* --- the panel going off ---------------------------------------------------------- */

/* The keyboard has gone idle: close the picture, if there is one of ours. */
static void sleep_cb(struct k_work *work) {
    if (!atomic_get(&sleep_wanted) || atomic_get(&paused)) {
        return;
    }
    if (!CLOSES_WHEN_IDLE || screen == 0 || start_pending || frame == NULL) {
        atomic_set(&paused, 1);
        return;
    }
    power = POWER_GOING_OFF;
    power_at = k_uptime_get_32();
    fx_transition_begin(FX_TR_CRT_OFF);
    schedule_frame(0);
}

static K_WORK_DEFINE(sleep_work, sleep_cb);

/* --- the screensaver: starting it ---------------------------------------------- */

#define SAVER_AFTER_MS (CONFIG_DONGLE_SCREEN_FX_SAVER_MINUTES * 60 * 1000)

/* Any key puts it off (and, through last_key_at, ends it). Any thread. */
static void saver_key(void) {
    atomic_set(&last_key_at, (atomic_val_t)k_uptime_get_32());
    if (SAVER_AFTER_MS > 0 && zmk_display_is_initialized()) {
        k_work_reschedule_for_queue(zmk_display_work_q(), &saver_work, K_MSEC(SAVER_AFTER_MS));
    }
}

/* No key for long enough, or the lock key: one of the screensavers takes
 * over, picked at random. */
static void saver_cb(struct k_work *work) {
    if (saver != SAVER_OFF || atomic_get(&paused)) {
        return; /* the next key sets the wait off again */
    }
    if (screen != atomic_get(&wanted_screen) || start_pending) {
        /* a screen is still on its way up */
        k_work_reschedule_for_queue(zmk_display_work_q(), &saver_work, K_SECONDS(2));
        return;
    }

    /* chance: when the last key happened to be pressed, well stirred */
    uint32_t dice = ((uint32_t)atomic_get(&last_key_at) ^ k_cycle_get_32()) * 2654435761u;
    int choices = 0, choice = -1;
    for (int n = 0; n < fx_saver_count(); n++) {
        const int fx = fx_saver(n);
        /* each one so far as likely as its odds say */
        dice = dice * 1103515245u + 12345u;
        if (fx + 1 == screen) {
            continue;
        }
        const int odds = fx_saver_odds(fx);
        choices += odds;
        if (odds > 0 && (int)((dice >> 16) % choices) < odds) {
            choice = fx;
        }
    }
    if (choice < 0) {
        return;
    }

    uint32_t delay_ms = 0;
    saver_over_module = screen == 0;
    if (saver_over_module) {
        if (!leave_module_screen()) {
            return;
        }
        delay_ms = TAKEOVER_MS;
    }
    saver = SAVER_IN;
    saver_began_at = k_uptime_get_32();
    screen = choice + 1;
    start_animation(delay_ms);
}

/* --- the chosen screen, kept over a restart ----------------------------------- */

/*
 * Saved by name, so that adding or dropping an animation doesn't turn the
 * saved one into its neighbour. Only once the screen has been left showing
 * for SAVE_DELAY_MS: stepping through them all writes to flash once. The
 * colour theme is kept the same way, after the same wait, and so is the
 * backlight's brightness (src/dongle_idle_backlight.c), as its level.
 */
#define STATUS_NAME "STATUS" /* the module's screen */

static const char *screen_name(int which) { return which == 0 ? STATUS_NAME : fx_name(which - 1); }

#if IS_ENABLED(CONFIG_SETTINGS)

#define SAVED_SETTING "screen_fx/screen"
#define SAVED_THEME_SETTING "screen_fx/theme"
#define SAVED_BRIGHTNESS_SETTING "screen_fx/brightness"
#define SAVED_NAME_SIZE 16

/* what flash holds; empty: nothing saved */
static char saved_name[SAVED_NAME_SIZE], saved_theme[SAVED_NAME_SIZE];
static uint8_t saved_brightness = DONGLE_BACKLIGHT_MEDIUM; /* or what there is until one is */

static int saved_screen_set(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg) {
    if (settings_name_steq(key, "brightness", NULL)) {
        uint8_t level;
        if (len != sizeof(level)) {
            return -EINVAL;
        }
        const ssize_t got = read_cb(cb_arg, &level, sizeof(level));
        if (got < 0) {
            return (int)got;
        }
        saved_brightness = level;
        dongle_backlight_set_level(level); /* one there no longer is leaves medium */
        return 0;
    }
    const bool theme = settings_name_steq(key, "theme", NULL);
    char *const saved = theme ? saved_theme : saved_name;

    if (!theme && !settings_name_steq(key, "screen", NULL)) {
        return -ENOENT;
    }
    if (len >= SAVED_NAME_SIZE) {
        return -EINVAL;
    }
    const ssize_t got = read_cb(cb_arg, saved, len);
    if (got < 0) {
        saved[0] = '\0';
        return (int)got;
    }
    saved[got] = '\0';
    /* a theme there no longer is leaves the first */
    for (int which = 0; theme && which < fx_scheme_count(); which++) {
        if (strcmp(saved, fx_scheme_name(which)) == 0) {
            atomic_set(&wanted_theme, which);
        }
    }
    return 0;
}

SETTINGS_STATIC_HANDLER_DEFINE(dongle_screen_fx, "screen_fx", NULL, saved_screen_set, NULL, NULL);

/* Write `name` to `setting` unless `saved`, what flash has, is that already. */
static void save_name(const char *setting, const char *name, char *saved) {
    if (strcmp(name, saved) == 0 || strlen(name) >= SAVED_NAME_SIZE) {
        return;
    }
    const int err = settings_save_one(setting, name, strlen(name));
    if (err != 0) {
        LOG_ERR("screen fx: saving %s failed (%d)", setting, err);
        return;
    }
    strcpy(saved, name);
}

static void save_cb(struct k_work *work) {
    save_name(SAVED_SETTING, screen_name(atomic_get(&wanted_screen)), saved_name);
    save_name(SAVED_THEME_SETTING, fx_scheme_name(atomic_get(&wanted_theme)), saved_theme);

    const uint8_t brightness = (uint8_t)dongle_backlight_level();
    if (brightness != saved_brightness) {
        const int err = settings_save_one(SAVED_BRIGHTNESS_SETTING, &brightness, sizeof(brightness));
        if (err != 0) {
            LOG_ERR("screen fx: saving the brightness failed (%d)", err);
            return;
        }
        saved_brightness = brightness;
    }
}

static K_WORK_DELAYABLE_DEFINE(save_work, save_cb);

#endif

/* A screen the keys step through: not one of the screensavers, and the
 * module's own only if asked for. */
static bool can_choose(int which) {
    return which == 0 ? IS_ENABLED(CONFIG_DONGLE_SCREEN_FX_MODULE_SCREEN)
                      : fx_saver_way_in(which - 1) == FX_TR_NONE &&
                            (IS_ENABLED(CONFIG_SHARED_DONGLE) || !fx_is_boards(which - 1)); /* Boards: a shared dongle's */
}

/* The screen to start on: the saved one if it still exists, or -1. */
static int saved_screen(void) {
#if IS_ENABLED(CONFIG_SETTINGS)
    for (int which = 0; which <= fx_count(); which++) {
        if (can_choose(which) && strcmp(saved_name, screen_name(which)) == 0) {
            return which;
        }
    }
#endif
    return -1;
}

void dongle_screen_fx_step(int by) {
    if (!zmk_display_is_initialized()) {
        return;
    }
    const int screens = fx_count() + 1;
    atomic_set(&chosen, 1);
    int want = atomic_get(&wanted_screen);
    do {
        want = (want + (by < 0 ? screens - 1 : 1)) % screens;
    } while (!can_choose(want));
    atomic_set(&wanted_screen, want);
    request_apply();
#if IS_ENABLED(CONFIG_SETTINGS)
    k_work_reschedule(&save_work, K_MSEC(CONFIG_DONGLE_SCREEN_FX_SAVE_DELAY_MS));
#endif
}

void dongle_screen_fx_theme_step(int by) {
    if (!zmk_display_is_initialized()) {
        return;
    }
    const int themes = fx_scheme_count();
    atomic_set(&wanted_theme, (atomic_get(&wanted_theme) + (by < 0 ? themes - 1 : 1)) % themes);
    k_work_submit_to_queue(zmk_display_work_q(), &theme_work);
#if IS_ENABLED(CONFIG_SETTINGS)
    k_work_reschedule(&save_work, K_MSEC(CONFIG_DONGLE_SCREEN_FX_SAVE_DELAY_MS));
#endif
}

void dongle_screen_fx_brightness_step(void) {
    if (!zmk_display_is_initialized()) {
        return;
    }
    dongle_backlight_step();
    k_work_submit_to_queue(zmk_display_work_q(), &brightness_work);
#if IS_ENABLED(CONFIG_SETTINGS)
    k_work_reschedule(&save_work, K_MSEC(CONFIG_DONGLE_SCREEN_FX_SAVE_DELAY_MS));
#endif
}

/* --- events ------------------------------------------------------------------- */

/*
 * The character a key types, on a US layout (what the keycodes are named
 * for; a computer set to another layout may print something else for the
 * symbols). 0 for anything that isn't text, and for shortcuts.
 */
static char typed_char(const struct zmk_keycode_state_changed *ev) {
    static const char plain[] = "\n\0\b\t -=[]\\#;'`,./";
    static const char shifted[] = "\n\0\b\t _+{}|~:\"~<>?";
    const uint8_t mods = ev->implicit_modifiers | ev->explicit_modifiers | zmk_hid_get_explicit_mods();
    const bool shift = (mods & (MOD_LSFT | MOD_RSFT)) != 0;
    const uint32_t key = ev->keycode;

    if (ev->usage_page != HID_USAGE_KEY || (mods & ~(MOD_LSFT | MOD_RSFT)) != 0) {
        return 0;
    }
    if (key >= HID_USAGE_KEY_KEYBOARD_A && key <= HID_USAGE_KEY_KEYBOARD_Z) {
        return (shift ? 'A' : 'a') + (key - HID_USAGE_KEY_KEYBOARD_A);
    }
    if (key >= HID_USAGE_KEY_KEYBOARD_1_AND_EXCLAMATION && key <= HID_USAGE_KEY_KEYBOARD_0_AND_RIGHT_PARENTHESIS) {
        const int digit = key - HID_USAGE_KEY_KEYBOARD_1_AND_EXCLAMATION;
        return shift ? "!@#$%^&*()"[digit] : "1234567890"[digit];
    }
    if (key >= HID_USAGE_KEY_KEYBOARD_RETURN_ENTER && key <= HID_USAGE_KEY_KEYBOARD_SLASH_AND_QUESTION_MARK) {
        return (shift ? shifted : plain)[key - HID_USAGE_KEY_KEYBOARD_RETURN_ENTER];
    }
    return 0;
}

/*
 * A shortcut: a key pressed with Ctrl, Alt or Cmd (Shift alone doesn't
 * make one). Its modifiers (HID bits), and a short name for its key in
 * `name`: the letter or digit, the symbol on a US layout, or a few named
 * keys; "" for any other. 0: not a shortcut.
 */
static uint8_t shortcut(const struct zmk_keycode_state_changed *ev, char name[4]) {
    const uint8_t mods = ev->implicit_modifiers | ev->explicit_modifiers | zmk_hid_get_explicit_mods();
    const uint32_t key = ev->keycode;
    name[0] = 0;
    if (ev->usage_page != HID_USAGE_KEY || is_mod(HID_USAGE_KEY, key) ||
        (mods & ~(MOD_LSFT | MOD_RSFT)) == 0) {
        return 0;
    }
    static const char symbols[] = "-=[]\\#;'`,./";
    if (key >= HID_USAGE_KEY_KEYBOARD_A && key <= HID_USAGE_KEY_KEYBOARD_Z) {
        name[0] = 'A' + (key - HID_USAGE_KEY_KEYBOARD_A);
        name[1] = 0;
    } else if (key >= HID_USAGE_KEY_KEYBOARD_1_AND_EXCLAMATION &&
               key <= HID_USAGE_KEY_KEYBOARD_0_AND_RIGHT_PARENTHESIS) {
        name[0] = "1234567890"[key - HID_USAGE_KEY_KEYBOARD_1_AND_EXCLAMATION];
        name[1] = 0;
    } else if (key >= HID_USAGE_KEY_KEYBOARD_MINUS_AND_UNDERSCORE &&
               key <= HID_USAGE_KEY_KEYBOARD_SLASH_AND_QUESTION_MARK) {
        name[0] = symbols[key - HID_USAGE_KEY_KEYBOARD_MINUS_AND_UNDERSCORE];
        name[1] = 0;
    } else {
        static const struct {
            uint8_t key;
            char name[4];
        } named[] = {
            {HID_USAGE_KEY_KEYBOARD_TAB, "TAB"},
            {HID_USAGE_KEY_KEYBOARD_SPACEBAR, "SPC"},
            {HID_USAGE_KEY_KEYBOARD_RETURN_ENTER, "RET"},
            {HID_USAGE_KEY_KEYBOARD_ESCAPE, "ESC"},
            {HID_USAGE_KEY_KEYBOARD_DELETE_BACKSPACE, "DEL"},
            {HID_USAGE_KEY_KEYBOARD_LEFTARROW, "<"},
            {HID_USAGE_KEY_KEYBOARD_RIGHTARROW, ">"},
            {HID_USAGE_KEY_KEYBOARD_UPARROW, "^"},
            {HID_USAGE_KEY_KEYBOARD_DOWNARROW, "v"},
        };
        for (size_t i = 0; i < ARRAY_SIZE(named); i++) {
            if (named[i].key == key) {
                memcpy(name, named[i].name, 4);
            }
        }
    }
    return mods;
}

/* Add to the Debug screen's log of raw events. Call with debug_lock held. */
static void log_event(struct fx_event event, uint32_t now) {
    event.gap_ms = (uint16_t)MIN(now - last_event_at, 9999);
    last_event_at = now;
    if (debug.n_log == FX_DEBUG_LOG) {
        memmove(&debug.log[0], &debug.log[1], sizeof(debug.log) - sizeof(debug.log[0]));
        debug.n_log--;
    }
    debug.log[debug.n_log++] = event;
}

/* The modifiers a key code is or carries, if it is a modifier: &kp LSHIFT, &kp LC(LSHIFT). */
static uint8_t mods_of(uint32_t encoded) {
    const uint16_t page = ZMK_HID_USAGE_PAGE(encoded), id = ZMK_HID_USAGE_ID(encoded);
    if (!is_mod(page ? page : HID_USAGE_KEY, id)) {
        return 0;
    }
    return (uint8_t)(SELECT_MODS(encoded) | BIT(id - HID_USAGE_KEY_KEYBOARD_LEFTCONTROL));
}

/* A key has gone down: note what its binding can hold. As the keymap does,
 * that is the one on the highest layer that is on and isn't &trans there.
 * `position` is the keymap's, `key` the board's (where it is noted). */
static void key_pressed(uint32_t position, uint32_t key) {
    uint8_t holds = HOLDS_NOTHING, what = 0;
    for (int index = ZMK_KEYMAP_LAYERS_LEN - 1; index >= 0; index--) {
        const zmk_keymap_layer_id_t layer = zmk_keymap_layer_index_to_id(index);
        if (layer == ZMK_KEYMAP_LAYER_ID_INVAL || !(zmk_keymap_layer_active(layer) || index == 0)) {
            continue;
        }
        const struct zmk_behavior_binding *binding = zmk_keymap_get_layer_binding_at_idx(layer, position);
        if (binding == NULL || binding->behavior_dev == NULL) {
            continue;
        }
        uint8_t kind = HOLDS_NOTHING;
        for (int i = 0; i < ARRAY_SIZE(behavior_kinds); i++) {
            if (strcmp(binding->behavior_dev, behavior_kinds[i].name) == 0) {
                kind = behavior_kinds[i].kind;
                break;
            }
        }
        if (kind == FALLS_THROUGH) {
            continue;
        }
        if (kind == HOLDS_MODS) {
            what = mods_of(binding->param1);
            holds = what ? HOLDS_MODS : HOLDS_NOTHING;
        } else if (kind == HOLDS_LAYER) {
            what = (uint8_t)binding->param1;
            holds = HOLDS_LAYER;
        }
        break;
    }
    key_holds[key] = holds;
    key_holds_what[key] = what;
}

/* What the Keys screen shows, and part of what the Debug screen does. */
static void read_keys(struct fx_debug *d) {
    uint64_t held = 0;
    K_SPINLOCK(&debug_lock) {
        held = debug.held;
    }
    d->held = held;
    d->mods = zmk_hid_get_explicit_mods();
    d->layer = zmk_keymap_highest_layer_active();
    d->layer_name = zmk_keymap_layer_name(zmk_keymap_layer_index_to_id(d->layer));
    d->layers = zmk_keymap_layer_state();
    /* on a shared dongle the board in use's */
    static const char *const board_names[HALF_BOARDS] = {
        [HALF_BOARD_URCHIN] = "Urchin",
        [HALF_BOARD_FORAGER] = "Forager",
        [HALF_BOARD_WATERFOWL] = "Waterfowl",
        [HALF_BOARD_CORNE] = "Aurora Corne",
    };
    const int board = shared_dongle_board();
    d->keyboard = board > 0 && board < HALF_BOARDS ? board_names[board] : CONFIG_ZMK_KEYBOARD_NAME;
    d->battery_mah = shared_dongle_battery_mah(shared_dongle_slot(0));
    d->held_mod = d->held_layer = 0;
    for (int key = 0; key < KEY_INFOS; key++) {
        if (!(held & BIT64(key))) {
            continue;
        }
        if (key_holds[key] == HOLDS_MODS && (d->mods & key_holds_what[key]) == key_holds_what[key]) {
            d->held_mod |= BIT64(key);
        } else if (key_holds[key] == HOLDS_LAYER && zmk_keymap_layer_active(key_holds_what[key])) {
            d->held_layer |= BIT64(key);
        }
    }
}

/* `key`: the position as the board numbers it (-1 if it has none such),
 * which the screens go by; pos->position is the keymap's. */
static void debug_position(const struct zmk_position_state_changed *pos, uint32_t key) {
    const uint32_t now = k_uptime_get_32();
    if (pos->state && key < KEY_INFOS) {
        key_pressed(pos->position, key);
    }
    K_SPINLOCK(&debug_lock) {
        if (key < 64) {
            debug.held = (debug.held & ~BIT64(key)) | (pos->state ? BIT64(key) : 0);
        }
        const int half = shared_dongle_half(pos->source);
        if (pos->state && half >= 0) {
            debug.presses[half]++;
        }
        if (key < BOUNCE_KEYS) {
            if (!pos->state) {
                released_at[key] = now | 1;
            } else if (released_at[key] != 0) {
                /* events from a half arrive a connection interval apart at
                 * best, so this can't see a bounce shorter than that */
                const uint32_t gap = MAX(now - released_at[key], 1);
                if (gap < BOUNCE_WITHIN_MS && (debug.bounce_ms == 0 || gap < debug.bounce_ms)) {
                    debug.bounce_ms = (uint16_t)gap;
                    debug.bounce_key = (uint8_t)key;
                }
            }
        }
        log_event((struct fx_event){.kind = 'P', .down = pos->state, .source = half < 0 ? 2 : half, .a = (uint16_t)key}, now);
    }
}

/* Which half a connection is, by the slot ZMK keeps its address in: of the
 * board in use, on a shared dongle; -1 for another board's. */
static int half_of(struct bt_conn *conn) {
    struct bt_conn_info info;
    if (bt_conn_get_info(conn, &info) != 0 || info.type != BT_CONN_TYPE_LE || info.role != BT_CONN_ROLE_CENTRAL) {
        return -1;
    }
    return shared_dongle_half(shared_dongle_slot_of_addr(bt_conn_get_dst(conn)));
}

#if IS_ENABLED(CONFIG_SHARED_DONGLE) && IS_ENABLED(CONFIG_DONGLE_HALF_INFO)
/* Another board in use: the Debug screen's links are its halves' from now
 * (their drops and history start again). */
static void follow_board(void) {
    static int followed = -1;
    const int board = shared_dongle_board();
    if (board == followed) {
        return;
    }
    followed = board;
    for (int half = 0; half < 2; half++) {
        struct bt_conn *conn = dongle_half_info_conn(half);
        K_SPINLOCK(&debug_lock) {
            half_conn[half] = conn;
            half_away[half] = 0;
            memset(&debug.half[half], 0, sizeof(debug.half[half]));
            debug.presses[half] = 0;
        }
        if (conn != NULL) {
            bt_conn_unref(conn);
        }
    }
}
#else
static inline void follow_board(void) {}
#endif

static void link_connected(struct bt_conn *conn, uint8_t err) {
    const int half = err ? -1 : half_of(conn);
    if (half >= 0) {
        K_SPINLOCK(&debug_lock) {
            half_conn[half] = conn;
            half_away[half] = 0;
        }
    }
}

static void link_disconnected(struct bt_conn *conn, uint8_t reason) {
    K_SPINLOCK(&debug_lock) {
        struct fx_link *link = conn == half_conn[0] ? &debug.half[0] : conn == half_conn[1] ? &debug.half[1] : NULL;
        if (link != NULL) {
            half_conn[link == &debug.half[1]] = NULL;
        } else {
            struct bt_conn_info info;
            /* a computer, on any profile; not a half that never got as far as its slot */
            if (bt_conn_get_info(conn, &info) == 0 && info.role == BT_CONN_ROLE_PERIPHERAL) {
                link = &debug.host;
            }
        }
        /* a half that said it was going to sleep or into its bootloader
         * (src/half_goodbye.c) is away, not dropped */
        const uint8_t away = link == NULL || link == &debug.host ? 0
                             : reason == HALF_GOODBYE_SLEEP      ? FX_AWAY_SLEEP
                             : reason == HALF_GOODBYE_UPDATE     ? FX_AWAY_UPDATE
                                                                 : 0;
        if (link != NULL && link != &debug.host) {
            half_away[link == &debug.half[1]] = away;
        }
        if (link != NULL && !away) {
            link->drops = MIN(link->drops + 1, UINT16_MAX);
            link->reason = reason;
        }
    }
}

BT_CONN_CB_DEFINE(screen_fx_links) = {
    .connected = link_connected,
    .disconnected = link_disconnected,
};

static int screen_fx_listener(const zmk_event_t *eh) {
    const struct zmk_position_state_changed *pos = as_zmk_position_state_changed(eh);
    if (pos != NULL) {
        const int key = shared_dongle_local_position(pos->position);
        debug_position(pos, (uint32_t)key); /* -1: past every table */
        if (pos->state) {
            saver_key();
            K_SPINLOCK(&keys_lock) {
                if (key >= 0 && n_keys < FX_MAX_KEYS) {
                    keys[n_keys++] = (uint8_t)key;
                }
            }
        }
        return ZMK_EV_EVENT_BUBBLE;
    }

    const struct zmk_keycode_state_changed *code = as_zmk_keycode_state_changed(eh);
    if (code != NULL) {
        K_SPINLOCK(&debug_lock) {
            log_event((struct fx_event){.kind = 'K', .down = code->state, .a = code->usage_page,
                                        .b = (uint16_t)code->keycode,
                                        .mods = code->implicit_modifiers | code->explicit_modifiers},
                      k_uptime_get_32());
        }
        /* the Lower layer's lock key (Ctrl+Cmd+Q, a Mac's Lock Screen)
         * locks the computer, so the screensaver comes on with it instead of
         * 15 minutes later: when the key is let go. The computer's power key
         * (C_PWR) does the same, should a keymap have one. Not if the
         * screensaver is turned off (SAVER_MINUTES 0). */
        const uint8_t lock_mods = MOD_LCTL | MOD_LGUI;
        const bool lock_key = code->usage_page == HID_USAGE_KEY &&
                              code->keycode == HID_USAGE_KEY_KEYBOARD_Q &&
                              (code->implicit_modifiers & lock_mods) == lock_mods;
        const bool power_key = code->usage_page == HID_USAGE_CONSUMER &&
                               code->keycode == HID_USAGE_CONSUMER_POWER;
        if (SAVER_AFTER_MS > 0 && !code->state && (lock_key || power_key) &&
            zmk_display_is_initialized()) {
            k_work_reschedule_for_queue(zmk_display_work_q(), &saver_work, K_NO_WAIT);
        }
        const char typed = code->state ? typed_char(code) : 0;
        if (typed != 0) {
            dongle_wpm_typed(typed);
        }
        char name[4];
        const uint8_t mods = code->state && atomic_get(&wanted_screen) != 0 ? shortcut(code, name) : 0;
        if (mods != 0) {
            K_SPINLOCK(&keys_lock) {
                combo_mods = mods;
                memcpy(combo_key, name, sizeof(combo_key));
            }
        }
        return ZMK_EV_EVENT_BUBBLE;
    }

    const struct zmk_wpm_state_changed *wpm_ev = as_zmk_wpm_state_changed(eh);
    if (wpm_ev != NULL) {
        atomic_set(&wpm, CLAMP(wpm_ev->state, 0, 300));
        return ZMK_EV_EVENT_BUBBLE;
    }

    const struct zmk_split_central_status_changed *half = as_zmk_split_central_status_changed(eh);
    if (half != NULL) {
        if (half->slot < 32) {
            if (half->connected) {
                atomic_set_bit(&halves_connected, half->slot);
            } else {
                atomic_clear_bit(&halves_connected, half->slot);
            }
        }
        return ZMK_EV_EVENT_BUBBLE;
    }

    const struct zmk_sensor_event *sensor = as_zmk_sensor_event(eh);
    if (sensor != NULL) {
        saver_key(); /* an encoder counts */
        /* the board's own encoder numbers are the keymap's (the shared
         * dongle's has only the Aurora's two, src/shared_dongle.c) */
        const int shape = board_shape();
        K_SPINLOCK(&debug_lock) {
            if (sensor->sensor_index < FX_MAX_ENCODERS) {
                debug.turned[sensor->sensor_index] += encoder_turn_sign(shape) * (int16_t)sensor->channel_data[0].value.val1;
            }
        }
        /* to the animations a turn is a press of the knob's key position */
        int n_knobs;
        const int8_t *const knobs = encoder_keys_of(shape, &n_knobs);
        if (sensor->sensor_index < n_knobs && knobs[sensor->sensor_index] >= 0) {
            K_SPINLOCK(&keys_lock) {
                if (n_keys < FX_MAX_KEYS) {
                    keys[n_keys++] = (uint8_t)knobs[sensor->sensor_index];
                }
            }
        }
        K_SPINLOCK(&debug_lock) {
            log_event((struct fx_event){.kind = 'E', .source = 2, .a = sensor->sensor_index,
                                        .b = (uint16_t)(int16_t)sensor->channel_data[0].value.val1},
                      k_uptime_get_32());
        }
        return ZMK_EV_EVENT_BUBBLE;
    }

    const struct zmk_activity_state_changed *activity = as_zmk_activity_state_changed(eh);
    if (activity != NULL) {
        /* the panel is switched off while idle (src/dongle_idle_backlight.c),
         * once the picture has closed: sleep_cb */
        const bool idle = activity->state != ZMK_ACTIVITY_ACTIVE;
        if (idle) {
            atomic_set(&saver_drop, 1);
            if (!atomic_set(&sleep_wanted, 1)) {
                if (zmk_display_is_initialized()) {
                    k_work_submit_to_queue(zmk_display_work_q(), &sleep_work);
                } else {
                    atomic_set(&paused, 1);
                }
            }
        } else if (atomic_set(&sleep_wanted, 0)) {
            atomic_set(&paused, 0);
            request_apply();
            atomic_set(&frames_at_wake, atomic_get(&frames_begun));
            k_work_reschedule(&wake_watch_work, K_MSEC(FIRST_PICTURE_BY_MS));
        }
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(dongle_screen_fx, screen_fx_listener);
ZMK_SUBSCRIPTION(dongle_screen_fx, zmk_position_state_changed);
ZMK_SUBSCRIPTION(dongle_screen_fx, zmk_keycode_state_changed);
ZMK_SUBSCRIPTION(dongle_screen_fx, zmk_wpm_state_changed);
ZMK_SUBSCRIPTION(dongle_screen_fx, zmk_split_central_status_changed);
ZMK_SUBSCRIPTION(dongle_screen_fx, zmk_activity_state_changed);
ZMK_SUBSCRIPTION(dongle_screen_fx, zmk_sensor_event);

/* --- the screen to start on ----------------------------------------------------- */

static void start_cb(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(start_work, start_cb);

static void start_cb(struct k_work *work) {
    if (!zmk_display_is_initialized()) {
        k_work_schedule(&start_work, K_MSEC(500));
        return;
    }
    saver_key(); /* the wait for the screensaver starts here */
    if (atomic_get(&chosen)) {
        return; /* a key got there first */
    }
    /* DONGLE_SCREEN_FX_START counts the screens the keys step through; the
     * first of them if there aren't that many */
    int start = -1;
    for (int which = 0, nth = 0; which <= fx_count(); which++) {
        if (can_choose(which) && (nth++ == CONFIG_DONGLE_SCREEN_FX_START || start < 0)) {
            start = which;
        }
    }
    int saved = saved_screen();
    if (safe_start) {
        /* the last start showed nothing: the first animation this time */
        saved = -1;
        for (int which = 1; which <= fx_count(); which++) {
            if (can_choose(which) && !fx_is_debug(which - 1) && !fx_shows_keys(which - 1)) {
                saved = which;
                break;
            }
        }
    }
    atomic_set(&wanted_screen, saved >= 0 ? saved : start);
    request_apply();
}

static void wake_watch_cb(struct k_work *work) {
    if (atomic_get(&sleep_wanted) || atomic_get(&wanted_screen) == 0 ||
        atomic_get(&frames_begun) != atomic_get(&frames_at_wake)) {
        return; /* idle again, on the module's screen, or drawing */
    }
    boot_note.crash = FX_CRASH_HANG;
    boot_note.code = FX_HANG_AFTER_WAKE;
    boot_note.troubled = 1; /* the first animation next time, once */
    boot_note_keep();
    sys_reboot(SYS_REBOOT_WARM);
}

static int screen_fx_init(void) {
    boot_note_take();
#if !IS_ENABLED(CONFIG_DONGLE_SCREEN_FX_MODULE_SCREEN)
    k_work_schedule(&picture_watch_work, K_MSEC(FIRST_PICTURE_BY_MS));
#endif
    k_work_queue_start(&readings_q, readings_stack, K_THREAD_STACK_SIZEOF(readings_stack),
                       K_LOWEST_APPLICATION_THREAD_PRIO, &(struct k_work_queue_config){.name = "screen_fx_read"});
    k_work_schedule_for_queue(&readings_q, &readings_work, K_MSEC(READINGS_EVERY_MS));
    static const char *const dongle_q_names[DONGLE_READINGS] = {"screen_fx_mv", "screen_fx_temp"};
    for (int i = 0; i < DONGLE_READINGS; i++) {
        k_work_init_delayable(&dongle_readings_work[i], dongle_readings_cb);
        k_work_queue_start(&dongle_readings_q[i], dongle_readings_stack[i], K_THREAD_STACK_SIZEOF(dongle_readings_stack[i]),
                           K_LOWEST_APPLICATION_THREAD_PRIO, &(struct k_work_queue_config){.name = dongle_q_names[i]});
    }
    /* after the module's screen has drawn itself once, and ZMK has loaded
     * the settings (the saved screen among them) */
    k_work_schedule(&start_work, K_MSEC(1500));
#if IS_ENABLED(CONFIG_HWINFO)
    /* why the dongle last restarted, for the Debug screen; cleared, or the
     * chip would keep adding every restart since power-up to it */
    if (hwinfo_get_reset_cause(&reset_cause) == 0) {
        hwinfo_clear_reset_cause();
    }
#endif
    return 0;
}

SYS_INIT(screen_fx_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
