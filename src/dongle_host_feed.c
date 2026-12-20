/*
 * What the Mac sends the dongle: the time, volume, the app in front and so
 * on, from the Prospector Host app (russwinch/zmk-prospector-host), for the
 * Host screen.
 *
 * It comes over the USB serial port the Keyboard Writer module puts on
 * every build (keyboard_writer.dtsi), which the module only writes to (its
 * greeting) and watches the line state of: nothing here writes to it.
 * Zephyr's CDC ACM driver keeps what arrives in its receive ring (1 KB,
 * there anyway), and this takes it out every POLL_MS, a line at a time:
 *
 *   T <unix seconds> <UTC offset in seconds>   every second
 *   V <volume 0-100, or -> <muted 0/1>
 *   A <the app in front's name>
 *   I <the input source, short>
 *   M <microphone in use 0/1> <camera in use 0/1>
 *   B <the Mac's battery 0-100, or -> <charging 0/1>
 *
 * Any other line is ignored, so the app can send more than this build
 * knows. Nothing heard for STALE_MS and the feed counts as gone; the clock
 * keeps going from the last time sent until then.
 */

#include <stdlib.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>

#include "dongle_host_feed.h"

#define POLL_MS 50
#define STALE_MS 5000
#define LINE_MAX 48

static const struct device *const port = DEVICE_DT_GET(DT_NODELABEL(keyboard_writer_port));

static struct k_spinlock lock;
static struct {
    struct fx_host host; /* all but the clock, which is worked out on asking */
    int64_t unix_s;      /* the Mac's last time, with its offset added: local seconds */
    uint32_t unix_at;    /* k_uptime_get_32 when it came */
    uint32_t heard_at;   /* and when anything last came */
    bool heard;
} feed = {.host = {.volume = FX_HOST_UNKNOWN, .battery = FX_HOST_UNKNOWN}};

static char line[LINE_MAX];
static uint8_t line_len;
static bool line_long; /* past LINE_MAX: dropped to its end */

/* "-" or a number up to `max` (FX_HOST_UNKNOWN for "-" or nonsense) */
static uint8_t percent(const char *s, int max) {
    if (s == NULL || *s == '-' || *s < '0' || *s > '9') {
        return FX_HOST_UNKNOWN;
    }
    const long n = strtol(s, NULL, 10);
    return n < 0 ? 0 : n > max ? (uint8_t)max : (uint8_t)n;
}

/* The next field after `s`'s first space, or NULL. */
static const char *next_field(const char *s) {
    const char *space = s ? strchr(s, ' ') : NULL;
    return space ? space + 1 : NULL;
}

/* Text for the screen: printable ASCII, the rest as '?' */
static void copy_text(char *to, size_t size, const char *from) {
    size_t i = 0;
    for (; from && from[i] && i + 1 < size; i++) {
        to[i] = from[i] >= ' ' && from[i] <= '~' ? from[i] : '?';
    }
    to[i] = '\0';
}

static void take_line(const char *s) {
    if (s[0] == '\0' || (s[1] != ' ' && s[1] != '\0')) {
        return;
    }
    const char *a = s[1] ? s + 2 : NULL, *b = next_field(a);
    const uint32_t now = k_uptime_get_32();
    K_SPINLOCK(&lock) {
        switch (s[0]) {
        case 'T':
            if (a && b) {
                feed.unix_s = strtoll(a, NULL, 10) + strtol(b, NULL, 10);
                feed.unix_at = now;
                feed.host.clock_known = true;
            }
            break;
        case 'V':
            feed.host.volume = percent(a, 100);
            feed.host.muted = b && *b == '1';
            break;
        case 'A':
            copy_text(feed.host.app, sizeof(feed.host.app), a);
            break;
        case 'I':
            copy_text(feed.host.input, sizeof(feed.host.input), a);
            break;
        case 'M':
            feed.host.mic = a && *a == '1';
            feed.host.camera = b && *b == '1';
            break;
        case 'B':
            feed.host.battery = percent(a, 100);
            feed.host.charging = b && *b == '1';
            break;
        default:
            break;
        }
        feed.heard_at = now;
        feed.heard = true;
    }
}

static void poll_cb(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(poll_work, poll_cb);

static void poll_cb(struct k_work *work) {
    unsigned char c;
    /* at most a ring's worth a go, so a flood can't hold up the queue */
    for (int n = 0; n < 1024 && uart_poll_in(port, &c) == 0; n++) {
        if (c == '\n' || c == '\r') {
            if (!line_long && line_len) {
                line[line_len] = '\0';
                take_line(line);
            }
            line_len = 0;
            line_long = false;
        } else if (line_len + 1 < LINE_MAX) {
            line[line_len++] = (char)c;
        } else {
            line_long = true;
        }
    }
    k_work_reschedule(&poll_work, K_MSEC(POLL_MS));
}

/* Days since 1970-01-01 as a date (Howard Hinnant's civil_from_days). */
static void civil(int64_t days, uint8_t *day, uint8_t *month) {
    days += 719468;
    const int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    const unsigned doe = (unsigned)(days - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    *day = (uint8_t)(doy - (153 * mp + 2) / 5 + 1);
    *month = (uint8_t)(mp < 10 ? mp + 3 : mp - 9);
}

void dongle_host_feed_get(struct fx_host *host) {
    const uint32_t now = k_uptime_get_32();
    int64_t local = 0;
    K_SPINLOCK(&lock) {
        *host = feed.host;
        host->live = feed.heard && now - feed.heard_at < STALE_MS;
        local = feed.unix_s + (now - feed.unix_at) / 1000;
    }
    if (!host->live) {
        host->clock_known = false;
    }
    if (host->clock_known) {
        const int64_t days = local >= 0 ? local / 86400 : (local - 86399) / 86400;
        const int32_t secs = (int32_t)(local - days * 86400);
        host->hour = (uint8_t)(secs / 3600);
        host->minute = (uint8_t)(secs / 60 % 60);
        host->second = (uint8_t)(secs % 60);
        host->weekday = (uint8_t)((days % 7 + 11) % 7); /* 1970-01-01 was a Thursday */
        civil(days, &host->day, &host->month);
    }
}

static int dongle_host_feed_init(void) {
    if (!device_is_ready(port)) {
        return 0;
    }
    k_work_reschedule(&poll_work, K_SECONDS(1));
    return 0;
}

SYS_INIT(dongle_host_feed_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
