/*
 * Runs the dongle's screen animations (src/screen_fx) on a computer and
 * writes the frames to stdout as raw RGB, 280x240 each, for fx_preview.py.
 *
 *   main <animation number> <frames> <frames per second> [<theme number> [name]]
 *
 * In that colour theme (colors.h's schemes, from 0; it only shows on the screens
 * drawn in the theme's colours), and with a last argument, with the theme's
 * name over the picture as the dongle shows it when the theme is turned to.
 *
 * The typing is made up: idle, then speeding up to a fast burst, then idle
 * again, with a key press at the matching rate. One key (the left hand's home row) is held down
 * from the start for seven seconds.
 *
 * So is the status: the left half full and the right one flat, on Bluetooth
 * profile 1 with the computer connected, profile 2 from 30% of the way
 * through, then (from 55%) not connected, then (from 80%) over USB, and
 * there profile 3 from 88%; the right half not connected from 92%.
 *
 *   main saver <animation showing> <screensaver animation> <frames per second>
 *
 * The screensaver coming over an animation and going again, as the dongle
 * does it (fx.h): 2 seconds of the animation, the way in, 4 seconds of the
 * screensaver, then a key and typing for the whole of the way out, and 3
 * seconds of the animation back. Without the status text.
 *
 *   main power <animation number> <frames per second>
 *
 * The panel going off and coming back on (FX_TR_CRT_OFF, FX_TR_STATIC): 2
 * seconds of the animation, off, half a second of nothing, on, 2 seconds
 * more. The backlight's own fading isn't shown.
 *
 * FX_PREVIEW_BOARD=waterfowl, corne or urchin in the environment draws that board
 * (its keys, its encoders as knobs, its name) instead of the Forager, with
 * its encoders turned and pressed now and then.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fx.h"
#include "status_overlay.h"

/* FX_PREVIEW_444 in the environment: each pixel as a 12-bit panel (RGB444)
 * would show it, rounded from the RGB565 the screens give */
static void put_rgb(uint8_t *out, uint16_t c) {
    static int q = -1;
    if (q < 0) {
        q = getenv("FX_PREVIEW_444") != NULL;
    }
    if (q) {
        const int r = ((c >> 11) * 15 + 15) / 31, g = (((c >> 5) & 0x3f) * 15 + 31) / 63, b = ((c & 0x1f) * 15 + 15) / 31;
        out[0] = (uint8_t)(r * 17);
        out[1] = (uint8_t)(g * 17);
        out[2] = (uint8_t)(b * 17);
    } else {
        out[0] = (c >> 8) & 0xf8;
        out[1] = (c >> 3) & 0xfc;
        out[2] = (c << 3) & 0xf8;
    }
}

/* The boards FX_PREVIEW_BOARD picks, as their dongles' overlays and
 * src/dongle_screen_fx.c's encoder_keys have them. */
#define RC(row, col) ((row) << 8 | (col))
static const uint16_t waterfowl_keys[] = {
    RC(0, 0), RC(0, 1), RC(0, 2), RC(0, 3), RC(0, 4), RC(0, 5), RC(0, 6), RC(0, 7), RC(0, 8), RC(0, 9),
    RC(1, 0), RC(1, 1), RC(1, 2), RC(1, 3), RC(1, 4), RC(1, 5), RC(1, 6), RC(1, 7), RC(1, 8), RC(1, 9),
    RC(2, 0), RC(2, 1), RC(2, 2), RC(2, 3), RC(2, 4), RC(2, 5), RC(2, 6), RC(2, 7), RC(2, 8), RC(2, 9),
    RC(3, 0), RC(3, 1), RC(3, 2), RC(3, 3), RC(3, 4), RC(3, 5), RC(3, 6), RC(3, 7), RC(3, 8), RC(3, 9),
};
static const int8_t waterfowl_encoders[] = {30, 34, 35, 39};
static const uint16_t corne_keys[] = {
    RC(0, 0), RC(0, 1), RC(0, 2), RC(0, 3), RC(0, 4), RC(0, 5), RC(0, 6), RC(0, 7), RC(0, 8), RC(0, 9), RC(0, 10), RC(0, 11),
    RC(1, 0), RC(1, 1), RC(1, 2), RC(1, 3), RC(1, 4), RC(1, 5), RC(1, 6), RC(1, 7), RC(1, 8), RC(1, 9), RC(1, 10), RC(1, 11),
    RC(2, 0), RC(2, 1), RC(2, 2), RC(2, 3), RC(2, 4), RC(2, 5), RC(2, 6), RC(2, 7), RC(2, 8), RC(2, 9), RC(2, 10), RC(2, 11),
    RC(3, 3), RC(3, 4), RC(3, 5), RC(3, 6), RC(3, 7), RC(3, 8),
};
static const int8_t corne_encoders[] = {36, 41};
#undef RC

