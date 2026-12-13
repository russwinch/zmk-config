/*
 * Encoders at rest without the current through their pull-ups
 * (ENCODER_REST_PULLS_OFF).
 *
 * An EC11 is two contacts, A and B, closing to ground as it turns, read
 * through the nRF's own pull-up resistors (~13 kOhm). A knob that stops
 * with a contact closed draws ~0.25 mA through it for as long as it rests
 * there: on a 90 mAh battery about 7% a day a contact, more than all the
 * rest of a half asleep between keys. (Seen on the Aurora Corne's halves
 * with the power probe, HALF_POWER_PROBE.)
 *
 * So once a knob has been still for REST_AFTER_MS, each of its contacts
 * that is closed is "parked": its pull-up and interrupt off, so no current
 * flows (the contact holds the pin low). Every POLL_MS the pull-up is put
 * back for a few microseconds to see whether the contact is still closed.
 * When one opens, the knob is woken: pull-ups back, and the pin that opened
 * gets a level interrupt, which fires at once, so ZMK's EC11 driver reads
 * the change it missed and counts it; the driver then puts its own edge
 * interrupts back on both pins. A contact that is open at rest keeps its
 * pull-up (nothing flows) and its interrupt, as before.
 *
 * Any turn ZMK hears also wakes the knobs. The cost while parked: a wake-up
 * every POLL_MS and a few microseconds of pull-up per parked contact, a few
 * microamps. The first movement is noticed up to POLL_MS late; it isn't
 * lost.
 */

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/util.h>

#include <zmk/event_manager.h>
#include <zmk/events/sensor_event.h>

#define REST_AFTER_MS 2000 // still this long: closed contacts parked
#define POLL_MS 20         // a parked contact checked this often
#define PULL_SETTLE_US 3   // the pull-up's time to lift an open contact's pin

#define PIN_SPECS(node) GPIO_DT_SPEC_GET(node, a_gpios), GPIO_DT_SPEC_GET(node, b_gpios),

static const struct gpio_dt_spec pins[] = {DT_FOREACH_STATUS_OKAY(alps_ec11, PIN_SPECS)};
#define PINS ARRAY_SIZE(pins)
BUILD_ASSERT(PINS <= 32, "a bit per pin");

static uint32_t parked;     // bit per pin: pull-up and interrupt off
static uint32_t open_at_rest; // bit per pin not parked: open when the others were parked
static uint32_t still_from; // uptime of the last turn (or wake)
static struct k_spinlock lock;

static void work_cb(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(rest_work, work_cb);

// The pin as ZMK's driver set it: input with its devicetree flags (pull-up).
static void pull_on(const struct gpio_dt_spec *p) { gpio_pin_configure_dt(p, GPIO_INPUT); }

static void pull_off(const struct gpio_dt_spec *p) {
    gpio_pin_configure(p->port, p->pin, GPIO_INPUT | (p->dt_flags & ~(GPIO_PULL_UP | GPIO_PULL_DOWN)));
}

// Closed: reads low through its pull-up (raw: active-low flags don't matter).
static bool closed(const struct gpio_dt_spec *p) { return gpio_pin_get_raw(p->port, p->pin) == 0; }

// Everything back as the driver had it; `opened` (or -1) gets a level
// interrupt so the driver reads the change it missed.
static void wake(int opened) {
    for (int i = 0; i < (int)PINS; i++) {
        if (!(parked & BIT(i))) {
            continue;
        }
        pull_on(&pins[i]);
        gpio_pin_interrupt_configure_dt(&pins[i], i == opened ? GPIO_INT_LEVEL_HIGH : GPIO_INT_EDGE_BOTH);
    }
    parked = 0;
    still_from = k_uptime_get_32();
}

static void park(void) {
    open_at_rest = 0;
    for (int i = 0; i < (int)PINS; i++) {
        if (!closed(&pins[i])) {
            open_at_rest |= BIT(i);
        }
        if (!(parked & BIT(i)) && closed(&pins[i])) {
            gpio_pin_interrupt_configure_dt(&pins[i], GPIO_INT_DISABLE);
            pull_off(&pins[i]);
            parked |= BIT(i);
        }
    }
}

static void work_cb(struct k_work *work) {
    K_SPINLOCK(&lock) {
        if (parked) {
            // still closed? a moment's pull-up to see
            int opened = -1;
            for (int i = 0; i < (int)PINS && opened < 0; i++) {
                if (parked & BIT(i)) {
                    pull_on(&pins[i]);
                    k_busy_wait(PULL_SETTLE_US);
                    if (!closed(&pins[i])) {
                        opened = i;
                    } else {
                        pull_off(&pins[i]);
                    }
                }
            }
            // or a contact left open has closed: the knob is moving (the driver
            // has heard that one; the parked ones need their pull-ups back)
            for (int i = 0; i < (int)PINS && opened < 0; i++) {
                if ((open_at_rest & BIT(i)) && closed(&pins[i])) {
                    opened = PINS; // none to interrupt: the driver has it
                }
            }
            if (opened >= 0) {
                wake(opened);
            }
        }
        if (!parked && k_uptime_get_32() - still_from >= REST_AFTER_MS) {
            park();
        }
    }
    // parked: poll; otherwise look again once the knobs could be at rest
    k_work_schedule(&rest_work, K_MSEC(parked ? POLL_MS : REST_AFTER_MS));
}

static int turn_listener(const zmk_event_t *eh) {
    K_SPINLOCK(&lock) {
        if (parked) {
            wake(-1);
        }
        still_from = k_uptime_get_32();
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(encoder_rest, turn_listener);
ZMK_SUBSCRIPTION(encoder_rest, zmk_sensor_event);

static int encoder_rest_init(void) {
    still_from = k_uptime_get_32();
    k_work_schedule(&rest_work, K_MSEC(REST_AFTER_MS));
    return 0;
}

// after the EC11 driver (POST_KERNEL) has set its pins up
SYS_INIT(encoder_rest_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