/* The board's name, and its encoders' push positions (NULL: none). */
static const char *preview_board(const int8_t **encoders, int *n_encoders) {
    const char *board = getenv("FX_PREVIEW_BOARD");
    *encoders = NULL;
    *n_encoders = 0;
    fx_set_board(FX_BOARD_FORAGER);
    if (board && strcmp(board, "urchin") == 0) {
        fx_set_board(FX_BOARD_URCHIN);
        return "Urchin";
    }
    if (board && strcmp(board, "waterfowl") == 0) {
        fx_set_board(FX_BOARD_WATERFOWL);
        fx_set_keys(waterfowl_keys, sizeof(waterfowl_keys) / sizeof(waterfowl_keys[0]));
        *encoders = waterfowl_encoders;
        *n_encoders = sizeof(waterfowl_encoders);
        return "Waterfowl";
    }
    if (board && strcmp(board, "corne") == 0) {
        fx_set_board(FX_BOARD_CORNE);
        fx_set_keys(corne_keys, sizeof(corne_keys) / sizeof(corne_keys[0]));
        *encoders = corne_encoders;
        *n_encoders = sizeof(corne_encoders);
        return "Aurora Corne";
    }
    return "Forager";
}

/* The board preview_board sets, as FX_BOARD_*. */
static int preview_shape(void) {
    const char *board = getenv("FX_PREVIEW_BOARD");
    return !board                          ? FX_BOARD_FORAGER
           : strcmp(board, "urchin") == 0    ? FX_BOARD_URCHIN
           : strcmp(board, "waterfowl") == 0 ? FX_BOARD_WATERFOWL
           : strcmp(board, "corne") == 0     ? FX_BOARD_CORNE
                                             : FX_BOARD_FORAGER;
}

static uint8_t saver_fb[FX_W * FX_H], saver_canvas[FX_W * FX_H], saver_old[FX_W * FX_H];
static uint16_t saver_palette[256], saver_old_palette[256];
static float saver_fps;
static unsigned saver_seed = 7;
static bool saver_unseen;

/* One frame of `fx`, with a key every `key_every` frames (0: none), shown
 * plain or (kind != FX_TR_NONE) through a transition at `t`. */
static void saver_frame(int fx, float energy, int key_every, int f, int kind, float t) {
    struct fx_status status = {.battery = {100, 60}, .half_connected = {true, true}, .host_connected = true};
    struct fx_input in = {.step = 30.0f / saver_fps, .energy = energy, .status = &status};
    struct fx_transition tr = {.kind = (uint8_t)kind, .t = t, .frame = (uint32_t)f, .fb = saver_fb, .old = saver_old,
                               .palette = saver_palette, .old_palette = saver_old_palette};
    static uint16_t row[FX_W];
    static uint8_t out[FX_W * 2 * 3];

    if (key_every && f % key_every == 0) {
        saver_seed = saver_seed * 1103515245 + 12345;
        in.keys[in.n_keys++] = (saver_seed >> 16) % 34;
    }
    const float wanted = fx_transition_energy(kind, t);
    if (wanted >= 0) {
        in.energy = wanted;
    }
    fx_transition_step(&tr);
    fx_frame(fx, saver_fb, &in);
    /* the rows from a copy, as the dongle works them out while drawing the next frame */
    static uint32_t keep[64 * 1024 / 4];
    if (fx_transition_keep_bytes() <= sizeof(keep)) {
        fx_transition_keep(&tr, keep);
    }
    for (int y = 0; y < FX_H && !saver_unseen; y++) {
        fx_transition_row(&tr, y, row);
        for (int x = 0; x < FX_W * 2; x++) {
            put_rgb(&out[x * 3], row[x / 2]);
        }
        fwrite(out, 1, sizeof(out), stdout);
        fwrite(out, 1, sizeof(out), stdout);
    }
}

static int saver_main(int base, int saver, float fps) {
    const int in_frames = (int)(FX_SAVER_IN_MS * fps / 1000), out_frames = (int)(FX_SAVER_OUT_MS * fps / 1000),
              cut_frames = (int)(FX_SAVER_TUNE_MS * fps / 1000);
    saver_fps = fps;
    fx_set_canvas(saver_canvas);
    static uint32_t spare[FX_W * FX_H / 4];
    fx_set_spare((uint8_t *)spare);
    fx_start(base, saver_palette);
    for (int f = 0; f < 6 * fps; f++) { /* 4 seconds of it unseen, typing, so there is a picture */
        saver_unseen = f < 4 * fps;
        saver_frame(base, saver_unseen ? 0.5f : 0.1f, saver_unseen ? 3 : 0, f, FX_TR_NONE, 0);
    }

    memcpy(saver_old, saver_fb, sizeof(saver_old));
    memcpy(saver_old_palette, saver_palette, sizeof(saver_old_palette));
    fx_start(saver, saver_palette);
    fx_transition_begin(fx_saver_way_in(saver));
    float energy = 0;
    for (int f = 0; f < in_frames; f++) {
        energy = fx_transition_energy(fx_saver_way_in(saver), (float)f / (in_frames - 1));
        saver_frame(saver, 0, 0, f, fx_saver_way_in(saver), (float)f / (in_frames - 1));
    }
    energy = energy < 0 ? 0 : energy;
    for (int f = 0; f < 4 * fps; f++) {
        energy *= 0.94f;
        saver_frame(saver, energy, 0, f, FX_TR_NONE, 0);
    }

    fx_transition_begin(FX_TR_DETUNE);
    for (int f = 0; f < out_frames; f++) { /* a key, and typing */
        energy += (1 - energy) * 0.1f;
        saver_frame(saver, energy, 2, f, FX_TR_DETUNE, (float)f / (out_frames - 1));
    }
    memcpy(saver_old, saver_fb, sizeof(saver_old));
    memcpy(saver_old_palette, saver_palette, sizeof(saver_old_palette));
    fx_start(base, saver_palette);
    fx_transition_begin(FX_TR_TUNE);
    for (int f = 0; f < cut_frames + 3 * fps; f++) {
        saver_frame(base, energy, 2, f, f < cut_frames ? FX_TR_TUNE : FX_TR_NONE, (float)f / (cut_frames - 1));
    }
    return 0;
}

static int power_main(int fx, float fps) {
    const int still = (int)(2 * fps), off = (int)(FX_POWER_OFF_MS * fps / 1000), dark = (int)(fps / 2),
              on = (int)(FX_POWER_ON_MS * fps / 1000);
    saver_fps = fps;
    fx_set_canvas(saver_canvas);
    fx_start(fx, saver_palette);
    for (int f = 0; f < 4 * fps; f++) { /* unseen, typing, so there is a picture */
        saver_unseen = true;
        saver_frame(fx, 0.5f, 3, f, FX_TR_NONE, 0);
    }
    saver_unseen = false;
    for (int f = 0; f < still; f++) {
        saver_frame(fx, 0.3f, 4, f, FX_TR_NONE, 0);
    }
    for (int f = 0; f < off + dark; f++) {
        saver_frame(fx, 0.1f, 0, f, FX_TR_CRT_OFF, f < off ? (float)f / (off - 1) : 1);
    }
    for (int f = 0; f < on; f++) {
        saver_frame(fx, 0.3f, 4, f, FX_TR_STATIC, (float)f / (on - 1));
    }
    for (int f = 0; f < still; f++) {
        saver_frame(fx, 0.3f, 4, f, FX_TR_NONE, 0);
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "saver") == 0 || strcmp(argv[1], "power") == 0)) {
        const int8_t *encoders;
        int n_encoders;
        preview_board(&encoders, &n_encoders); /* the board Showroom builds */
    }
    if (argc > 3 && strcmp(argv[1], "saver") == 0) {
        return saver_main(atoi(argv[2]), atoi(argv[3]), argc > 4 ? atof(argv[4]) : 15);
    }
    if (argc > 2 && strcmp(argv[1], "power") == 0) {
        return power_main(atoi(argv[2]), argc > 3 ? atof(argv[3]) : 15);
    }
    int fx = argc > 1 ? atoi(argv[1]) : 0;
    int frames = argc > 2 ? atoi(argv[2]) : 150;
    float fps = argc > 3 ? atof(argv[3]) : 15;
    const int theme = argc > 4 ? atoi(argv[4]) : 0;
    const bool named = argc > 5;
    char place[16];
    snprintf(place, sizeof(place), "%d/%d", theme + 1, fx_scheme_count());

    static uint8_t fb[FX_W * FX_H], canvas[FX_W * FX_H];
    static uint8_t out[FX_W * 2 * 3], masks[OVERLAY_BYTES];
    static uint16_t row[FX_W * 2];
    uint16_t palette[256];
    struct fx_status status = {.battery = {100, 4}, .half_connected = {true, true}, .profile = 1};
    /* made-up readings for the Debug screen */
    static struct fx_debug debug = {
        .firmware = "B149", .uptime_s = 4365, .reset_cause = 2, .fps = 15, .frame_ms = 38, .heap_known = true, .heap_used = 62, .stack_used = {38, 61, 52, 44, 30, 81},
        .heap_peak = 71,
        .half = {{.up = true, .rssi_known = true, .rssi = -52, .drops = 2, .reason = 0x08},
                 {.up = true, .rssi_known = true, .rssi = -71}},
        .host = {.up = true, .rssi_known = true, .rssi = -48, .drops = 1, .reason = 0x13},
        .usb_reports = 18342, .usb_errors = 0, .presses = {1180, 1093},
        .half_reads = {"OK", "E"}, .half_err = {0, 0x85}, .half_build = {149, 148}, .half_mv = {3912, 3874}, .drain_hundredths_mw = {62, 93}, .drain_rough = {false, true}, .battery_mah = 200, .dongle_mv = 3312, .dongle_temp_known = true, .dongle_temp_c = 31, .usb = 1, .layer = 3, .layer_name = "Nav",
        .layers = 0x9, .bounce_ms = 18, .bounce_key = 23,
    };
    /* the signal and speed histories the dongle keeps, already full when a screen is turned to */
    for (int i = 0; i < FX_HISTORY; i++) {
        debug.signal_log[0][i] = (int8_t)(-52 + (i * 3 % 7) - 3);
        debug.signal_log[1][i] = (int8_t)(-72 + (i * 5 % 13) - 6);
        debug.signal_log[2][i] = i >= 30 && i < 34 ? FX_SIGNAL_DOWN : (int8_t)(-50 + (i * 3 % 5) - 2);
        debug.wpm_log[i] = (uint8_t)(i < 20 ? 0 : 40 + (i * 11 % 30));
    }
    /* and the longer connection history: an idle stretch (the halves asleep),
     * the right half weak twice (amber, red) and down once, the computer down once */
    for (int i = 0; i < FX_CONN_HISTORY; i++) {
        const bool idle = i >= 8 && i < 19;
        debug.conn_log[0][i] = idle ? FX_CONN_IDLE : (int8_t)(-55 - i % 5);
        debug.conn_log[1][i] = idle ? FX_CONN_IDLE : i == 26 ? FX_SIGNAL_DOWN : i == 33 ? -87 : i == 22 ? -92 : i % 7 == 3 ? -79 : -70;
        debug.conn_log[2][i] = idle ? FX_CONN_IDLE : i == 31 ? FX_SIGNAL_DOWN : -50;
    }
    /* and the volts: the halves running down, the right faster; the dongle steady */
    for (int i = 0; i < FX_MV_HISTORY; i++) {
        debug.mv_log[0][i] = (uint16_t)(3912 + (FX_MV_HISTORY - 1 - i) * 4 + i % 3);
        debug.mv_log[1][i] = (uint16_t)(i < 4 ? 0 : 3874 + (FX_MV_HISTORY - 1 - i) * 9);
        debug.mv_log[2][i] = (uint16_t)(3312 + i % 4 - 2);
    }
    /* and the animations' frame rate: none, then one steady, then one heavier */
    for (int i = 0; i < FX_FPS_HISTORY; i++) {
        debug.fps_log[i] = (uint8_t)(i < 6 ? 0 : i < 18 ? 27 + i % 2 : i == 22 ? 7 : 17 + i % 3);
    }
    const int8_t *encoders;
    int n_encoders;
    debug.keyboard = preview_board(&encoders, &n_encoders);
    fx_set_encoders(encoders, n_encoders);

    fx_set_canvas(canvas);
    static uint32_t spare[FX_W * FX_H / 4];
    fx_set_spare(getenv("FX_PREVIEW_NO_SPARE") ? NULL : (uint8_t *)spare);
    fx_set_scheme(theme);
    fx_start(fx, palette);
    overlay_set_memory(masks);
    overlay_set_theme(fx_theme(fx));

    /* FX_PREVIEW_IDLE: no keys, shortcuts or knobs (Board's wide shot, for --steady);
     * FX_PREVIEW_PLAIN: every screen doubled in 2x2 blocks, never smoothed */
    const bool idle = getenv("FX_PREVIEW_IDLE"), plain_double = getenv("FX_PREVIEW_PLAIN");
    float energy = 0, key_debt = 0;
    unsigned key_seed = 7;
    for (int f = 0; f < frames; f++) {
        float at = (float)f / frames;
        /* words per minute: 0 for the first fifth, up to 90, 0 for the last quarter */
        float wpm = at < 0.2f ? 0 : at < 0.75f ? 90 * (at - 0.2f) / 0.35f : 0;
        if (wpm > 90) {
            wpm = 90;
        }
        struct fx_input in = {.step = 30.0f / fps};

        if (idle) {
            wpm = 0;
        }
        key_debt += wpm * 5 / 60 / fps; /* 5 key presses to a word */
        while (key_debt >= 1 && in.n_keys < FX_MAX_KEYS) {
            key_debt -= 1;
            key_seed = key_seed * 1103515245 + 12345;
            in.keys[in.n_keys++] = (key_seed >> 16) % 34;
            /* the Debug screen's log: the press, then the keycode it sent */
            const struct fx_event events[2] = {
                {.kind = 'P', .down = true, .source = in.keys[in.n_keys - 1] % 10 >= 5, .a = in.keys[in.n_keys - 1],
                 .gap_ms = (uint16_t)(12000 / (wpm + 1))},
                {.kind = 'K', .down = true, .a = 7, .b = 4 + in.keys[in.n_keys - 1] % 26, .gap_ms = 1},
            };
            debug.log[0] = debug.log[2];
            debug.log[1] = events[0];
            debug.log[2] = events[1];
            debug.n_log = 3;
            const uint32_t presses = ++debug.presses[events[0].source];
            /* with a thumb key holding a layer and a home row key a modifier, now and then */
            debug.held_layer = presses % 5 < 3 ? 1ull << 31 : 0;
            debug.held_mod = presses % 7 < 2 ? 1ull << 16 : 0;
            debug.held = 1ull << in.keys[in.n_keys - 1] | debug.held_layer | debug.held_mod;
            debug.layer = debug.held_layer ? 3 : 0;
            debug.layer_name = debug.held_layer ? "Nav" : "Mac";
            debug.mods = presses % 7 == 0 ? 0x0a : 0;
            energy += 0.03f;
        }
        /* a few shortcuts, Cmd and a key: one on its own, then three in a row */
        static const struct {
            float at;
            const char *key;
        } shortcuts[] = {{0.36f, "S"}, {0.55f, "C"}, {0.58f, "V"}, {0.61f, "V"}};
        for (unsigned k = 0; !idle && k < sizeof(shortcuts) / sizeof(shortcuts[0]); k++) {
            if (at >= shortcuts[k].at && at - 1.0f / frames < shortcuts[k].at && in.n_keys < FX_MAX_KEYS) {
                in.combo_mods = 0x08;
                snprintf(in.combo_key, sizeof(in.combo_key), "%s", shortcuts[k].key);
                in.keys[in.n_keys++] = (uint8_t)(13 + k);
            }
        }
        float target = wpm / 60 > 1 ? 1 : wpm / 60;
        float rate = (target > energy ? 0.12f : 0.03f) * in.step;
        energy += (target - energy) * (rate > 1 ? 1 : rate);
        if (energy > 1) {
            energy = 1;
        }
        in.energy = energy;
        in.held = !idle && f >= fps * 0.3f && f < fps * 7.3f ? 1ull << 11 : 0;
        /* the encoders: each turned one way then the other in its own stretch,
         * a step every few frames, then pressed for a moment */
        for (int e = 0; !idle && e < n_encoders; e++) {
            const float from = 0.05f + e * 0.2f, t = (at - from) / 0.15f;
            if (t >= 0 && t < 1 && f % 3 == 0) {
                /* as ZMK's EC11 driver gives it: whole degrees, 4 a pulse on the
                 * Waterfowl (80 steps a turn); here a click, 4 pulses, at a time */
                const int step = t < 0.6f ? 16 : -16;
                debug.turned[e] += step;
                if (in.n_keys < FX_MAX_KEYS) {
                    in.keys[in.n_keys++] = (uint8_t)encoders[e]; /* as the dongle has it */
                }
                debug.log[0] = debug.log[1];
                debug.log[1] = debug.log[2];
                debug.log[2] = (struct fx_event){.kind = 'E', .source = 2, .a = e, .b = (uint16_t)step, .gap_ms = 200};
                debug.n_log = 3;
            }
            if (t >= 1 && t < 1.2f) {
                debug.held |= 1ull << encoders[e];
                in.held |= 1ull << encoders[e];
            } else if (t >= 1.2f && t < 1.25f) {
                debug.held &= ~(1ull << encoders[e]);
            }
        }
        memcpy(in.turned, debug.turned, sizeof(in.turned));
        in.wpm = (uint16_t)wpm;

        status.host_connected = at < 0.55f || at >= 0.8f;
        status.usb = at >= 0.8f;
        /* the left half plugged in too: ZMK's 100 is the charger's, so its level is
         * estimated (from 52 when it was plugged in); then the right, plugged in
         * before anything was heard from it, so not known */
        status.charging[0] = at >= 0.8f;
        status.charging[1] = at >= 0.9f;
        for (int half = 0; half < 2; half++) {
            debug.estimating[half] = status.charging[half];
            debug.battery_estimate[half] = half ? 0 : 52 + (int)((at - 0.8f) * 100);
            status.bolt_off[half] = status.charging[half] && debug.battery_estimate[half] > 0 &&
                                    (int)(f * 1000 / fps) % 1000 >= 600;
        }
        status.profile_connected = at >= 0.8f && at < 0.88f;
        /* and from 92% the right half not connected */
        status.half_connected[1] = at < 0.92f;
        debug.half[1].up = status.half_connected[1];
        /* FX_PREVIEW_AWAY=sleep or update: and it said why */
        const char *away = getenv("FX_PREVIEW_AWAY");
        status.half_away[1] = !away ? 0 : !strcmp(away, "sleep") ? FX_AWAY_SLEEP : !strcmp(away, "update") ? FX_AWAY_UPDATE : 0;
        status.profile = at < 0.3f ? 1 : at < 0.88f ? 2 : 3;
        const bool plain = fx_is_debug(fx) || fx_shows_keys(fx);
        if (!plain) {
            overlay_update(&status, (uint32_t)(f * 1000 / fps));
        }

        in.status = &status;
        debug.uptime_s = 4365 + (uint32_t)(f / fps);
        debug.wpm = (uint16_t)wpm;
        debug.host.up = status.host_connected && !status.usb;
        debug.usb = status.usb ? 2 : 1;
        debug.usb_asleep = at >= 0.94f;
        /* readings that wander, as the real ones do */
        key_seed = key_seed * 1103515245 + 12345;
        debug.frame_ms = (uint8_t)(36 + (key_seed >> 16) % 5);
        if (f % (int)fps == 0) {
            debug.half[0].rssi = (int8_t)(-52 + (int)((key_seed >> 8) % 7) - 3);
            debug.half[1].rssi = (int8_t)(-71 + (int)((key_seed >> 12) % 13) - 6);
            debug.host.rssi = (int8_t)(-48 + (int)((key_seed >> 20) % 5) - 2);
            /* and a second more of history, as the dongle's readings thread adds */
            const struct fx_link *links[3] = {&debug.half[0], &debug.half[1], &debug.host};
            for (int i = 0; i < 3; i++) {
                memmove(debug.signal_log[i], debug.signal_log[i] + 1, FX_HISTORY - 1);
                debug.signal_log[i][FX_HISTORY - 1] = i == 2 && status.usb ? 0
                                                      : !links[i]->up      ? FX_SIGNAL_DOWN
                                                                           : links[i]->rssi;
            }
            memmove(debug.wpm_log, debug.wpm_log + 1, FX_HISTORY - 1);
            debug.wpm_log[FX_HISTORY - 1] = (uint8_t)(wpm > 255 ? 255 : wpm);
        }
        in.debug = &debug;
        /* the Boards screen: the board being drawn in use, another asleep, a
         * third with only its left half, pairing a fourth */
        static struct fx_boards boards = {
            .n = 3, .pairing_s = 87,
            .board = {{.board = FX_BOARD_URCHIN, .in_use = true, .paired = {true, true}, .up = {true, true},
                       .battery = {100, 4}},
                      {.board = FX_BOARD_CORNE, .paired = {true, true}, .battery = {62, 58}},
                      {.board = FX_BOARD_FORAGER, .paired = {true, false}, .up = {true, false}, .battery = {41, 0},
                       .charging = {true, false}}},
        };
        boards.board[0].board = (int8_t)preview_shape();
        /* the others: two boards that aren't it */
        for (int i = 1, next = 0; i < 3; i++, next++) {
            next += next == boards.board[0].board;
            boards.board[i].board = (int8_t)next;
        }
        in.boards = &boards;
        fx_frame(fx, fb, &in);
        if (named) {
            fx_draw_notice(fb, fx_scheme_name(theme), place);
        }

        static uint16_t pair[2][FX_W * 2] __attribute__((aligned(4)));
        for (int y = 0; y < FX_H * 2; y++) {
            /* as the dongle does: doubled (fx_smooths), the panel's byte order, then the text */
            if (y % 2 == 0) {
                if (fx_smooths(fx) && !plain_double) {
                    fx_smooth_rows(fb, y / 2, 0, FX_W - 1, palette, pair[0], pair[1]);
                } else {
                    for (int x = 0; x < FX_W * 2; x++) {
                        pair[0][x] = pair[1][x] = palette[fb[(y / 2) * FX_W + x / 2]];
                    }
                }
            }
            for (int x = 0; x < FX_W * 2; x++) {
                uint16_t c = pair[y % 2][x];
                row[x] = (uint16_t)(c >> 8 | c << 8);
            }
            if (!plain) {
                overlay_blend_row(row, 0, y, FX_W * 2);
            }
            for (int x = 0; x < FX_W * 2; x++) {
                uint16_t c = (uint16_t)(row[x] >> 8 | row[x] << 8);
                put_rgb(&out[x * 3], c);
            }
            fwrite(out, 1, sizeof(out), stdout);
        }
    }
    return 0;
}
