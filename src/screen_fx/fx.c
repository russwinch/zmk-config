/*
 * Animations for the Prospector dongle's screen: see fx.h.
 *
 * Each animation is a start function (palette, state) and a frame function.
 * `canvas` is one spare picture they share for whatever has to survive from
 * frame to frame (heat, fading trails); the frame handed in is redrawn
 * completely every time. The
 * caller owns the canvas's memory (fx_set_canvas): the dongle has none to
 * spare for it.
 */

#include "fx.h"
#include "colors.h"

#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* the word-at-a-time ones throughout (fx.h) */
#define memset fx_fill
#define memcpy fx_copy

#define PIXELS (FX_W * FX_H)
#define TWO_PI 6.2831853f

static uint8_t *canvas;

/* The running animation's own state, where it is big: only one runs at a
 * time, and each fills its own in afresh when it starts (fx_start), so they
 * share this. Each is a struct laid over it (OWN), as big as the biggest
 * (Showroom's falling tiles); a build fails if one grows past it. RAM is
 * short: with too little left over, the dongle doesn't start (builds
 * 376-382: Bluetooth's crypto takes its memory from what is left). */
static uint32_t fx_own[800];
#define OWN(type) ((struct type *)fx_own) /* each is __may_alias__ */
#define OWN_FITS(type) _Static_assert(sizeof(struct type) <= sizeof(fx_own), #type " is bigger than fx_own")

void fx_set_canvas(uint8_t *memory) { canvas = memory; }

static uint8_t *spare;      /* fx_set_spare's */
static bool spare_backdrop; /* it holds Showroom's backdrop */
void fx_set_spare(uint8_t *memory) {
    spare = memory;
    spare_backdrop = false;
}

/* --- helpers -------------------------------------------------------------- */

static uint32_t rng_state = 0x2545f491;

static inline uint32_t rnd(void) {
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return rng_state = x;
}

/* -1..1 */
static inline float rndf(void) { return (int32_t)(rnd() & 0xffff) / 32768.0f - 1.0f; }

static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline int clamp_int(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

int fx_corner_inset(int y0, int y1) {
    int inset = 0;
    for (int y = y0; y <= y1; y++) {
        /* how far the middle of the row is into a corner's curve */
        const float yc = y + 0.5f, top = FX_CORNER_R - yc, bottom = yc - (FX_H - FX_CORNER_R);
        const float into = top > bottom ? top : bottom;
        if (into <= 0) {
            continue;
        }
        if (into >= FX_CORNER_R) {
            return FX_W / 2;
        }
        /* the first pixel whose middle is on the panel, and one more for the
         * radius being a measurement of another maker's glass */
        const float edge = FX_CORNER_R - sqrtf(FX_CORNER_R * FX_CORNER_R - into * into);
        const int need = (int)ceilf(edge - 0.5f) + 1;
        inset = need > inset ? need : inset;
    }
    return inset;
}

static inline uint16_t rgb(int r, int g, int b) {
    return (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
}

static const struct scheme *scheme = &schemes[0];

int fx_scheme_count(void) { return SCHEMES; }

const char *fx_scheme_name(int which) { return which >= 0 && which < SCHEMES ? schemes[which].name : ""; }

void fx_set_scheme(int which) { scheme = &schemes[which >= 0 && which < SCHEMES ? which : 0]; }

/* `k` 256ths of the way from `a` to `b`. */
static struct color mix(struct color a, struct color b, int k) {
    return (struct color){(uint8_t)(a.r + (b.r - a.r) * k / 256), (uint8_t)(a.g + (b.g - a.g) * k / 256),
                          (uint8_t)(a.b + (b.b - a.b) * k / 256)};
}

static inline uint16_t color565(struct color c) { return rgb(c.r, c.g, c.b); }

/* --- the colour theme that is set: colors.h has the list ------------------- */

/* Fill palette entries with a gradient through `stops` (ascending `at`). */
static void gradient(uint16_t *palette, const struct stop *stops, int n) {
    for (int s = 0; s < n - 1; s++) {
        const struct stop *a = &stops[s], *b = &stops[s + 1];
        int span = b->at - a->at;
        for (int i = 0; i <= span; i++) {
            palette[a->at + i] = rgb(a->r + (b->r - a->r) * i / span, a->g + (b->g - a->g) * i / span,
                                     a->b + (b->b - a->b) * i / span);
        }
    }
}

static inline void plot(uint8_t *buf, int x, int y, uint8_t c) {
    if ((unsigned)x < FX_W && (unsigned)y < FX_H) {
        buf[y * FX_W + x] = c;
    }
}

/* A line; with `under`, only where the picture is still black. */
static void line_on(uint8_t *buf, int x0, int y0, int x1, int y1, uint8_t c, bool under) {
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (int guard = 0; guard < 400; guard++) {
        if ((unsigned)x0 < FX_W && (unsigned)y0 < FX_H && !(under && buf[y0 * FX_W + x0])) {
            buf[y0 * FX_W + x0] = c;
        }
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

static void line(uint8_t *buf, int x0, int y0, int x1, int y1, uint8_t c) {
    line_on(buf, x0, y0, x1, y1, c, false);
}

/* --- the keys --------------------------------------------------------------- */

/* Where each key position is on the board (fx_set_keys). Until the dongle
 * says, the Urchin and Forager: three rows of ten, two thumb keys a side. */
#define RC(row, col) ((row) << 8 | (col))
static const uint16_t urchin_keys[] = {
    RC(0, 0), RC(0, 1), RC(0, 2), RC(0, 3), RC(0, 4), RC(0, 5), RC(0, 6), RC(0, 7), RC(0, 8), RC(0, 9),
    RC(1, 0), RC(1, 1), RC(1, 2), RC(1, 3), RC(1, 4), RC(1, 5), RC(1, 6), RC(1, 7), RC(1, 8), RC(1, 9),
    RC(2, 0), RC(2, 1), RC(2, 2), RC(2, 3), RC(2, 4), RC(2, 5), RC(2, 6), RC(2, 7), RC(2, 8), RC(2, 9),
    RC(3, 3), RC(3, 4), RC(3, 5), RC(3, 6),
};
#undef RC
static const uint16_t *key_places = urchin_keys;
static int key_count = sizeof(urchin_keys) / sizeof(urchin_keys[0]);
static int board_cols = 10;

void fx_set_keys(const uint16_t *places, int count) {
    if (places == NULL || count <= 0) {
        return;
    }
    key_places = places;
    key_count = count;
    board_cols = 2;
    for (int i = 0; i < count; i++) {
        const int cols = (places[i] & 0xff) + 1;
        board_cols = cols > board_cols ? cols : board_cols;
    }
    board_cols += board_cols & 1; /* the halves are the same width */
}

/* A key's own column and row on its board; a position the board hasn't got
 * counts as the middle of the bottom row. */
static inline int board_col(int key) { return key < key_count ? key_places[key] & 0xff : board_cols / 2; }
static inline int board_row(int key) { return key < key_count ? key_places[key] >> 8 : 3; }

/* The key positions that are an encoder's push, by sensor (fx_set_encoders). */
static int8_t encoder_keys[FX_MAX_ENCODERS];
static int encoder_count;

void fx_set_encoders(const int8_t *keys, int count) {
    encoder_count = 0;
    for (int i = 0; keys != NULL && i < count && i < FX_MAX_ENCODERS; i++) {
        encoder_keys[encoder_count++] = keys[i];
    }
}

/* The encoder a key position is the push of, or -1. */
static int key_encoder(int key) {
    for (int i = 0; i < encoder_count; i++) {
        if (encoder_keys[i] == key) {
            return i;
        }
    }
    return -1;
}

/* The board's shape, for the Keys screen (fx_set_board). */
#include "boards.h"
static const struct fx_board *shape = &fx_boards[FX_BOARD_URCHIN];

void fx_set_board(int which) {
    if (which >= 0 && which < FX_BOARDS) {
        shape = &fx_boards[which];
    }
}

/* The same for the animations, which take every board for 10 columns by 4
 * rows: on a wider one the outer columns count as the ones next to them, so
 * each half's keys stay on its side. */
static inline int key_col(uint8_t key) {
    const int col = board_col(key) - (board_cols - 10) / 2;
    return col < 0 ? 0 : col > 9 ? 9 : col;
}
static inline int key_row(uint8_t key) { return board_row(key) < 3 ? board_row(key) : 3; }

/* Where across the screen a key lands: its column. */
static int key_x(uint8_t key) { return 8 + key_col(key) * 13 + (int)(rnd() % 7); }

/* --- a half that isn't connected -------------------------------------------- */

/*
 * The same on every screen that draws the board but Showroom (the
 * screensaver: the halves are mostly asleep then): its keys flashing red and grey when its link dropped; grey when it said
 * it was going to sleep; flashing green while it is being updated
 * (fx_status.half_away, src/half_goodbye.c). Typist, Status and Debug also
 * say SLEEP or UPDATE.
 */
enum { HALF_UP, HALF_DROPPED, HALF_ASLEEP, HALF_UPDATING };
#define AWAY_FLASH 30    /* 30ths of a second: green (or red) two thirds of it */
static float away_clock; /* timed in fx_frame */

/* Why half `half` is away (FX_AWAY_*), or 0: connected, or it didn't say.
 * Connected is the link being up where the Debug readings are there, else
 * ZMK's split connection. */
static uint8_t half_away(const struct fx_input *in, int half) {
    const bool up = in->debug ? in->debug->half[half].up : in->status == NULL || in->status->half_connected[half];
    return up || in->status == NULL ? 0 : in->status->half_away[half];
}

static int half_look(const struct fx_input *in, int half) {
    const bool up = in->debug ? in->debug->half[half].up : in->status == NULL || in->status->half_connected[half];
    switch (half_away(in, half)) {
    case FX_AWAY_SLEEP:
        return HALF_ASLEEP;
    case FX_AWAY_UPDATE:
        return (int)away_clock % AWAY_FLASH < AWAY_FLASH * 2 / 3 ? HALF_UPDATING : HALF_UP;
    default:
        return up                                                     ? HALF_UP
               : (int)away_clock % AWAY_FLASH < AWAY_FLASH * 2 / 3 ? HALF_DROPPED
                                                                     : HALF_ASLEEP;
    }
}

/* --- text ------------------------------------------------------------------ */

/* X11's "5x7" (misc-fixed, public domain), ' ' to '~': top row first, left
 * dot in bit 4. Characters are 5 apart, the gap included. */
static const uint8_t font[][7] = {
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, /*   */
    {0x04, 0x04, 0x04, 0x04, 0x00, 0x04, 0x00}, /* ! */
    {0x0a, 0x0a, 0x0a, 0x00, 0x00, 0x00, 0x00}, /* " */
    {0x00, 0x0a, 0x1f, 0x0a, 0x1f, 0x0a, 0x00}, /* # */
    {0x00, 0x0e, 0x14, 0x0e, 0x05, 0x0e, 0x00}, /* $ */
    {0x10, 0x12, 0x04, 0x08, 0x12, 0x02, 0x00}, /* % */
    {0x00, 0x08, 0x14, 0x08, 0x14, 0x0a, 0x00}, /* & */
    {0x04, 0x04, 0x04, 0x00, 0x00, 0x00, 0x00}, /* ' */
    {0x04, 0x08, 0x08, 0x08, 0x08, 0x04, 0x00}, /* ( */
    {0x08, 0x04, 0x04, 0x04, 0x04, 0x08, 0x00}, /* ) */
    {0x00, 0x0a, 0x04, 0x0e, 0x04, 0x0a, 0x00}, /* * */
    {0x00, 0x04, 0x04, 0x1f, 0x04, 0x04, 0x00}, /* + */
    {0x00, 0x00, 0x00, 0x00, 0x06, 0x04, 0x08}, /* , */
    {0x00, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00}, /* - */
    {0x00, 0x00, 0x00, 0x00, 0x0c, 0x0c, 0x00}, /* . */
    {0x00, 0x02, 0x04, 0x08, 0x10, 0x00, 0x00}, /* / */
    {0x04, 0x0a, 0x0a, 0x0a, 0x0a, 0x04, 0x00}, /* 0 */
    {0x04, 0x0c, 0x04, 0x04, 0x04, 0x0e, 0x00}, /* 1 */
    {0x0c, 0x12, 0x02, 0x04, 0x08, 0x1e, 0x00}, /* 2 */
    {0x1e, 0x02, 0x0c, 0x02, 0x12, 0x0c, 0x00}, /* 3 */
    {0x04, 0x0c, 0x14, 0x1e, 0x04, 0x04, 0x00}, /* 4 */
    {0x1e, 0x10, 0x1c, 0x02, 0x12, 0x0c, 0x00}, /* 5 */
    {0x0c, 0x10, 0x1c, 0x12, 0x12, 0x0c, 0x00}, /* 6 */
    {0x1e, 0x02, 0x04, 0x04, 0x08, 0x08, 0x00}, /* 7 */
    {0x0c, 0x12, 0x0c, 0x12, 0x12, 0x0c, 0x00}, /* 8 */
    {0x0c, 0x12, 0x12, 0x0e, 0x02, 0x0c, 0x00}, /* 9 */
    {0x00, 0x0c, 0x0c, 0x00, 0x0c, 0x0c, 0x00}, /* : */
    {0x00, 0x0c, 0x0c, 0x00, 0x0c, 0x08, 0x10}, /* ; */
    {0x00, 0x02, 0x04, 0x08, 0x04, 0x02, 0x00}, /* < */
    {0x00, 0x00, 0x1e, 0x00, 0x1e, 0x00, 0x00}, /* = */
    {0x00, 0x08, 0x04, 0x02, 0x04, 0x08, 0x00}, /* > */
    {0x04, 0x0a, 0x02, 0x04, 0x00, 0x04, 0x00}, /* ? */
    {0x0c, 0x12, 0x16, 0x16, 0x10, 0x0c, 0x00}, /* @ */
    {0x0c, 0x12, 0x12, 0x1e, 0x12, 0x12, 0x00}, /* A */
    {0x1c, 0x12, 0x1c, 0x12, 0x12, 0x1c, 0x00}, /* B */
    {0x0c, 0x12, 0x10, 0x10, 0x12, 0x0c, 0x00}, /* C */
    {0x1c, 0x12, 0x12, 0x12, 0x12, 0x1c, 0x00}, /* D */
    {0x1e, 0x10, 0x1c, 0x10, 0x10, 0x1e, 0x00}, /* E */
    {0x1e, 0x10, 0x1c, 0x10, 0x10, 0x10, 0x00}, /* F */
    {0x0c, 0x12, 0x10, 0x16, 0x12, 0x0e, 0x00}, /* G */
    {0x12, 0x12, 0x1e, 0x12, 0x12, 0x12, 0x00}, /* H */
    {0x0e, 0x04, 0x04, 0x04, 0x04, 0x0e, 0x00}, /* I */
    {0x02, 0x02, 0x02, 0x02, 0x12, 0x0c, 0x00}, /* J */
    {0x12, 0x14, 0x18, 0x18, 0x14, 0x12, 0x00}, /* K */
    {0x10, 0x10, 0x10, 0x10, 0x10, 0x1e, 0x00}, /* L */
    {0x12, 0x1e, 0x1e, 0x12, 0x12, 0x12, 0x00}, /* M */
    {0x12, 0x1a, 0x1a, 0x16, 0x16, 0x12, 0x00}, /* N */
    {0x0c, 0x12, 0x12, 0x12, 0x12, 0x0c, 0x00}, /* O */
    {0x1c, 0x12, 0x12, 0x1c, 0x10, 0x10, 0x00}, /* P */
    {0x0c, 0x12, 0x12, 0x12, 0x1a, 0x0c, 0x02}, /* Q */
    {0x1c, 0x12, 0x12, 0x1c, 0x14, 0x12, 0x00}, /* R */
    {0x0c, 0x12, 0x08, 0x04, 0x12, 0x0c, 0x00}, /* S */
    {0x0e, 0x04, 0x04, 0x04, 0x04, 0x04, 0x00}, /* T */
    {0x12, 0x12, 0x12, 0x12, 0x12, 0x0c, 0x00}, /* U */
    {0x12, 0x12, 0x12, 0x12, 0x0c, 0x0c, 0x00}, /* V */
    {0x12, 0x12, 0x12, 0x1e, 0x1e, 0x12, 0x00}, /* W */
    {0x12, 0x12, 0x0c, 0x0c, 0x12, 0x12, 0x00}, /* X */
    {0x0a, 0x0a, 0x0a, 0x04, 0x04, 0x04, 0x00}, /* Y */
    {0x1e, 0x02, 0x04, 0x08, 0x10, 0x1e, 0x00}, /* Z */
    {0x0e, 0x08, 0x08, 0x08, 0x08, 0x0e, 0x00}, /* [ */
    {0x00, 0x10, 0x08, 0x04, 0x02, 0x00, 0x00}, /* backslash */
    {0x0e, 0x02, 0x02, 0x02, 0x02, 0x0e, 0x00}, /* ] */
    {0x04, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ^ */
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x1e, 0x00}, /* _ */
    {0x08, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ` */
    {0x00, 0x00, 0x0e, 0x12, 0x16, 0x0a, 0x00}, /* a */
    {0x10, 0x10, 0x1c, 0x12, 0x12, 0x1c, 0x00}, /* b */
    {0x00, 0x00, 0x0c, 0x10, 0x10, 0x0c, 0x00}, /* c */
    {0x02, 0x02, 0x0e, 0x12, 0x12, 0x0e, 0x00}, /* d */
    {0x00, 0x00, 0x0c, 0x16, 0x18, 0x0c, 0x00}, /* e */
    {0x04, 0x0a, 0x08, 0x1c, 0x08, 0x08, 0x00}, /* f */
    {0x00, 0x00, 0x0e, 0x12, 0x0c, 0x10, 0x0e}, /* g */
    {0x10, 0x10, 0x1c, 0x12, 0x12, 0x12, 0x00}, /* h */
    {0x04, 0x00, 0x0c, 0x04, 0x04, 0x0e, 0x00}, /* i */
    {0x02, 0x00, 0x02, 0x02, 0x02, 0x0a, 0x04}, /* j */
    {0x10, 0x10, 0x14, 0x18, 0x14, 0x12, 0x00}, /* k */
    {0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e, 0x00}, /* l */
    {0x00, 0x00, 0x14, 0x1e, 0x12, 0x12, 0x00}, /* m */
    {0x00, 0x00, 0x1c, 0x12, 0x12, 0x12, 0x00}, /* n */
    {0x00, 0x00, 0x0c, 0x12, 0x12, 0x0c, 0x00}, /* o */
    {0x00, 0x00, 0x1c, 0x12, 0x12, 0x1c, 0x10}, /* p */
    {0x00, 0x00, 0x0e, 0x12, 0x12, 0x0e, 0x02}, /* q */
    {0x00, 0x00, 0x1c, 0x12, 0x10, 0x10, 0x00}, /* r */
    {0x00, 0x00, 0x0e, 0x18, 0x06, 0x1c, 0x00}, /* s */
    {0x08, 0x08, 0x1c, 0x08, 0x08, 0x06, 0x00}, /* t */
    {0x00, 0x00, 0x12, 0x12, 0x12, 0x0e, 0x00}, /* u */
    {0x00, 0x00, 0x0a, 0x0a, 0x0a, 0x04, 0x00}, /* v */
    {0x00, 0x00, 0x12, 0x12, 0x1e, 0x1e, 0x00}, /* w */
    {0x00, 0x00, 0x12, 0x0c, 0x0c, 0x12, 0x00}, /* x */
    {0x00, 0x00, 0x12, 0x12, 0x0a, 0x04, 0x08}, /* y */
    {0x00, 0x00, 0x1e, 0x04, 0x08, 0x1e, 0x00}, /* z */
    {0x02, 0x04, 0x0c, 0x04, 0x04, 0x02, 0x00}, /* { */
    {0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x00}, /* | */
    {0x08, 0x04, 0x06, 0x04, 0x04, 0x08, 0x00}, /* } */
    {0x0a, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00}, /* ~ */
};

static const uint8_t bolt[7] = {0x02, 0x06, 0x0c, 0x1f, 0x06, 0x0c, 0x08};
/* ⌃ ⌥ ⇧ ⌘, as FX_GLYPH_CTRL to FX_GLYPH_GUI */
static const uint8_t mod_glyphs[4][7] = {
    {0x00, 0x00, 0x04, 0x0a, 0x11, 0x00, 0x00},
    {0x00, 0x1b, 0x04, 0x04, 0x02, 0x03, 0x00},
    {0x04, 0x0a, 0x11, 0x1b, 0x0a, 0x0e, 0x00},
    {0x1b, 0x1f, 0x0a, 0x1f, 0x1b, 0x00, 0x00},
};

const uint8_t *fx_glyph_rows(char c) {
    if (c == FX_GLYPH_BOLT) {
        return bolt;
    }
    if (c >= FX_GLYPH_CTRL && c <= FX_GLYPH_GUI) {
        return mod_glyphs[c - FX_GLYPH_CTRL];
    }
    return c < ' ' || c > '~' ? NULL : font[c - ' '];
}

static void glyph(uint8_t *fb, int x, int y, char c, uint8_t color) {
    const uint8_t *rows = fx_glyph_rows(c);
    if (rows == NULL) {
        return;
    }
    for (int row = 0; row < 7; row++) {
        for (int col = 0; col < 5; col++) {
            if (rows[row] & (0x10 >> col)) {
                plot(fb, x + col, y + row, color);
            }
        }
    }
}

/* --- warp: a starfield you fly through, steered by where you type ---------- */

/*
 * Stars come out of a vanishing point that wanders, and leans towards the
 * side of the board being typed on. Each key fires a few coloured comets out
 * through that key's place on the screen (left hand cyan, right hand amber,
 * thumbs magenta). At speed, the rings of a tunnel come past, in the colour
 * of the last key.
 */

#define STARS 110
#define COMETS_PER_KEY 4
#define WARP_RINGS 8
#define WARP_LEVELS 63    /* palette: 4 colours x 63 brightness levels */
#define WARP_SCALE 70.0f  /* pixels from the vanishing point, for 1 across at depth 1 */
#define RING_FAR 2.0f     /* depth a ring appears at */
#define RING_RADIUS 0.55f /* 38 pixels at depth 1 */

struct __attribute__((__may_alias__)) warp_own {
    struct {
        float x, y, z;
        uint8_t hue, comet;
    } stars[STARS];
};
OWN_FITS(warp_own);
#define stars (OWN(warp_own)->stars)
static struct {
    float z, turn; /* z <= 0: not in use */
    uint8_t hue;
} rings[WARP_RINGS];
static float warp_kick, warp_time, warp_ring_gap;
static float warp_cx, warp_cy;       /* the vanishing point */
static float warp_lean_x, warp_lean_y; /* -1..1: where the typing is */
static int warp_next, warp_hue;

static void star_spawn(int i, float z) {
    stars[i].x = rndf();
    stars[i].y = rndf();
    stars[i].z = z;
    stars[i].hue = 0;
    stars[i].comet = 0;
}

static void warp_start(uint16_t *palette) {
    for (int h = 0; h < 4; h++) {
        gradient(palette, &warp_stops[h * 4], 4);
    }
    for (int i = 0; i < STARS; i++) {
        star_spawn(i, 0.05f + (rnd() & 1023) / 1080.0f);
    }
    memset(rings, 0, sizeof(rings));
    warp_kick = warp_time = warp_ring_gap = 0;
    warp_cx = FX_W / 2;
    warp_cy = FX_H / 2;
    warp_lean_x = warp_lean_y = 0;
    warp_hue = 0;
}

static void warp_key(uint8_t key) {
    /* the key's place, as a direction from the vanishing point */
    float tx = (key_col(key) - 4.5f) / 4.5f, ty = (key_row(key) - 1.5f) / 1.5f;
    warp_hue = key_row(key) == 3 ? 3 : key_col(key) < 5 ? 1 : 2;
    warp_lean_x = clampf(warp_lean_x + tx * 0.3f, -1.0f, 1.0f);
    warp_lean_y = clampf(warp_lean_y + ty * 0.3f, -1.0f, 1.0f);

    for (int i = 0; i < COMETS_PER_KEY; i++) {
        warp_next = (warp_next + 1) % STARS;
        /* starts close in, and is at the key's place by depth 0.4 */
        stars[warp_next].x = (tx * 0.8f + rndf() * 0.07f) * 0.4f;
        stars[warp_next].y = (ty * 0.6f + rndf() * 0.07f) * 0.4f;
        stars[warp_next].z = 1.6f + rndf() * 0.3f;
        stars[warp_next].hue = warp_hue;
        stars[warp_next].comet = 1;
    }
}

static void warp_frame(uint8_t *fb, const struct fx_input *in) {
    warp_kick = warp_kick * 0.85f + in->n_keys * 0.012f;
    float speed = (0.003f + in->energy * 0.045f + warp_kick) * in->step;
    warp_time += in->step;

    for (int k = 0; k < in->n_keys; k++) {
        warp_key(in->keys[k]);
    }

    /* the vanishing point: a slow wander, plus the lean, which eases back */
    float ease = clampf(0.08f * in->step, 0.0f, 1.0f);
    warp_lean_x -= warp_lean_x * ease * 0.3f;
    warp_lean_y -= warp_lean_y * ease * 0.3f;
    warp_cx += (FX_W / 2 + sinf(warp_time * 0.011f) * 9 + warp_lean_x * 28 - warp_cx) * ease;
    warp_cy += (FX_H / 2 + sinf(warp_time * 0.017f + 1) * 6 + warp_lean_y * 16 - warp_cy) * ease;
    int cx = (int)warp_cx, cy = (int)warp_cy;

    /* trails: short when idle, long at speed. Each colour fades to its own black. */
    int fade = 8 + (int)(15 * (1.0f - in->energy));
    uint8_t faded[FX_COLORS];
    for (int i = 0; i < FX_COLORS; i++) {
        faded[i] = i % WARP_LEVELS > fade ? i - fade : 0;
    }
    for (int i = 0; i < PIXELS; i++) {
        canvas[i] = faded[canvas[i]];
    }

    for (int i = 0; i < STARS; i++) {
        float z0 = stars[i].z;
        /* comets fly even when the stars are only drifting */
        float z1 = z0 - speed - (stars[i].comet ? 0.03f * in->step : 0);
        if (z1 < 0.03f) {
            star_spawn(i, 1.0f);
            continue;
        }
        int x0 = cx + (int)(stars[i].x / z0 * WARP_SCALE), y0 = cy + (int)(stars[i].y / z0 * WARP_SCALE);
        int x1 = cx + (int)(stars[i].x / z1 * WARP_SCALE), y1 = cy + (int)(stars[i].y / z1 * WARP_SCALE);
        stars[i].z = z1;
        if ((unsigned)x1 >= FX_W || (unsigned)y1 >= FX_H) {
            star_spawn(i, 1.0f);
            continue;
        }
        int level = stars[i].comet ? 40 + (int)((RING_FAR - z1) * 14) : 15 + (int)((1.0f - z1) * 47);
        uint8_t c = stars[i].hue * WARP_LEVELS + (level > 62 ? 62 : level);
        line(canvas, x0, y0, x1, y1, c);
        if (stars[i].comet) {
            /* twice as thick */
            line(canvas, x0 + 1, y0, x1 + 1, y1, c);
            line(canvas, x0, y0 + 1, x1, y1 + 1, c);
        }
    }
    memcpy(fb, canvas, PIXELS);

    /* the tunnel: hexagons, each turned a little from the one before. They
     * fade in from a fifth of full speed, and go behind the stars. */
    float show = clampf((in->energy - 0.2f) * 2.5f, 0.0f, 1.0f);
    warp_ring_gap += speed;
    bool spawn = warp_ring_gap > 0.24f;
    if (spawn) {
        warp_ring_gap = 0;
    }
    for (int i = 0; i < WARP_RINGS; i++) {
        if (rings[i].z <= 0) {
            if (spawn && show > 0) {
                rings[i].z = RING_FAR;
                rings[i].turn = warp_time * 0.02f;
                rings[i].hue = warp_hue;
                spawn = false;
            }
            continue;
        }
        rings[i].z -= speed;
        float radius = RING_RADIUS / rings[i].z * WARP_SCALE;
        if (rings[i].z < 0.05f || radius > 115) { /* past the corners */
            rings[i].z = 0;
            continue;
        }
        int level = (int)(show * (3 + (RING_FAR - rings[i].z) * 15));
        if (level < 1) {
            continue;
        }
        uint8_t c = rings[i].hue * WARP_LEVELS + level;
        int px = cx + (int)(cosf(rings[i].turn) * radius), py = cy + (int)(sinf(rings[i].turn) * radius);
        for (int corner = 1; corner <= 6; corner++) {
            float angle = rings[i].turn + corner * (TWO_PI / 6);
            int qx = cx + (int)(cosf(angle) * radius), qy = cy + (int)(sinf(angle) * radius);
            line_on(fb, px, py, qx, qy, c, true);
            px = qx;
            py = qy;
        }
    }
}

/* --- code: a program being written in an alien script ---------------------- */

/*
 * Lines of made-up code, with indents, words and comments, written down the
 * page from the top as a terminal's are; once the page is full each new
 * line pushes the rest up and off the top. It writes slowly on its own; each
 * key adds two characters (the same key always gives the same one), so at
 * speed the page races. The letters are drawn up afresh from a few strokes
 * each time the firmware starts.
 */

#define CODE_COLS 27
#define CODE_ROWS 14
#define CODE_PITCH 7  /* rows; characters are 5 apart */
#define CODE_GLYPHS 64 /* 0 is the space */
#define CODE_LEVELS 63 /* palette: 4 colours x 63 brightness levels */
#define CODE_BOTTOM 86 /* top of the last line of the page */

struct __attribute__((__may_alias__)) code_own {
    struct {
        uint8_t glyph, hue, heat;
    } code_cell[CODE_ROWS][CODE_COLS];
    uint32_t code_glyphs[CODE_GLYPHS]; /* 4x5 dots */
};
OWN_FITS(code_own);
#define code_cell (OWN(code_own)->code_cell)
#define code_glyphs (OWN(code_own)->code_glyphs)
static int code_row, code_col, code_indent, code_line_end, code_word, code_hue;
static bool code_comment;
static float code_pending, code_scroll;

static void code_make_glyphs(void) {
    for (int g = 1; g < CODE_GLYPHS; g++) {
        uint32_t bits = 0;
        int strokes = 2 + (int)(rnd() % 2);
        for (int s = 0; s < strokes; s++) {
            uint32_t r = rnd();
            int from = (r >> 4) % 3, to = from + 1 + (int)((r >> 8) % 3);
            if (r & 1) { /* across: on the top, middle or bottom row */
                int y = (int)((r >> 12) % 3) * 2;
                for (int x = from; x <= to && x < 4; x++) {
                    bits |= 1u << (y * 4 + x);
                }
            } else { /* down: on either side, or one in */
                static const uint8_t columns[] = {0, 3, 0, 3, 1, 2};
                int x = columns[(r >> 12) % 6];
                for (int y = from; y <= to + 1 && y < 5; y++) {
                    bits |= 1u << (y * 4 + x);
                }
            }
        }
        if (rnd() % 3 == 0) {
            bits |= 1u << (rnd() % 20); /* a dot */
        }
        code_glyphs[g] = bits;
    }
}

static void code_new_line(void) {
    if (code_row < CODE_ROWS - 1) {
        code_row++;
    } else {
        memmove(code_cell[0], code_cell[1], sizeof(code_cell) - sizeof(code_cell[0]));
        memset(code_cell[CODE_ROWS - 1], 0, sizeof(code_cell[0]));
        code_scroll = CODE_PITCH;
    }

    uint32_t r = rnd();
    code_indent += (int)(r % 3) - 1;
    code_indent = code_indent < 0 ? 0 : code_indent > 4 ? 4 : code_indent;
    code_col = code_indent * 2;
    code_line_end = code_col + 3 + (int)((r >> 4) % 17);
    if (code_line_end > CODE_COLS) {
        code_line_end = CODE_COLS;
    }
    code_comment = (r >> 12) % 7 == 0;
    code_word = 0;
    if ((r >> 16) % 9 == 0) {
        code_line_end = code_col; /* a blank line */
    }
}

static void code_write(uint8_t glyph) {
    if (code_col >= code_line_end) {
        code_new_line();
        return;
    }
    if (code_word == 0) {
        /* the next word, after a space: mostly green, some cyan and amber */
        uint32_t r = rnd();
        code_word = 1 + (int)(r % 6);
        code_hue = code_comment ? 3 : (r >> 8) % 10 < 6 ? 0 : (r >> 8) % 10 < 8 ? 1 : 2;
        if (code_col > code_indent * 2) {
            code_col++;
            return;
        }
    }
    code_word--;
    code_cell[code_row][code_col].glyph = glyph;
    code_cell[code_row][code_col].hue = (uint8_t)code_hue;
    code_cell[code_row][code_col].heat = CODE_LEVELS - 1;
    code_col++;
}

/* An empty page, about to be written on. */
static void code_clear(void) {
    memset(code_cell, 0, sizeof(code_cell));
    code_indent = 0;
    code_pending = code_scroll = 0;
    code_row = 0; /* row 0 is off the top of the screen: the first line is row 1 */
    code_new_line();
}

static void code_start(uint16_t *palette) {
    for (int h = 0; h < 4; h++) {
        gradient(palette, &code_stops[h * 4], 4);
    }
    code_make_glyphs(); /* fx_own: another animation's since */
    code_clear();
}

static void code_frame(uint8_t *fb, const struct fx_input *in) {
    for (int k = 0; k < in->n_keys; k++) {
        uint8_t glyph = 1 + in->keys[k] * 5 % (CODE_GLYPHS - 1);
        code_write(glyph);
        code_write(1 + (glyph + 30) % (CODE_GLYPHS - 1));
    }
    code_pending += in->step * (0.07f + in->energy * 0.5f);
    for (; code_pending >= 1; code_pending -= 1) {
        code_write(1 + rnd() % (CODE_GLYPHS - 1));
    }
    code_scroll -= in->step * 2;
    if (code_scroll < 0) {
        code_scroll = 0;
    }

    memset(fb, 0, PIXELS);
    int cool = 2 + (int)(in->step * 3);
    for (int r = 0; r < CODE_ROWS; r++) {
        int top = CODE_BOTTOM - (CODE_ROWS - 1 - r) * CODE_PITCH + (int)code_scroll;
        if (r > code_row) {
            break;
        }
        int base = 46 - 2 * (code_row - r); /* dimmer on the way up */
        /* a letter the corners' curve would cut into isn't written there */
        const int inset = fx_corner_inset(top + 1, top + 5);
        for (int c = 0; c < CODE_COLS; c++) {
            if (code_cell[r][c].glyph == 0) {
                continue;
            }
            /* written white hot, cooling to its colour */
            int heat = code_cell[r][c].heat;
            code_cell[r][c].heat = heat > cool ? heat - cool : 0;
            if (3 + c * 5 < inset || 3 + c * 5 + 3 >= FX_W - inset) {
                continue;
            }
            uint8_t color = code_cell[r][c].hue * CODE_LEVELS + (heat > base ? heat : base);
            uint32_t bits = code_glyphs[code_cell[r][c].glyph];
            for (int y = 0; y < 5; y++) {
                for (int x = 0; x < 4; x++, bits >>= 1) {
                    if (bits & 1) {
                        plot(fb, 3 + c * 5 + x, top + 1 + y, color);
                    }
                }
            }
        }
    }
    /* the cursor, unless it is in a corner's curve as the letters aren't */
    const int cursor_x = 3 + (code_col < CODE_COLS ? code_col : CODE_COLS - 1) * 5;
    const int cursor_y = CODE_BOTTOM - (CODE_ROWS - 1 - code_row) * CODE_PITCH + (int)code_scroll;
    const int cursor_inset = fx_corner_inset(cursor_y, cursor_y + 5);
    for (int y = 0; y < 6 && cursor_x >= cursor_inset && cursor_x + 3 < FX_W - cursor_inset; y++) {
        for (int x = 0; x < 4; x++) {
            plot(fb, cursor_x + x, cursor_y + y, CODE_LEVELS - 1);
        }
    }
}

/* --- life: Conway's Game of Life, fed by the keys --------------------------- */

/*
 * 70 by 60 cells, joined edge to edge. Each key drops a clump of cells at
 * its own place on the board; the generations tick over slowly when idle
 * and quickly at speed. A cell is born white and ages through yellow and
 * green to blue, and leaves a glow behind when it dies. When the board dies
 * out or settles into a pattern that only repeats, a new clump is dropped
 * in somewhere.
 */

#define LIFE_W (FX_W / 2)
#define LIFE_H (FX_H / 2)
#define LIFE_CELLS (LIFE_W * LIFE_H)

static float life_tick;
static int life_count[2], life_settled; /* cells alive one and two generations ago */

static void life_start(uint16_t *palette) {
    gradient(palette, life_stops, 6);
    life_tick = 0;
    life_count[0] = life_count[1] = life_settled = 0;
}

/* A clump: about half the cells in a 5x5 square. */
static void life_seed(int cx, int cy) {
    uint32_t r = rnd() | rnd() << 16;
    for (int i = 0; i < 25; i++, r >>= 1) {
        if (r & 1) {
            int x = (cx + i % 5 - 2 + LIFE_W) % LIFE_W, y = (cy + i / 5 - 2 + LIFE_H) % LIFE_H;
            canvas[y * LIFE_W + x] = 251;
        }
    }
}

/* The canvas holds three boards: the cells (0 dead, else its colour), the
 * next generation while it is worked out, and the glow. */
static void life_step(void) {
    uint8_t *now = canvas, *next = canvas + LIFE_CELLS, *glow = canvas + 2 * LIFE_CELLS;
    int alive = 0;
    for (int y = 0; y < LIFE_H; y++) {
        const uint8_t *up = &now[(y + LIFE_H - 1) % LIFE_H * LIFE_W], *row = &now[y * LIFE_W],
                      *down = &now[(y + 1) % LIFE_H * LIFE_W];
        for (int x = 0; x < LIFE_W; x++) {
            const int l = x ? x - 1 : LIFE_W - 1, r = x + 1 < LIFE_W ? x + 1 : 0;
            const int around = !!up[l] + !!up[x] + !!up[r] + !!row[l] + !!row[r] + !!down[l] + !!down[x] + !!down[r];
            const int age = row[x];
            int v = 0;
            if (age) {
                if (around == 2 || around == 3) {
                    v = age > LIFE_OLD + 6 ? age - 6 : LIFE_OLD;
                } else {
                    glow[y * LIFE_W + x] = LIFE_TRAIL;
                }
            } else if (around == 3) {
                v = 251;
            }
            next[y * LIFE_W + x] = (uint8_t)v;
            alive += v != 0;
        }
    }
    memcpy(now, next, LIFE_CELLS);

    /* still lifes and blinkers keep the same count from one generation to the
     * next but one */
    life_settled = alive == life_count[1] ? life_settled + 1 : 0;
    life_count[1] = life_count[0];
    life_count[0] = alive;
    if (alive < 25 || life_settled > 14) {
        life_seed((int)(rnd() % LIFE_W), (int)(rnd() % (LIFE_H - 14)));
        life_settled = 0;
    }
}

static void life_frame(uint8_t *fb, const struct fx_input *in) {
    for (int k = 0; k < in->n_keys; k++) {
        const int col = key_col(in->keys[k]), row = key_row(in->keys[k]);
        life_seed((13 + col * 12 + (col >= 5 ? 7 : 0)) / 2, (14 + row * 21) / 2);
    }
    /* 3 generations a second idle, 15 flat out */
    life_tick += in->step * (0.1f + in->energy * 0.4f);
    for (int n = 0; life_tick >= 1 && n < 2; n++) {
        life_tick -= 1;
        life_step();
    }

    const uint8_t *now = canvas;
    uint8_t *glow = canvas + 2 * LIFE_CELLS;
    const int fade = 1 + (int)in->step;
    for (int y = 0; y < LIFE_H; y++) {
        uint8_t *out = &fb[y * 2 * FX_W];
        for (int x = 0; x < LIFE_W; x++) {
            const int i = y * LIFE_W + x;
            const uint8_t c = now[i] ? now[i] : glow[i];
            glow[i] = glow[i] > fade ? glow[i] - fade : 0;
            out[x * 2] = out[x * 2 + 1] = c;
        }
        memcpy(out + FX_W, out, FX_W);
    }
}

/* --- debug: everything the dongle knows, as text ---------------------------- */

/*
 * Not an animation: a page of readings for finding faults with connections,
 * switches and the firmware (src/screen_fx/README.md, "Debug"). Top to bottom: the
 * dongle itself; a table of the three Bluetooth links; the profile in use, USB
 * and the output in use; layer, typing speed and modifiers; then the last
 * few raw events beside a map of the keys (`board`), and the worst key
 * bounce seen.
 */

enum {
    DBG_BG, DBG_DIM, DBG_LABEL, DBG_TEXT, DBG_BRIGHT, DBG_GOOD, DBG_WARN, DBG_BAD,
    DBG_MOD,   /* a key holding a modifier down */
    DBG_LAYER, /* a key holding a layer on */
    DBG_HEAT,  /* ..DBG_HEAT + 15 */
    DBG_BODY = DBG_HEAT + 16, /* a board's PCB, on the Keys screen */
    DBG_EDGE,                 /* and its cover, and the edge round a screen */
};

static uint8_t debug_heat[64]; /* how lately each key was pressed */
static float debug_fade;
static uint8_t knob_heat[FX_MAX_ENCODERS]; /* how lately each encoder was turned */
static int16_t knob_seen[FX_MAX_ENCODERS];  /* its `turned` when last drawn */
static float knob_angle[FX_MAX_ENCODERS];   /* where its mark is to be, in degrees on the screen */
static float knob_shown[FX_MAX_ENCODERS];   /* and where it is, catching up a frame at a time */
static bool knob_known;                     /* knob_seen has been read */

/* The theme's colours: the Keys screen's too. */
static void debug_colors(uint16_t *palette) {
    palette[DBG_BG] = color565(scheme->bg);
    palette[DBG_DIM] = color565(scheme->dim);
    palette[DBG_LABEL] = color565(scheme->label);
    palette[DBG_TEXT] = color565(scheme->text);
    palette[DBG_BRIGHT] = color565(scheme->bright);
    palette[DBG_GOOD] = color565(scheme->good);
    palette[DBG_WARN] = color565(scheme->warn);
    palette[DBG_BAD] = color565(scheme->bad);
    palette[DBG_MOD] = color565(scheme->mod);
    palette[DBG_LAYER] = color565(scheme->layer);
    for (int i = 0; i < 16; i++) {
        palette[DBG_HEAT + i] = color565(mix(scheme->dim, scheme->glow, i * 256 / 15));
    }
    palette[DBG_BODY] = color565(mix(scheme->bg, scheme->dim, 95));
    palette[DBG_EDGE] = color565(mix(scheme->bg, scheme->dim, 35));
}

static void knobs_start(void);

static void debug_start(uint16_t *palette) {
    (void)palette;
    memset(debug_heat, 0, sizeof(debug_heat));
    knobs_start();
}

/* Text with nothing round it. Returns the next x. */
static int put(uint8_t *fb, int x, int y, const char *s, uint8_t color) {
    for (; *s; s++, x += 5) {
        glyph(fb, x, y, *s, color);
    }
    return x;
}

/* The same, ending at `right`. */
/* Text ending at `right`; where it starts. */
static int put_right(uint8_t *fb, int right, int y, const char *s, uint8_t color) {
    const int left = right - 5 * (int)strlen(s);
    put(fb, left, y, s, color);
    return left;
}


/*
 * How a link's signal is coloured, on the Debug and Keys screens. The
 * nRF52840 still hears a packet at about -95 dBm (1M PHY). Across a desk
 * -50 to -80 is usual and loses nothing, so that is green; amber, within
 * 10 dB, is where a hand or a body in the way starts to cost packets (sent
 * again, so later): worth moving the dongle; red, within 5 dB, is where
 * the link drops.
 */
#define SIGNAL_GOOD_DBM -85 /* above it: green */
#define SIGNAL_WARN_DBM -90 /* above it: amber; red at and below */

/* Where a signal stands: the one place the bands are decided, for the
 * number, the Debug chart and the Status strip alike, so they agree. */
enum signal_band { SIGNAL_GOOD, SIGNAL_WEAK, SIGNAL_LOW };
static enum signal_band signal_band(int dbm) {
    return dbm > SIGNAL_GOOD_DBM ? SIGNAL_GOOD : dbm > SIGNAL_WARN_DBM ? SIGNAL_WEAK : SIGNAL_LOW;
}

/* Amber or red for a weak or low signal; `good` for a good one. */
static uint8_t signal_band_color(int dbm, uint8_t good) {
    static const uint8_t colors[] = {[SIGNAL_WEAK] = DBG_WARN, [SIGNAL_LOW] = DBG_BAD};
    const enum signal_band band = signal_band(dbm);
    return band == SIGNAL_GOOD ? good : colors[band];
}

static uint8_t signal_color(const struct fx_link *link) {
    return signal_band_color(link->rssi, DBG_GOOD);
}

/* Signal strength as four bars, 7 wide and 7 high: a bar every 10 dB from -90. */
static void signal_bars(uint8_t *fb, int x, int y, const struct fx_link *link) {
    const int rssi = link->rssi;
    const int lit = !link->up || !link->rssi_known ? 0 : rssi > -60 ? 4 : rssi > -70 ? 3 : rssi > -80 ? 2 : rssi > -90 ? 1 : 0;
    const uint8_t color = signal_color(link);
    for (int bar = 0; bar < 4; bar++) {
        const int high = 1 + bar * 2;
        for (int dy = 0; dy < high; dy++) {
            plot(fb, x + bar * 2, y + 6 - dy, bar < lit ? color : DBG_DIM);
        }
    }
}

/* The table's columns: the left half, the dongle, the right half, each
 * DBG_COL_W across from DBG_COL_X(i), after the rows' labels; a chart in each. */
#define DBG_COL_X(i) (34 + (i) * 35)
#define DBG_COL_W 33
/* and its rows, each chart under its reading */
#define DBG_ROW_DBM 29
#define DBG_ROW_DROPS 43
#define DBG_ROW_LEVEL 51
#define DBG_ROW_V 59
#define DBG_ROW_MW 73
#define DBG_ROW_CHG 81
#define DBG_CHART_W 30
#define DBG_CHART_H 5

/* A knob's mark turns this many times as far as the encoder does: one of the
 * Waterfowl's 18 degree clicks moves it 45, an eighth of the way round. */
#define KNOB_GAIN 2.5f
/* Of the way still to go, how much the mark catches up in a 30th of a
 * second: a click's turn is spread over the next few frames. */
#define KNOB_EASE 0.3f

/*
 * An encoder, as a knob filling the `wide` by `high` cell at (x, y): a disc
 * of `fill` inside a `ring`, with a `mark` on the rim (and, on a knob big
 * enough, a line in to the middle) at `degrees` clockwise from the top.
 */
static void knob(uint8_t *fb, int x, int y, int wide, int high, uint8_t fill, uint8_t ring, uint8_t mark,
                 float degrees) {
    const float r = (wide < high ? wide : high) / 2.0f, cx = x + (wide - 1) / 2.0f, cy = y + (high - 1) / 2.0f;
    const float a = degrees * (TWO_PI / 360);
    const float ux = sinf(a), uy = -cosf(a); /* 0: up */
    for (int py = y; py < y + high; py++) {
        for (int px = x; px < x + wide; px++) {
            const float dx = px - cx, dy = py - cy, d2 = dx * dx + dy * dy;
            if (d2 > r * r) {
                continue;
            }
            const bool rim = d2 > (r - 1) * (r - 1);
            const bool on_mark = dx * ux + dy * uy > 0 && fabsf(dx * uy - dy * ux) < 0.75f && (rim || r >= 4);
            plot(fb, px, py, on_mark ? mark : rim ? ring : fill);
        }
    }
}

/*
 * The board this dongle is built for, key for key (fx_set_keys), its top
 * left at (left, top): keys `wide` by `high` with `gap` between them,
 * `pitch` apart across, and `split` more between the halves. A key is white
 * while held (orange if it is holding a modifier down, violet if a layer)
 * and glows for two seconds after. An encoder's push (fx_set_encoders) is a
 * knob instead: filled the same way while pressed, its ring glowing and its
 * mark bright for two seconds after it is turned, the mark moving round with it.
 */
/* The keys pressed and encoders turned this frame, for `board` and `shape_board`. */
static void knobs_start(void) {
    memset(knob_heat, 0, sizeof(knob_heat));
    memset(knob_angle, 0, sizeof(knob_angle));
    memset(knob_shown, 0, sizeof(knob_shown));
    knob_known = false;
}

/* The encoders turned this frame: their knob_angle, and knob_shown catching up. */
static void knobs_step(const struct fx_input *in) {
    for (int i = 0; i < encoder_count; i++) {
        if (knob_known && in->turned[i] != knob_seen[i]) {
            knob_heat[i] = 15;
            knob_angle[i] += (int16_t)(in->turned[i] - knob_seen[i]) * KNOB_GAIN; /* wraps as `turned` does */
        }
        knob_seen[i] = in->turned[i];
        const float ease = KNOB_EASE * in->step;
        knob_shown[i] += (knob_angle[i] - knob_shown[i]) * (ease > 1 ? 1 : ease);
        if (knob_shown[i] > 360 || knob_shown[i] < -360) { /* keep both small, the same way round */
            const float whole = knob_shown[i] > 0 ? 360 : -360;
            knob_shown[i] -= whole;
            knob_angle[i] -= whole;
        }
    }
    knob_known = true;
}

static void board_heat(const struct fx_input *in) {
    for (int k = 0; k < in->n_keys; k++) {
        if (in->keys[k] < sizeof(debug_heat)) {
            debug_heat[in->keys[k]] = 15;
        }
    }
    knobs_step(in);
}

/* And the glow going, two seconds after. */
static void board_fade(const struct fx_input *in) {
    debug_fade += in->step;
    if (debug_fade >= 4) { /* the glow is gone in two seconds */
        debug_fade = 0;
        for (unsigned key = 0; key < sizeof(debug_heat); key++) {
            debug_heat[key] -= debug_heat[key] > 0;
        }
        for (int i = 0; i < FX_MAX_ENCODERS; i++) {
            knob_heat[i] -= knob_heat[i] > 0;
        }
    }
}

/* A half's keys, knobs and rollers when it isn't connected (half_look),
 * as these screens colour them; 0 (DBG_BG) when they are as usual. */
static uint8_t half_down(const struct fx_input *in, int half) {
    static const uint8_t color[] = {[HALF_UP] = DBG_BG, [HALF_DROPPED] = DBG_BAD, [HALF_ASLEEP] = DBG_LABEL,
                                    [HALF_UPDATING] = DBG_GOOD};
    return color[half_look(in, half)];
}

/* And what to say in place of its signal or level: why it is away, or NULL. */
static const char *away_word(const struct fx_input *in, int half, uint8_t *color) {
    const uint8_t away = half_away(in, half);
    *color = away == FX_AWAY_SLEEP ? DBG_LABEL : DBG_GOOD;
    return away == FX_AWAY_SLEEP ? "SLEEP" : away == FX_AWAY_UPDATE ? "UPDATE" : NULL;
}

/* A key's colour: white held (orange holding a modifier, violet a layer), glowing after. */
static uint8_t key_color(const struct fx_debug *d, int key) {
    const uint64_t bit = 1ull << key;
    return !(d->held & bit)     ? (debug_heat[key] ? DBG_HEAT + debug_heat[key] : DBG_DIM)
           : d->held_layer & bit ? DBG_LAYER
           : d->held_mod & bit   ? DBG_MOD
                                 : DBG_BRIGHT;
}

static void board(uint8_t *fb, const struct fx_input *in, int left, int top, int pitch, int high, int gap,
                  int split) {
    const struct fx_debug *d = in->debug;
    board_heat(in);
    for (int key = 0; key < key_count && key < (int)sizeof(debug_heat); key++) {
        const int col = board_col(key), row = board_row(key) < 4 ? board_row(key) : 4;
        const int kx = left + col * pitch + (col >= board_cols / 2 ? split : 0), ky = top + row * (high + gap);
        const uint64_t bit = 1ull << key;
        const bool held = (d->held & bit) != 0;
        const uint8_t down = half_down(in, col >= board_cols / 2);
        const uint8_t color = down ? down : key_color(d, key);
        const int encoder = key_encoder(key);
        if (down && encoder >= 0) {
            knob(fb, kx, ky, pitch - gap, high, DBG_BG, down, down, knob_shown[encoder]);
            continue;
        }
        if (encoder >= 0) {
            const int heat = knob_heat[encoder] > debug_heat[key] ? knob_heat[encoder] : debug_heat[key];
            knob(fb, kx, ky, pitch - gap, high, held || debug_heat[key] ? color : DBG_BG,
                 held ? color : heat ? DBG_HEAT + heat : DBG_DIM,
                 held ? DBG_BG : knob_heat[encoder] ? DBG_BRIGHT : DBG_LABEL, knob_shown[encoder]);
            continue;
        }
        for (int y = 0; y < high; y++) {
            for (int x = 0; x < pitch - gap; x++) {
                plot(fb, kx + x, ky + y, color);
            }
        }
    }
    board_fade(in);
}

/* A charging half's bolt, at (x, y): shown unless in the off half of its flash. */
static void charging_bolt(uint8_t *fb, int x, int y, const struct fx_status *status, int half) {
    if (status && status->charging[half] && !status->bolt_off[half]) {
        put(fb, x, y, FX_BOLT, DBG_TEXT);
    }
}

/* The colour of a battery level, as the BAT column has it. */
static uint8_t battery_color(int level) {
    return level <= FX_LOW_BATTERY ? DBG_BAD : level <= FX_WARN_BATTERY ? DBG_WARN : DBG_TEXT;
}

/* A half's level to show (0 not known): while it charges, and until its
 * voltage has settled after, the dongle's estimate (`estimate` set), as
 * ZMK's reads high under the charger; otherwise ZMK's. */
static uint8_t half_level(const struct fx_input *in, int half, bool *estimate) {
    *estimate = in->debug && in->debug->estimating[half];
    return *estimate ? in->debug->battery_estimate[half] : in->status ? in->status->battery[half] : 0;
}

/* A little chart at (x, y), DBG_CHART_W across and DBG_CHART_H high, as
 * Keys had them: each reading a column `high` of DBG_CHART_H up from a dim line along the foot
 * (0: not known, nothing), dim topped in `color[i]`, or solid when that is
 * amber or red, so the bad minutes stand out. */
static void chart(uint8_t *fb, int x, int y, const uint8_t *high, const uint8_t *color) {
    for (int i = 0; i < DBG_CHART_W; i++) {
        const int h = high[i] > DBG_CHART_H ? DBG_CHART_H : high[i];
        const bool trouble = color[i] == DBG_WARN || color[i] == DBG_BAD;
        plot(fb, x + i, y + DBG_CHART_H - 1, DBG_DIM);
        for (int up = 0; up < h; up++) {
            plot(fb, x + i, y + DBG_CHART_H - 1 - up, trouble || up == h - 1 ? color[i] : DBG_DIM);
        }
    }
}

/* A link's last DBG_CHART_W minutes of signal (`log`, fx_debug's conn_log,
 * a minute a slot): the average of each, coloured as the number is, -95 dBm a column one up and -40
 * the full height, white, amber or red; down, red at the top; over USB, green at
 * the top; idle, nothing. */
static void signal_chart(uint8_t *fb, int x, int y, const int8_t *log) {
    uint8_t high[DBG_CHART_W], color[DBG_CHART_W];
    for (int i = 0; i < DBG_CHART_W; i++) {
        const int8_t slot = log[FX_CONN_HISTORY - DBG_CHART_W + i];
        if (slot == FX_SIGNAL_DOWN || slot == FX_CONN_USB) {
            high[i] = DBG_CHART_H;
            color[i] = slot == FX_CONN_USB ? DBG_TEXT : DBG_BAD;
        } else if (slot < 0) {
            const int h = 1 + (slot + 95) * (DBG_CHART_H - 1) / 55;
            high[i] = (uint8_t)(h < 1 ? 1 : h > DBG_CHART_H ? DBG_CHART_H : h);
            color[i] = signal_band_color(slot, DBG_TEXT);
        } else {
            high[i] = 0;
            color[i] = DBG_DIM;
        }
    }
    chart(fb, x, y, high, color);
}

/* The last DBG_CHART_W slots of volts (`log`, fx_debug's mv_log), from the
 * lowest of them to the highest, or `span` mV if that is more, so a steady
 * supply stays flat and a battery running down shows. */
static void mv_chart(uint8_t *fb, int x, int y, const uint16_t *log, int span) {
    uint8_t high[DBG_CHART_W], color[DBG_CHART_W];
    int low = 0, top = 0;
    for (int i = 0; i < DBG_CHART_W; i++) {
        const int mv = log[FX_MV_HISTORY - DBG_CHART_W + i];
        low = mv && (low == 0 || mv < low) ? mv : low;
        top = mv > top ? mv : top;
    }
    if (top - low < span) {
        low = (low + top - span) / 2;
        top = low + span;
    }
    for (int i = 0; i < DBG_CHART_W; i++) {
        const int mv = log[FX_MV_HISTORY - DBG_CHART_W + i];
        const int h = mv ? 1 + (mv - low) * (DBG_CHART_H - 1) / (top - low) : 0;
        high[i] = (uint8_t)(mv == 0 ? 0 : h < 1 ? 1 : h > DBG_CHART_H ? DBG_CHART_H : h);
        color[i] = DBG_TEXT;
    }
    chart(fb, x, y, high, color);
}

/* The animations' frame rate (fx_debug's fps_log): 30 fps the full height,
 * green from 24, plain from 15, amber under that and red under 8; nothing
 * where none was showing. */
static void fps_chart(uint8_t *fb, int x, int y, const uint8_t *log) {
    uint8_t high[DBG_CHART_W], color[DBG_CHART_W];
    for (int i = 0; i < DBG_CHART_W; i++) {
        const int fps = log[FX_FPS_HISTORY - DBG_CHART_W + i], h = fps ? 1 + fps * (DBG_CHART_H - 1) / 30 : 0;
        high[i] = (uint8_t)(h > DBG_CHART_H ? DBG_CHART_H : h);
        color[i] = fps >= 24 ? DBG_GOOD : fps >= 15 ? DBG_TEXT : fps >= 8 ? DBG_WARN : DBG_BAD;
    }
    chart(fb, x, y, high, color);
}

/* Text centred in column `col` of the table. */
static void put_col(uint8_t *fb, int col, int y, const char *s, uint8_t color) {
    put(fb, DBG_COL_X(col) + (DBG_COL_W - (5 * (int)strlen(s) - 1)) / 2, y, s, color);
}

/* A link's signal as text and its colour: dBm, `--` when down, or why it
 * couldn't be read (EH no handle for the link, EB no command buffer, E1-E99
 * the radio's or Zephyr's error). */
static uint8_t signal_text(char *buf, size_t size, const struct fx_link *link) {
    if (!link->up) {
        snprintf(buf, size, "--");
        return DBG_BAD;
    }
    if (link->rssi_known) {
        snprintf(buf, size, "%d", link->rssi < -99 ? -99 : link->rssi);
        return signal_color(link);
    }
    if (link->rssi_err == FX_RSSI_ERR_HANDLE) {
        snprintf(buf, size, "EH");
    } else if (link->rssi_err == FX_RSSI_ERR_BUFFER) {
        snprintf(buf, size, "EB");
    } else if (link->rssi_err) {
        snprintf(buf, size, "E%u", link->rssi_err > 99 ? 99 : link->rssi_err);
    } else {
        buf[0] = '\0';
    }
    return DBG_BAD;
}

/* Millivolts as volts to the millivolt, or why not (`why`, else "--"). */
static void mv_text(char *buf, size_t size, unsigned mv, const char *why) {
    if (mv) {
        mv = mv > 9999 ? 9999 : mv;
        snprintf(buf, size, "%u.%03u", mv / 1000, mv % 1000);
    } else {
        snprintf(buf, size, "%s", why && why[0] ? why : "--");
    }
}

/* The output's waves, as over the animations, 7 by 5 from (x, y). */
static void waves(uint8_t *fb, int x, int y, uint8_t color) {
    static const char *const rows[5] = {".ooooo.", "o.....o", "..ooo..", ".o...o.", "...o..."};
    for (int row = 0; row < 5; row++) {
        for (int col = 0; col < 7; col++) {
            if (rows[row][col] == 'o') {
                plot(fb, x + col, y + row, color);
            }
        }
    }
}

static bool profile_flash(const struct fx_input *in, bool *off);

/* The Bluetooth profile in use, from (x, y), PROFILE_MARK_W across: the
 * waves and its number, green when its computer is connected, dim when
 * nothing is paired on it; flashing for a moment when it has just been
 * picked. */
#define PROFILE_MARK_W 13
static void profile_mark(uint8_t *fb, const struct fx_input *in, int x, int y) {
    bool off;
    if (in->status == NULL || (profile_flash(in, &off) && off)) {
        return;
    }
    char buf[4];
    const uint8_t color = in->status->profile_connected ? DBG_GOOD : in->status->host_open ? DBG_LABEL : DBG_TEXT;
    waves(fb, x, y + 1, color);
    snprintf(buf, sizeof(buf), "%u", in->status->profile);
    put(fb, x + 9, y, buf, color);
}

/* A raw event as text: the time since the one before, then what it was. */
static void event_text(char *buf, size_t size, const struct fx_event *e) {
    const char who = e->source == 0 ? 'L' : e->source == 1 ? 'R' : ' ';
    const int n = snprintf(buf, size, "+%04u ", e->gap_ms > 9999 ? 9999 : e->gap_ms);
    if (e->kind == 'P') {
        snprintf(buf + n, size - n, "P%02u%c %c", e->a, e->down ? 'v' : '^', who);
    } else if (e->kind == 'K') {
        snprintf(buf + n, size - n, "K%X:%02X%c %02X", e->a & 0xf, e->b & 0xff, e->down ? 'v' : '^', e->mods);
    } else {
        snprintf(buf + n, size - n, "E%u %+d %c", e->a, (int16_t)e->b, who);
    }
}

static const char *reset_name(uint32_t cause) {
    /* Zephyr's RESET_* bits, the likeliest fault first */
    static const struct {
        uint16_t bit;
        const char *name;
    } names[] = {{1 << 4, "WDOG"}, {1 << 8, "LOCK"}, {1 << 2, "BRWN"}, {1 << 1, "SOFT"},
                 {1 << 0, "PIN"},  {1 << 7, "WAKE"}, {1 << 5, "DBG"},  {1 << 3, "POR"}};
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (cause & names[i].bit) {
            return names[i].name;
        }
    }
    return cause ? "?" : "POR";
}

/* A half's draw: "--" not known; hundredths of a mW (tenths from 10), or
 * while rough (an upper limit) one place fewer, after a space for the < in front. */
static void drain_text(char *buf, size_t size, int hundredths, bool rough) {
    if (hundredths < 0) {
        snprintf(buf, size, "--");
    } else if (rough) {
        const int tenths = (hundredths + 5) / 10;
        if (tenths < 100) {
            snprintf(buf, size, " %d.%d", tenths / 10, tenths % 10);
        } else {
            snprintf(buf, size, " %d", (tenths + 5) / 10);
        }
    } else if (hundredths < 1000) {
        snprintf(buf, size, "%d.%02d", hundredths / 100, hundredths % 100);
    } else {
        snprintf(buf, size, "%d.%d", hundredths / 100, hundredths / 10 % 10);
    }
}

/* A settled draw's colour, by how long a full battery would last at it
 * (at a nominal 3.7 V): green four weeks or more, amber under a week, red
 * under two days. Rough or not known, plain. */
static uint8_t drain_color(int hundredths, bool rough, uint16_t mah) {
    if (hundredths < 0) {
        return DBG_LABEL;
    }
    if (rough || mah == 0) {
        return DBG_TEXT;
    }
    const uint32_t hours = hundredths ? (uint32_t)mah * 370 / (uint32_t)hundredths : UINT32_MAX;
    return hours >= 28 * 24 ? DBG_GOOD : hours >= 7 * 24 ? DBG_TEXT : hours >= 2 * 24 ? DBG_WARN : DBG_BAD;
}

/*
 * Whether each part of the keyboard works, and what went wrong; the typing
 * speed and the batteries' levels are on Typist and Status. Top to bottom:
 * the dongle (build, up time, activity, memory; why it last restarted, the
 * quickest a key has bounced); a table with a column for the left half, the
 * dongle and the right half, as on Status: each link's signal with its last
 * 90 seconds, drops and why the last; each half's battery volts and the
 * dongle's supply with their last 90 minutes, the charging-state reads and
 * the dongle's temperature, the draw; the profile in use and USB, the reports sent
 * over it; the layer and modifiers, the last event, and every key, lit while
 * held.
 */
static void debug_frame(uint8_t *fb, const struct fx_input *in) {
    static const struct fx_debug none;
    const struct fx_debug *d = in->debug ? in->debug : &none;
    char buf[32];

    memset(fb, DBG_BG, PIXELS);

    /* the keyboard: its name, how long the dongle has been up, active, idle
     * or asleep, and the ms this screen takes a frame. The top line is in
     * the corners' curve, so it starts further in and ends as far from the
     * right. A name too long loses words from the front (AURORA CORNE:
     * CORNE), then the uptime its seconds, then the name letters */
    const int top_inset = fx_corner_inset(4, 10);
    snprintf(buf, sizeof(buf), "%u", d->frame_ms);
    const int ms_x = put_right(fb, FX_W - top_inset - 10 - 1, 4, buf, DBG_TEXT);
    put_right(fb, FX_W - top_inset, 4, "ms", DBG_LABEL);
    char uptime[16];
    snprintf(uptime, sizeof(uptime), "%u:%02u:%02u", (unsigned)(d->uptime_s / 3600), (unsigned)(d->uptime_s / 60 % 60),
             (unsigned)(d->uptime_s % 60));
    const char *const activity = d->activity == 0 ? "ACT" : d->activity == 1 ? "IDLE" : "SLEEP";
    char name[12] = "DONGLE";
    if (d->keyboard) {
        const char *from = d->keyboard;
        while (strlen(from) > sizeof(name) - 1 && strchr(from, ' ') != NULL) {
            from = strchr(from, ' ') + 1;
        }
        snprintf(name, sizeof(name), "%s", from);
        for (char *c = name; *c; c++) {
            *c = *c >= 'a' && *c <= 'z' ? *c - 32 : *c;
        }
    }
    int name_room = (ms_x - 4 - top_inset - 5 * (int)(strlen(uptime) + strlen(activity)) - 8) / 5;
    if ((int)strlen(name) > name_room) {
        /* hours and minutes, the seconds' room for the name */
        snprintf(uptime, sizeof(uptime), "%uh%02u", (unsigned)(d->uptime_s / 3600), (unsigned)(d->uptime_s / 60 % 60));
        name_room = (ms_x - 4 - top_inset - 5 * (int)(strlen(uptime) + strlen(activity)) - 8) / 5;
    }
    if ((int)strlen(name) > name_room) {
        name_room = name_room < 0 ? 0 : name_room;
        name[name_room] = '\0';
    }
    int x = put(fb, top_inset, 4, name, DBG_BRIGHT) + (name[0] ? 4 : 0);
    x = put(fb, x, 4, uptime, DBG_TEXT) + 4;
    put(fb, x, 4, activity, d->activity ? DBG_WARN : DBG_GOOD);

    /* why it last restarted, a hang or crash in red with its code (and where);
     * then the quickest a key has come back down after going up: a switch
     * that bounces shows here as a few ms, red under 30 */
    const int y2 = 12;
    const bool crash_pc = d->crash == FX_CRASH_FAULT && d->crash_pc;
    x = put(fb, 6, y2, crash_pc ? "" : "RESET", DBG_LABEL) + (crash_pc ? 0 : 3);
    if (d->crash == FX_CRASH_HANG) {
        x = put(fb, x, y2, "HANG", DBG_BAD) + 3;
        snprintf(buf, sizeof(buf), "%u", (unsigned)d->crash_code);
        x = put(fb, x, y2, buf, DBG_LABEL) + 3;
    } else if (d->crash == FX_CRASH_FAULT) {
        x = put(fb, x, y2, "CRASH", DBG_BAD) + 3;
        snprintf(buf, sizeof(buf), "%02X", (unsigned)d->crash_code);
        x = put(fb, x, y2, buf, DBG_LABEL) + 3;
        if (crash_pc) {
            /* in flash, 5 hex digits; anywhere else (RAM) won't fit */
            if (d->crash_pc < 0x100000) {
                snprintf(buf, sizeof(buf), "%05X", (unsigned)d->crash_pc);
            } else {
                strcpy(buf, "RAM");
            }
            x = put(fb, x, y2, buf, DBG_TEXT) + 3;
        }
    } else {
        const bool fault = (d->reset_cause & (1 << 4 | 1 << 8 | 1 << 2)) != 0;
        x = put(fb, x, y2, reset_name(d->reset_cause), fault ? DBG_BAD : DBG_TEXT) + 3;
        snprintf(buf, sizeof(buf), "%02X", (unsigned)(d->reset_cause & 0xff)); /* all the reasons, in hex */
        x = put(fb, x, y2, buf, DBG_LABEL) + 3;
    }
    /* the animations' frame rate: the last 20 s's, and its last 10 minutes
     * (if the restart's reason leaves room) */
    int fps = 0;
    for (int i = 0; i < FX_FPS_HISTORY; i++) {
        fps = d->fps_log[i] ? d->fps_log[i] : fps;
    }
    if (fps) {
        snprintf(buf, sizeof(buf), "%u", fps > 99 ? 99 : fps);
    } else {
        strcpy(buf, "--");
    }
    const int units_x = put_right(fb, FX_W - 6, y2, "fps", DBG_LABEL);
    const int fps_x = put_right(fb, units_x - 1, y2, buf, !fps ? DBG_LABEL : fps >= 24 ? DBG_GOOD : fps >= 15 ? DBG_TEXT : DBG_WARN);
    if (fps_x - 3 - DBG_CHART_W >= x) {
        fps_chart(fb, fps_x - 3 - DBG_CHART_W, y2 + 1, d->fps_log);
    }

    /* the table: a column each for the left half, the dongle and the right
     * half, as on Status; a row for each reading, its unit or what it is in
     * front, the charts under their readings a minute a dot. First the links
     * (the dongle's to the computer): signal, drops and why the last */
    const bool usb_out = in->status && in->status->usb;
    const struct fx_link *links[3] = {&d->half[0], &d->host, &d->half[1]};
    const int8_t *logs[3] = {d->conn_log[0], d->conn_log[2], d->conn_log[1]};
    /* each column under the build it runs: L, D (the dongle) or R and its
     * CI run number, DEV built elsewhere; a half's -- not known (not read
     * yet, or firmware from before it), amber when it isn't the dongle's */
    const int dongle_build = d->firmware && d->firmware[0] == 'B' ? atoi(d->firmware + 1) : -1;
    char dongle_title[8];
    if (dongle_build >= 0) {
        snprintf(dongle_title, sizeof(dongle_title), "D%u", (unsigned)(dongle_build > 99999 ? 99999 : dongle_build));
    } else {
        strcpy(dongle_title, "DDEV");
    }
    char half_titles[2][8];
    bool other_build[2];
    for (int half = 0; half < 2; half++) {
        const int32_t b = d->half_build[half];
        const char side = half ? 'R' : 'L';
        if (b > 0) {
            snprintf(half_titles[half], sizeof(half_titles[half]), "%c%u", side, (unsigned)(b > 99999 ? 99999 : b));
        } else {
            snprintf(half_titles[half], sizeof(half_titles[half]), "%c%s", side, b == 0 ? "DEV" : "--");
        }
        other_build[half] = b >= 0 && dongle_build >= 0 && b != dongle_build;
    }
    const char *titles[3] = {half_titles[0], dongle_title, half_titles[1]};
    const int title_y = 21;
    for (int col = 0; col < 3; col++) {
        /* the halves' out to their sides, the dongle's between them */
        const int wide = 5 * (int)strlen(titles[col]) - 1;
        const int left = col == 0 ? DBG_COL_X(0) : col == 2 ? DBG_COL_X(2) + DBG_COL_W - wide
                                                            : DBG_COL_X(1) + (DBG_COL_W - wide) / 2;
        const uint8_t down = col == 1 ? (links[col]->up || usb_out ? DBG_BG : DBG_BAD) : half_down(in, col == 2);
        const uint8_t color = col != 1 && other_build[col / 2] ? DBG_WARN : DBG_BRIGHT;
        put(fb, left, title_y, titles[col], down ? down : color);
    }
    static const char *const labels[] = {"dBm", "DROPS", "%", "V", "mW", "CHG"};
    static const int label_y[] = {DBG_ROW_DBM, DBG_ROW_DROPS, DBG_ROW_LEVEL, DBG_ROW_V, DBG_ROW_MW, DBG_ROW_CHG};
    for (unsigned i = 0; i < sizeof(labels) / sizeof(labels[0]); i++) {
        put(fb, 5, label_y[i], labels[i], DBG_LABEL);
    }
    for (int col = 0; col < 3; col++) {
        const struct fx_link *link = links[col];
        if (col == 1 && usb_out) {
            put_col(fb, col, DBG_ROW_DBM, "USB", DBG_LABEL); /* no radio to the computer */
        } else {
            uint8_t color;
            const char *word = col == 1 ? NULL : away_word(in, col == 2, &color);
            if (word) {
                snprintf(buf, sizeof(buf), "%s", word);
            } else {
                color = signal_text(buf, sizeof(buf), link);
            }
            put_col(fb, col, DBG_ROW_DBM, buf, color);
        }
        signal_chart(fb, DBG_COL_X(col) + 1, DBG_ROW_DBM + 8, logs[col]);
        /* the drops, and why the last: 08 went silent, 13 the other end
         * closed it, 16 the dongle did, 3E never got going */
        snprintf(buf, sizeof(buf), "%d", link->drops > 99 ? 99 : link->drops);
        if (link->reason) {
            const int n = (int)strlen(buf);
            snprintf(buf + n, sizeof(buf) - n, " %02X", link->reason);
            const int left = DBG_COL_X(col) + (DBG_COL_W - (5 * (int)strlen(buf) - 1)) / 2;
            buf[n] = '\0';
            put(fb, left, DBG_ROW_DROPS, buf, link->drops ? DBG_WARN : DBG_LABEL);
            snprintf(buf, sizeof(buf), "%02X", link->reason);
            put(fb, left + 5 * (n + 1), DBG_ROW_DROPS, buf, DBG_LABEL);
        } else {
            put_col(fb, col, DBG_ROW_DROPS, buf, link->drops ? DBG_WARN : DBG_LABEL);
        }
    }

    /* then the batteries: each half's level, its volts (the dongle's 3.3 V
     * supply in its column) to the millivolt and their last 30 minutes, the
     * halves' average draw and charging-state subscription (in the dongle's
     * column, its temperature) */
    const uint16_t mv[3] = {d->half_mv[0], d->dongle_mv, d->half_mv[1]};
    const uint16_t *mv_logs[3] = {d->mv_log[0], d->mv_log[2], d->mv_log[1]};
    for (int col = 0; col < 3; col++) {
        const int half = col / 2; /* the left's or the right's, for cols 0 and 2 */
        const bool charging = col != 1 && in->status && in->status->charging[half];
        mv_text(buf, sizeof(buf), mv[col], col == 1 ? d->dongle_mv_why : NULL);
        put_col(fb, col, DBG_ROW_V, buf, mv[col] && !charging ? DBG_TEXT : col == 1 && d->dongle_mv_why[0] ? DBG_WARN : DBG_LABEL);
        mv_chart(fb, DBG_COL_X(col) + 1, DBG_ROW_V + 8, mv_logs[col], 60);
        if (col != 1) {
            /* the level (the dongle's estimate while charging, as
             * ZMK's reads high), a bolt after it while on USB power */
            bool estimate;
            const uint8_t level = half_level(in, half, &estimate);
            if (level) {
                snprintf(buf, sizeof(buf), "%u", level);
            } else {
                strcpy(buf, "--");
            }
            const int left = DBG_COL_X(col) + (DBG_COL_W - (5 * (int)strlen(buf) - 1)) / 2;
            put(fb, left, DBG_ROW_LEVEL, buf, level ? battery_color(level) : DBG_LABEL);
            charging_bolt(fb, left + 5 * (int)strlen(buf), DBG_ROW_LEVEL, in->status, half);
        }
        if (col == 1) {
            if (d->dongle_temp_known) {
                const int c = d->dongle_temp_c < -9 ? -9 : d->dongle_temp_c > 99 ? 99 : d->dongle_temp_c;
                snprintf(buf, sizeof(buf), "%dC", c);
                put_col(fb, col, DBG_ROW_CHG, buf, c >= 60 ? DBG_WARN : DBG_TEXT);
            } else {
                snprintf(buf, sizeof(buf), "%sC", d->dongle_temp_why[0] ? d->dongle_temp_why : "--");
                put_col(fb, col, DBG_ROW_CHG, buf, d->dongle_temp_why[0] ? DBG_WARN : DBG_LABEL);
            }
            continue;
        }
        /* the charging state: where the dongle has got with it (see
         * dongle_half_info_progress): OK green, WT/Q/R/S on the way in amber,
         * NF (firmware without it) dim, E and its error or TO in red; a
         * bolt after it while on USB power */
        const char *reads = d->half_reads[half];
        const bool bad = reads[0] == 'E' || reads[0] == 'T' || d->half_crystal[half];
        if (d->half_crystal[half]) {
            /* the half's crystal held on for good (src/crystal.c), ~0.25 mA:
             * it said so through this same characteristic */
            strcpy(buf, "XT");
        } else if (reads[0] == 'E' && d->half_err[half]) {
            snprintf(buf, sizeof(buf), "E%02X", d->half_err[half]);
        } else {
            snprintf(buf, sizeof(buf), "%s", reads[0] ? reads : "--");
        }
        put_col(fb, col, DBG_ROW_CHG, buf,
                bad ? DBG_BAD : reads[0] == 'O' ? DBG_GOOD : reads[0] == 'N' || !reads[0] ? DBG_LABEL : DBG_WARN);
        const int hundredths = d->drain_hundredths_mw[half];
        const bool rough = hundredths >= 0 && d->drain_rough[half];
        drain_text(buf, sizeof(buf), hundredths, rough);
        put_col(fb, col, DBG_ROW_MW, buf, drain_color(hundredths, rough, d->battery_mah));
        if (rough) {
            put(fb, DBG_COL_X(col) + (DBG_COL_W - (5 * (int)strlen(buf) - 1)) / 2, DBG_ROW_MW, "<", DBG_WARN);
        }
    }

    /* the output: the Bluetooth profile in use and USB's state */
    const int out_y = 89;
    profile_mark(fb, in, 6, out_y);
    x = put(fb, 48, out_y, "USB", DBG_LABEL) + 3;
    put(fb, x, out_y, d->usb == 2 ? "HID" : d->usb == 1 ? "PWR" : "--",
        d->usb == 2 ? (usb_out && in->status->host_connected ? DBG_GOOD : DBG_TEXT) : DBG_TEXT);

    /* where the key map goes, bottom right */
    const int board_pitch = board_cols > 10 ? 4 : 5;
    const int board_left = FX_W - 1 - fx_corner_inset(out_y, out_y + 20) - board_cols * board_pitch;

    /* LVGL's memory used; then, only if there are any, the USB reports the
     * computer didn't take (UE, as on Status); then the quickest a key has
     * come back down (a switch that bounces shows here as a few ms, amber
     * under 30), if there is room before the key map, in turn with the
     * stacks (below) */
    x = 6;
    if (d->heap_known) {
        x = put(fb, x, out_y + 8, "MEM", DBG_LABEL) + 3;
        snprintf(buf, sizeof(buf), "%u%%", d->heap_used);
        x = put(fb, x, out_y + 8, buf, d->heap_used > 90 ? DBG_BAD : DBG_TEXT) + 3;
    }
    if (d->usb_errors) {
        snprintf(buf, sizeof(buf), "UE%u", d->usb_errors > 99 ? 99 : d->usb_errors);
        x = put(fb, x, out_y + 8, buf, DBG_WARN) + 3;
    }
    /* in turn with that, 2 s each: how much of each of the dongle's own
     * threads' stacks has been used at the most */
    static const char *const stack_name[FX_STACKS] = {"DSP", "SND", "WIR", "RDG", "MV", "TMP"};
    const int turn = (int)(d->uptime_s / 2 % (FX_STACKS + 1));
    if (turn < FX_STACKS && d->stack_used[turn]) {
        const uint8_t used = d->stack_used[turn];
        snprintf(buf, sizeof(buf), "%u%%", used);
        if (x + 5 * (int)strlen(stack_name[turn]) + 3 + 5 * (int)strlen(buf) <= board_left - 2) {
            x = put(fb, x, out_y + 8, stack_name[turn], DBG_LABEL) + 3;
            put(fb, x, out_y + 8, buf, used >= 90 ? DBG_BAD : used >= 75 ? DBG_WARN : DBG_TEXT);
        }
    } else if (d->bounce_ms) {
        snprintf(buf, sizeof(buf), "%ums", d->bounce_ms);
    } else {
        strcpy(buf, "--");
    }
    if (!(turn < FX_STACKS && d->stack_used[turn]) && x + 18 + 5 * (int)strlen(buf) <= board_left - 2) {
        x = put(fb, x, out_y + 8, "BNC", DBG_LABEL) + 3;
        put(fb, x, out_y + 8, buf, d->bounce_ms && d->bounce_ms < 30 ? DBG_WARN : d->bounce_ms ? DBG_TEXT : DBG_LABEL); /* a hint, not proof: see the README */
    }

    /* the layer (number and name), the modifiers lit while held; in the
     * bottom corner's curve, so in from the side */
    const int layer_y = out_y + 16;
    snprintf(buf, sizeof(buf), "L%u", d->layer);
    x = put(fb, fx_corner_inset(layer_y, layer_y + 6) + 1, layer_y, buf, DBG_BRIGHT) + 3;
    if (d->layer_name) {
        snprintf(buf, sizeof(buf), "%.5s", d->layer_name);
        for (char *c = buf; *c; c++) {
            *c = *c >= 'a' && *c <= 'z' ? *c - 32 : *c; /* the small letters are for typed text */
        }
        put(fb, x, layer_y, buf, DBG_TEXT);
    }
    static const char mod_glyph[4] = {FX_GLYPH_CTRL, FX_GLYPH_ALT, FX_GLYPH_SHIFT, FX_GLYPH_GUI};
    static const uint8_t mod_bit[4] = {0x11, 0x44, 0x22, 0x88}; /* HID bits, left and right */
    const int mods_x = 52;
    for (int i = 0; i < 4; i++) {
        const bool on = (d->mods & mod_bit[i]) != 0;
        const int gx = mods_x + i * 7;
        if (on) {
            for (int dy = -1; dy <= 7; dy++) {
                line(fb, gx - 1, layer_y + dy, gx + 5, layer_y + dy, DBG_TEXT);
            }
        }
        const char g[2] = {mod_glyph[i], '\0'};
        put(fb, gx, layer_y, g, on ? DBG_BG : DBG_LABEL);
    }

    /* the last raw event: the ms since the one before, then what it was */
    const int event_y = layer_y + 8;
    if (d->n_log) {
        event_text(buf, sizeof(buf), &d->log[d->n_log - 1]);
        put(fb, fx_corner_inset(event_y, event_y + 6) + 1, event_y, buf, DBG_BRIGHT);
    }

    /* every key, lit while held: one that doesn't light isn't reaching the dongle */
    board(fb, in, board_left, out_y + 1, board_pitch, 4, 1, 1);
}


static void fill(uint8_t *fb, int x, int y, int wide, int high, uint8_t color);

/* --- a board as it is: each key where it is on it, from boards.h ------------- */

/* How a board's quarter millimetres land on the screen. */
struct view {
    float scale;           /* pixels a quarter millimetre */
    float left_x, right_x; /* where each half's inner edge (x 0) is */
    float top;             /* where y 0 is */
};

/* Fill a polygon of `n` points (x, y, x, y.. in pixels), by pixel middles. */
static void fill_poly(uint8_t *fb, const float *pts, int n, uint8_t color) {
    float top = FX_H, bottom = 0;
    for (int i = 0; i < n; i++) {
        top = pts[2 * i + 1] < top ? pts[2 * i + 1] : top;
        bottom = pts[2 * i + 1] > bottom ? pts[2 * i + 1] : bottom;
    }
    for (int y = top < 0 ? 0 : (int)top; y < FX_H && y <= (int)bottom; y++) {
        const float yc = y + 0.5f;
        float xs[16];
        int m = 0;
        for (int i = 0; i < n && m < 16; i++) {
            const float *a = pts + 2 * i, *b = pts + 2 * ((i + 1) % n);
            if ((a[1] <= yc) != (b[1] <= yc)) {
                const float x = a[0] + (yc - a[1]) * (b[0] - a[0]) / (b[1] - a[1]);
                int j = m++;
                for (; j > 0 && xs[j - 1] > x; j--) {
                    xs[j] = xs[j - 1];
                }
                xs[j] = x;
            }
        }
        for (int k = 0; k + 1 < m; k += 2) {
            for (int x = (int)ceilf(xs[k] - 0.5f); x <= (int)floorf(xs[k + 1] - 0.5f); x++) {
                plot(fb, x, y, color);
            }
        }
    }
}

/* A part's corners in pixels, `inset` in from each side. */
static void part_quad(const struct view *v, const struct fx_part *p, bool right, float inset, float out[8]) {
    const float cx = right ? v->right_x - p->x * v->scale : v->left_x + p->x * v->scale, cy = v->top + p->y * v->scale;
    const float a = (right ? -p->rot : p->rot) * (TWO_PI / 360), c = cosf(a), s = sinf(a);
    const float hw = p->w * v->scale / 2 - inset, hh = p->h * v->scale / 2 - inset;
    static const int8_t corner[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    for (int i = 0; i < 4; i++) {
        const float u = corner[i][0] * hw, w = corner[i][1] * hh;
        out[2 * i] = cx + u * c - w * s;
        out[2 * i + 1] = cy + u * s + w * c;
    }
}

/* A half's outline (the left's points, mirrored for the right) in pixels. */
static int outline_px(const struct view *v, const int16_t *pts, int n, bool right, float *out) {
    for (int i = 0; i < n; i++) {
        out[2 * i] = right ? v->right_x - pts[2 * i] * v->scale : v->left_x + pts[2 * i] * v->scale;
        out[2 * i + 1] = v->top + pts[2 * i + 1] * v->scale;
    }
    return n;
}

/* Fit the board into (x, y, wide, high) with `gap` pixels between the halves:
 * only its keys, or (`whole`) its outline and all. */
static struct view shape_view(int x, int y, int wide, int high, int gap, bool whole) {
    float lo_x = 0, hi_x = -10000, lo_y = 10000, hi_y = -10000;
    struct view unit = {1, 0, 0, 0};
    for (int i = 0; i < shape->n_keys; i++) {
        float q[8];
        part_quad(&unit, &shape->keys[i], false, 0, q);
        for (int c = 0; c < 4; c++) {
            lo_x = q[2 * c] < lo_x ? q[2 * c] : lo_x;
            hi_x = q[2 * c] > hi_x ? q[2 * c] : hi_x;
            lo_y = q[2 * c + 1] < lo_y ? q[2 * c + 1] : lo_y;
            hi_y = q[2 * c + 1] > hi_y ? q[2 * c + 1] : hi_y;
        }
    }
    for (int i = 0; whole && i < shape->n_outline; i++) {
        const float px = shape->outline[2 * i], py = shape->outline[2 * i + 1];
        lo_x = px < lo_x ? px : lo_x;
        hi_x = px > hi_x ? px : hi_x;
        lo_y = py < lo_y ? py : lo_y;
        hi_y = py > hi_y ? py : hi_y;
    }
    const float across = (wide - gap) / (2 * (hi_x - lo_x)), down = high / (hi_y - lo_y);
    struct view v = {across < down ? across : down, 0, 0, 0};
    v.left_x = x + wide / 2.0f - gap / 2.0f - hi_x * v.scale;
    v.right_x = x + wide / 2.0f + gap / 2.0f + hi_x * v.scale;
    v.top = y + (high - (hi_y - lo_y) * v.scale) / 2 - lo_y * v.scale;
    /* the halves mirror each other about a whole pixel's edge, so the right
     * half is the left pixel for pixel */
    const float axis = roundf(v.left_x + v.right_x);
    v.left_x = roundf(v.left_x);
    v.right_x = axis - v.left_x;
    return v;
}

/* Where the keys square to the screen go: on a grid, the same pixels apart
 * across and down, each column's keys where the board has its column. The
 * board's pitch is the average spacing of its columns and of its rows. */
struct grid {
    float col_q, row_q; /* the pitch, quarter mm */
    float inner_q;      /* the innermost column's x */
    float cap_q;        /* a 1u key's size */
};

static bool grid_key(const struct fx_part *p) {
    return (p->kind & FX_PART_KIND) == FX_PART_KEY && p->rot == 0 && !(p->kind & FX_PART_RIGHT);
}

static struct grid shape_grid(void) {
    struct grid g = {0, 0, -10000, 10000};
    float outer = 10000;
    for (int i = 0; i < shape->n_keys; i++) {
        const struct fx_part *p = &shape->keys[i];
        if (!grid_key(p)) {
            continue;
        }
        g.inner_q = p->x > g.inner_q ? p->x : g.inner_q;
        g.cap_q = p->w < g.cap_q ? p->w : g.cap_q;
        outer = p->x < outer ? p->x : outer;
    }
    /* how many columns */
    float seen[16];
    int n_seen = 0;
    for (int i = 0; i < shape->n_keys; i++) {
        const struct fx_part *p = &shape->keys[i];
        bool done = false;
        for (int k = 0; k < n_seen; k++) {
            done |= fabsf(seen[k] - p->x) < 8;
        }
        if (!grid_key(p) || done || n_seen == 16) {
            continue;
        }
        seen[n_seen++] = p->x;
    }
    g.col_q = n_seen > 1 ? (g.inner_q - outer) / (n_seen - 1) : 76;
    /* and the rows: the average spacing of keys one above another */
    float count = 0;
    for (int i = 0; i < shape->n_keys; i++) {
        const struct fx_part *p = &shape->keys[i];
        for (int j = 0; grid_key(p) && j < shape->n_keys; j++) {
            const struct fx_part *q = &shape->keys[j];
            const float dy = q->y - p->y;
            if (grid_key(q) && fabsf(q->x - p->x) < 8 && dy > 8 && dy < 1.5f * p->h + 16) {
                g.row_q += dy;
                count++;
            }
        }
    }
    g.row_q = count ? g.row_q / count : g.col_q;
    return g;
}

/* A part square to the screen as whole pixels (x, y, wide, high), worked
 * out on the left half and mirrored for the right: a key on the grid, `g`,
 * anything else where it is. */
static void part_rect(const struct view *v, const struct grid *g, const struct fx_part *p, int *x, int *y, int *wide,
                      int *high) {
    const bool right = p->kind & FX_PART_RIGHT;
    if ((p->kind & FX_PART_KIND) == FX_PART_KEY && g) {
        const int col_px = (int)lroundf(g->col_q * v->scale), row_px = (int)lroundf(g->row_q * v->scale);
        const int col = (int)lroundf((g->inner_q - p->x) / g->col_q);
        /* the column's top key, and how many rows down this one is */
        float top_q = p->y;
        for (int j = 0; j < shape->n_keys; j++) {
            const struct fx_part *q = &shape->keys[j];
            if (grid_key(q) && fabsf(q->x - p->x) < 8) {
                top_q = q->y < top_q ? q->y : top_q;
            }
        }
        const int row = (int)lroundf((p->y - top_q) / g->row_q);
        /* a 1u key the pitch less a pixel, so the gaps are one pixel across and down */
        *wide = (int)lroundf((p->w + g->col_q - g->cap_q) / g->col_q * col_px) - 1;
        *high = (int)lroundf((p->h + g->row_q - g->cap_q) / g->row_q * row_px) - 1;
        const int cx = (int)lroundf(v->left_x + g->inner_q * v->scale) - col * col_px;
        const int cy = (int)lroundf(v->top + top_q * v->scale) + row * row_px;
        *x = cx - *wide / 2;
        *y = cy - *high / 2;
    } else {
        *wide = (int)lroundf(p->w * v->scale) - 1;
        *high = (int)lroundf(p->h * v->scale) - 1;
        if ((p->kind & FX_PART_KIND) == FX_PART_ROLLER && *wide < 6) {
            *wide = 6; /* room for two ribs rolling, so the way it turns shows */
        }
        *x = (int)lroundf(v->left_x + p->x * v->scale - *wide / 2.0f);
        *y = (int)lroundf(v->top + p->y * v->scale - *high / 2.0f);
    }
    if (right) {
        *x = (int)lroundf(v->left_x + v->right_x) - *x - *wide;
    }
}

/* The board drawn as it is through `v`: keys coloured as `board` has them,
 * encoders as knobs (a roller's ribs move with it); with `whole`, its PCB,
 * the cover over its controller, its screen and controller too. */
static void shape_board(uint8_t *fb, const struct fx_input *in, const struct view *v, bool whole) {
    const struct fx_debug *d = in->debug;
    float pts[2 * 48];
    board_heat(in);
    for (int right = 0; whole && right < 2; right++) {
        fill_poly(fb, pts, outline_px(v, shape->outline, shape->n_outline < 48 ? shape->n_outline : 48, right, pts),
                  DBG_BODY);
        if (shape->cover) {
            fill_poly(fb, pts, outline_px(v, shape->cover, shape->n_cover < 48 ? shape->n_cover : 48, right, pts),
                      DBG_EDGE);
        }
    }
    for (int i = 0; whole && i < shape->n_extras; i++) {
        const struct fx_part *p = &shape->extras[i];
        for (int right = 0; right < ((p->kind & FX_PART_BOTH) ? 2 : 1); right++) {
            part_quad(v, p, right, 0, pts);
            fill_poly(fb, pts, 4, (p->kind & FX_PART_KIND) == FX_PART_SCREEN ? DBG_BG : DBG_EDGE);
            if ((p->kind & FX_PART_KIND) == FX_PART_SCREEN) {
                part_quad(v, p, right, 1.2f, pts);
                fill_poly(fb, pts, 4, DBG_LABEL);
            }
        }
    }
    const struct grid g = shape_grid();
    for (int key = 0; key < shape->n_keys && key < (int)sizeof(debug_heat); key++) {
        const struct fx_part *p = &shape->keys[key];
        const bool right = p->kind & FX_PART_RIGHT;
        const uint8_t down = half_down(in, right);
        const uint8_t color = down ? down : key_color(d, key);
        const bool held = (d->held >> key) & 1;
        const int encoder = key_encoder(key);
        const int kind = p->kind & FX_PART_KIND;
        int x, y, wide, high;
        part_rect(v, kind == FX_PART_KEY ? &g : NULL, p, &x, &y, &wide, &high);
        if (kind == FX_PART_DIAL && down) {
            knob(fb, x, y, wide, wide, DBG_BG, down, down, encoder >= 0 ? knob_shown[encoder] : 0);
            continue;
        }
        if (kind == FX_PART_DIAL) {
            const int heat = encoder >= 0 && knob_heat[encoder] > debug_heat[key] ? knob_heat[encoder] : debug_heat[key];
            knob(fb, x, y, wide, wide,
                 held || debug_heat[key] ? color : DBG_BG, held ? color : heat ? DBG_HEAT + heat : DBG_DIM,
                 held ? DBG_BG : encoder >= 0 && knob_heat[encoder] ? DBG_BRIGHT : DBG_LABEL,
                 encoder >= 0 ? knob_shown[encoder] : 0);
            continue;
        }
        if (p->rot == 0) {
            /* square to the screen: whole pixels on the grid, so every key is
             * the same size and the same distance from the next */
            fill(fb, x, y, wide, high, color);
        } else {
            part_quad(v, p, right, 0.5f, pts);
            fill_poly(fb, pts, 4, color);
        }
        if (kind == FX_PART_ROLLER) {
            /* ribs down it, rolling sideways as it turns, as it does under a thumb */
            const float turned = encoder >= 0 ? knob_shown[encoder] : 0;
            /* a rib every 3 pixels, stepping one along for each 10 degrees
             * the mark turns: three steps to come round, so the way it rolls shows */
            const int step = (int)floorf(turned / 10); /* the same way on both halves, as on the board */
            const int phase = (step % 3 + 3) % 3;
            for (int rib = phase; rib < wide; rib += 3) {
                line(fb, x + rib, y + 1, x + rib, y + high - 2,
                     encoder >= 0 && knob_heat[encoder] ? DBG_BRIGHT : DBG_BG);
            }
        }
    }
    board_fade(in);
}

/* --- typist: the typing speed, and the board as it is -------------------------- */

/*
 * The board drawn as it is (boards.h, as the README's pictures): its PCB,
 * the cover over its controller, its screen, and each key where it is,
 * coloured as `board` has them; encoders as knobs, a roller's ribs rolling
 * as it turns. Over it the typing speed as lights and big; along the foot
 * each half's battery and signal, and the output.
 *
 * It takes the whole screen, so the status text isn't drawn over it.
 */

#define SIGNAL_W 40 /* Status's link blocks */
#define KEYS_SPLIT 6 /* pixels between the halves */
#define TYPIST_LIGHTS 15
#define TYPIST_LIGHT_WPM 8 /* each light: the 15th is lit at 120 */
#define TYPIST_LIGHTS_Y 3
#define TYPIST_WPM_Y 12
#define TYPIST_BOARD_TOP 37
#define TYPIST_FOOT_Y 102

static float keys_time; /* 30ths of a second */

static void keys_start(uint16_t *palette) {
    debug_start(palette);
    keys_time = 0;
}

static int keys_block_x(int place) {
    return (FX_W - SIGNAL_W) / 2 + (place - 1) * (SIGNAL_W + 2);
}

static void put_big(uint8_t *fb, int x, int y, const char *s, uint8_t color, int scale);

/* A change of Bluetooth profile, for the screens that show the output as
 * text: for PROFILE_SHOWN 30ths of a second after it, the new profile
 * flashes in the output's place, even over USB. Timed in fx_frame. */
#define PROFILE_SHOWN 90
#define PROFILE_FLASH 15 /* on two thirds of this, off the rest */
static int profile_seen = -1;
static float profile_since = PROFILE_SHOWN;

static void profile_track(const struct fx_input *in) {
    if (in->status == NULL) {
        return;
    }
    if (profile_seen >= 0 && in->status->profile != profile_seen) {
        profile_since = 0;
    } else if (profile_since < PROFILE_SHOWN) {
        profile_since += in->step;
    }
    profile_seen = in->status->profile;
}

/* Whether the profile has just been picked, and so flashes where the
 * output is shown (even over USB); `off` in the off part of the flash. */
static bool profile_flash(const struct fx_input *in, bool *off) {
    if (in->status == NULL || profile_since >= PROFILE_SHOWN) {
        return false;
    }
    *off = (int)profile_since % PROFILE_FLASH >= PROFILE_FLASH * 2 / 3;
    return true;
}

/* Along the foot: each half's level, big, in its corner (a bolt over its %
 * while on USB power) with its signal's bars beside it, the output small
 * between them. */
static void typist_foot(uint8_t *fb, const struct fx_input *in) {
    const struct fx_debug *d = in->debug;
    const int y = TYPIST_FOOT_Y, inset = fx_corner_inset(y, y + 13) + 1;
    char buf[8];
    for (int half = 0; half < 2; half++) {
        /* a half away says why in its corner, in place of its level */
        uint8_t away;
        const char *word = away_word(in, half, &away);
        if (word) {
            const int wide = 5 * (int)strlen(word) - 1;
            put(fb, half ? FX_W - inset - wide : inset, y + 7, word, away);
            continue;
        }
        bool estimate;
        const uint8_t level = half_level(in, half, &estimate);
        const uint8_t color = level ? battery_color(level) : DBG_LABEL;
        if (level) {
            snprintf(buf, sizeof(buf), "%u", level);
        } else {
            strcpy(buf, "--");
        }
        const int wide = 10 * (int)strlen(buf) - 2 + (level ? 6 : 0);
        const int x = half ? FX_W - inset - wide : inset;
        if ((in->status && in->status->charging[half]) ||
            !fx_battery_flash_off(level, (uint32_t)(keys_time * 1000 / 30))) {
            put_big(fb, x, y, buf, color, 2);
            if (level) {
                put(fb, x + wide - 4, y + 7, "%", color);
            }
        }
        /* over the %: a bolt while on USB power (flashing until 100) */
        charging_bolt(fb, level ? x + wide - 4 : x + wide + 2, y, in->status, half);
        signal_bars(fb, half ? x - 4 - 7 : x + wide + 4, y + 7, &d->half[half]);
    }
    bool off;
    if (in->status && in->status->usb && !profile_flash(in, &off)) {
        put(fb, (FX_W - 14) / 2, y + 7, "USB", d->usb_asleep ? DBG_WARN : in->status->host_connected ? DBG_GOOD : DBG_BAD);
    } else {
        profile_mark(fb, in, (FX_W - PROFILE_MARK_W) / 2, y + 7);
    }
}

static void keys_frame(uint8_t *fb, const struct fx_input *in) {
    memset(fb, DBG_BG, PIXELS);
    if (in->debug == NULL) {
        return;
    }
    const struct fx_debug *d = in->debug;
    keys_time += in->step;
    /* the speed: as lights along the top, green then red then violet, a
     * light for each TYPIST_LIGHT_WPM, and big under them */
    const int lights_x = (FX_W - (TYPIST_LIGHTS * 8 - 2)) / 2;
    for (int i = 0; i < TYPIST_LIGHTS; i++) {
        const uint8_t on = i < 5 ? DBG_GOOD : i < 10 ? DBG_BAD : DBG_LAYER;
        fill(fb, lights_x + i * 8, TYPIST_LIGHTS_Y, 6, 5, d->wpm >= (i + 1) * TYPIST_LIGHT_WPM ? on : DBG_DIM);
    }
    char buf[8];
    snprintf(buf, sizeof(buf), "%u", d->wpm > 999 ? 999 : d->wpm);
    /* with its unit beside it, the two together in the middle */
    const int wpm_w = 15 * (int)strlen(buf) - 3, wpm_x = (FX_W - (wpm_w + 3 + 14)) / 2;
    put_big(fb, wpm_x, TYPIST_WPM_Y, buf, d->wpm ? DBG_BRIGHT : DBG_LABEL, 3);
    put(fb, wpm_x + wpm_w + 3, TYPIST_WPM_Y + 14, "WPM", DBG_LABEL);
    const struct view v =
        shape_view(0, TYPIST_BOARD_TOP, FX_W, TYPIST_FOOT_Y - 4 - TYPIST_BOARD_TOP, KEYS_SPLIT, true);
    shape_board(fb, in, &v, true);
    typist_foot(fb, in);
}

/* --- status: halfway between Typist and Debug ---------------------------------- */

/*
 * The readings worth glancing at, set out like a racing car's steering
 * wheel display: bars and graphs rather than columns of numbers, and the
 * board big in the middle. Top to bottom:
 *
 *   each link's latest dBm, the halves' over their batteries and the
 *   computer's between after the profile in use, its waves and number
 *   (over USB, USB in its place, and no strip); under each a strip of
 *   its last FX_CONN_HISTORY slots of FX_CONN_SLOT_S seconds, each the
 *   slot's average signal, banded as the number is: a dim line
 *   while all was well, with nothing else coloured so one bad slot stands
 *   out: a short amber line for a weak signal, a taller red one for a red
 *   signal, a full-height red one where the link was down; a gap where the
 *   keyboard was idle (so the halves may have been asleep);
 *
 *   the board's keys as they are, as big as they go;
 *
 *   what has gone wrong, if anything, over the right battery;
 *
 *   each half's battery at its side: its level, big, and beside it its
 *   volts and average draw, their units between the halves; under them a
 *   bar.
 *
 * It takes the whole screen, so the status text isn't drawn over it.
 */

#define STATUS_SIGNAL_Y 4 /* each link's dBm */
#define STATUS_CONN_Y 13  /* and under it its connection strip, this high: */
#define STATUS_CONN_H 7    /* a minute the link was down; */
#define STATUS_CONN_LOW 5  /* one with a red signal; */
#define STATUS_CONN_WEAK 3 /* and one with an amber */
#define STATUS_KEYS_TOP 22 /* the board's keys */
#define STATUS_KEYS_H 64
#define STATUS_BATTERY_Y 91
#define STATUS_BATTERY_W 61
#define STATUS_CHARGE_STEP 18 /* 30ths of a second: each step of a charging half's bar filling */
#define STATUS_CHARGE_REST 3  /* steps' worth it rests full before starting again */
#define STATUS_MID_W 57 /* from a half's outer side to its readings' inner end */

static void status_start(uint16_t *palette) { debug_start(palette); }

/* Text `scale` times the size. */
static void put_big(uint8_t *fb, int x, int y, const char *s, uint8_t color, int scale) {
    for (; *s; s++, x += 5 * scale) {
        const uint8_t *rows = fx_glyph_rows(*s);
        for (int row = 0; rows && row < 7; row++) {
            for (int col = 0; col < 5; col++) {
                if (rows[row] & (0x10 >> col)) {
                    for (int dy = 0; dy < scale; dy++) {
                        line(fb, x + col * scale, y + row * scale + dy, x + col * scale + scale - 1,
                             y + row * scale + dy, color);
                    }
                }
            }
        }
    }
}

static void fill(uint8_t *fb, int x, int y, int wide, int high, uint8_t color) {
    for (int dy = 0; dy < high; dy++) {
        line(fb, x, y + dy, x + wide - 1, y + dy, color);
    }
}

/* Text against `edge` from the middle's side: the left half's ends at it,
 * the right half's starts at it. */
static void status_text(uint8_t *fb, int half, int edge, int y, const char *s, uint8_t color) {
    if (half) {
        put(fb, edge, y, s, color);
    } else {
        put_right(fb, edge, y, s, color);
    }
}

/* A half's battery, STATUS_BATTERY_W across from (x, y): its level, big
 * at its own side (while charging, the estimate), a bar
 * (filling while it charges), and its latest volts and draw. */
static void status_half(uint8_t *fb, const struct fx_input *in, int half, int x, int y) {
    const struct fx_debug *d = in->debug;
    const int right = x + STATUS_BATTERY_W;
    char buf[20];
    bool estimate;
    const uint8_t level = half_level(in, half, &estimate);
    const bool charging = in->status && in->status->charging[half];
    /* the figures big, the % small at their foot, to leave room beside it */
    if (level) {
        snprintf(buf, sizeof(buf), "%u", level);
    } else {
        strcpy(buf, "--");
    }
    const int level_w = 10 * (int)strlen(buf) - 2 + (level ? 6 : 0), level_x = half ? right - level_w : x;
    put_big(fb, level_x, y, buf, level ? battery_color(level) : DBG_LABEL, 2);
    if (level) {
        put(fb, level_x + level_w - 4, y + 7, "%", battery_color(level));
    }
    /* while charging, the steps above the level fill one by one, unhurried,
     * rest a moment full, and start again */
    static float charge_clock[2];
    const int lit = !level ? 0 : level < 15 ? 1 : (level + 5) / 10;
    int filling = 0;
    if (charging && level && lit < 10) {
        const int stops = 10 - lit + 1 + STATUS_CHARGE_REST;
        charge_clock[half] = fmodf(charge_clock[half] + in->step, (float)(stops * STATUS_CHARGE_STEP));
        filling = (int)(charge_clock[half] / STATUS_CHARGE_STEP);
        filling = filling > 10 - lit ? 10 - lit : filling;
    } else {
        charge_clock[half] = 0;
    }
    for (int step = 0; step < 10; step++) {
        const bool on = step < lit + filling;
        fill(fb, (half ? x + 2 : x) + step * 6, y + 18, 5, 3,
             !on ? DBG_DIM : level <= FX_WARN_BATTERY ? battery_color(level) : DBG_GOOD);
    }

    /* beside the level its latest volts (the charger's while charging, so
     * dim then) and draw, aligned to the middle, where their units are;
     * the volts, wider, reach further in */
    const int mid = half ? x + STATUS_BATTERY_W - STATUS_MID_W : x + STATUS_MID_W; /* left: right edge */
    const int v_mid = half ? mid - 3 : mid + 4; /* the same gap each side of the V */
    const unsigned mv = d->half_mv[half] > 9999 ? 9999 : d->half_mv[half];
    if (mv) {
        snprintf(buf, sizeof(buf), "%u.%03u", mv / 1000, mv % 1000);
    } else {
        strcpy(buf, "--");
    }
    status_text(fb, half, v_mid, y, buf, mv && !charging ? DBG_TEXT : DBG_LABEL);
    const int hundredths = d->drain_hundredths_mw[half];
    const bool rough = hundredths >= 0 && d->drain_rough[half];
    drain_text(buf, sizeof(buf), hundredths, rough);
    if (rough) {
        put(fb, half ? mid : mid - 5 * (int)strlen(buf), y + 8, "<", DBG_WARN); /* in the space before it */
    }
    status_text(fb, half, mid, y + 8, buf, drain_color(hundredths, rough, d->battery_mah));
}

static void status_frame(uint8_t *fb, const struct fx_input *in) {
    memset(fb, DBG_BG, PIXELS);
    if (in->debug == NULL) {
        return;
    }
    const struct fx_debug *d = in->debug;
    const bool usb_out = in->status && in->status->usb;
    char buf[16];

    /* the keys as they are, as big as they go */
    const struct view v = shape_view(1, STATUS_KEYS_TOP, FX_W - 2, STATUS_KEYS_H, KEYS_SPLIT, false);
    shape_board(fb, in, &v, false);

    /* each link's latest dBm, and under it its connection strip; in the
     * middle the profile in use before the computer's, or USB (the profile
     * flashing there for a moment after a switch) */
    bool off;
    const bool flashing = profile_flash(in, &off);
    const struct fx_link *links[3] = {&d->half[0], &d->half[1], &d->host};
    for (int link = 0; link < 3; link++) {
        const int mid = keys_block_x(link == 2 ? 1 : link * 2) + SIGNAL_W / 2;
        if (link == 2 && usb_out) {
            if (flashing) {
                profile_mark(fb, in, mid - PROFILE_MARK_W / 2, STATUS_SIGNAL_Y);
            } else {
                put(fb, mid - 7, STATUS_SIGNAL_Y, "USB",
                    d->usb_asleep ? DBG_WARN : in->status->host_connected ? DBG_GOOD : DBG_BAD);
            }
        } else if (link == 2) {
            /* the mark, then the dBm without its unit (14 across) */
            const int left = mid - (PROFILE_MARK_W + 4 + 14) / 2;
            profile_mark(fb, in, left, STATUS_SIGNAL_Y);
            if (!links[link]->up) {
                put(fb, left + PROFILE_MARK_W + 4, STATUS_SIGNAL_Y, "--", DBG_BAD);
            } else if (links[link]->rssi_known) {
                snprintf(buf, sizeof(buf), "%d", links[link]->rssi < -99 ? -99 : links[link]->rssi);
                put(fb, left + PROFILE_MARK_W + 4, STATUS_SIGNAL_Y, buf, signal_color(links[link]));
            }
        } else if (!links[link]->up) {
            uint8_t away;
            const char *word = away_word(in, link, &away);
            put(fb, word ? mid - (5 * (int)strlen(word) - 1) / 2 : mid - 5, STATUS_SIGNAL_Y, word ? word : "--",
                word ? away : DBG_BAD);
        } else if (links[link]->rssi_known) {
            snprintf(buf, sizeof(buf), "%d", links[link]->rssi < -99 ? -99 : links[link]->rssi);
            const int left = mid - (5 * (int)strlen(buf) + 14) / 2;
            put(fb, left, STATUS_SIGNAL_Y, buf, signal_color(links[link]));
            put(fb, left + 5 * (int)strlen(buf), STATUS_SIGNAL_Y, "dBm", DBG_LABEL);
        }
    }
    /* not the computer's over USB: it would only ever be green */
    static const int place[3] = {0, 2, 1};
    for (int link = 0; link < (usb_out ? 2 : 3); link++) {
        const int x = keys_block_x(place[link]);
        const int foot = STATUS_CONN_Y + STATUS_CONN_H - 1;
        for (int px = 0; px < FX_CONN_HISTORY && px < SIGNAL_W; px++) {
            const int v = d->conn_log[link][FX_CONN_HISTORY - SIGNAL_W + px];
            if (v == 0 || v == FX_CONN_IDLE) {
                continue; /* nothing known, or idle: a gap */
            }
            if (v == FX_CONN_USB || (v != FX_SIGNAL_DOWN && signal_band(v) == SIGNAL_GOOD)) {
                plot(fb, x + px, foot, DBG_DIM);
                continue;
            }
            /* trouble stands up from the line, taller the worse it was,
             * in the colour the number had */
            const int high = v == FX_SIGNAL_DOWN               ? STATUS_CONN_H
                             : signal_band(v) == SIGNAL_WEAK ? STATUS_CONN_WEAK
                                                              : STATUS_CONN_LOW;
            line(fb, x + px, foot - high + 1, x + px, foot, v == FX_SIGNAL_DOWN ? DBG_BAD : signal_band_color(v, DBG_BAD));
        }
    }

    /* each half's dropped links over its battery, at its own side, as low
     * as the keys leave room for */
    for (int half = 0; half < 2; half++) {
        const int drops = d->half[half].drops;
        if (!drops) {
            continue;
        }
        snprintf(buf, sizeof(buf), "DR%d", drops > 99 ? 99 : drops);
        const int wide = 5 * (int)strlen(buf) - 1, x0 = half ? FX_W - 4 - wide : 4, x1 = x0 + wide - 1;
        int y = STATUS_BATTERY_Y - 9;
        for (int top = y; top >= STATUS_KEYS_TOP; top--) {
            bool clear = true;
            for (int row = top - 1; clear && row <= top + 7; row++) {
                for (int x = x0 - 1; clear && x <= x1 + 1; x++) {
                    clear = fb[row * FX_W + x] == DBG_BG;
                }
            }
            if (clear) {
                y = top;
                break;
            }
        }
        put(fb, x0, y, buf, DBG_WARN);
    }

    /* what else has gone wrong, if anything, worst first: a restart that
     * hung or crashed, a half's charging state that failed, a half's crystal
     * held on (XT), USB reports the computer didn't take, the computer's link dropping, the dongle
     * running hot. */
    struct {
        char text[6];
        uint8_t color;
    } trouble[6];
    int n = 0;
    if (d->crash == FX_CRASH_HANG || d->crash == FX_CRASH_FAULT) {
        strcpy(trouble[n].text, d->crash == FX_CRASH_HANG ? "HANG" : "CRSH");
        trouble[n++].color = DBG_BAD;
    }
    if (d->half_reads[0][0] == 'E' || d->half_reads[0][0] == 'T' || d->half_reads[1][0] == 'E' ||
        d->half_reads[1][0] == 'T') {
        strcpy(trouble[n].text, "CH");
        trouble[n++].color = DBG_BAD;
    }
    if (d->half_crystal[0] || d->half_crystal[1]) {
        strcpy(trouble[n].text, "XT");
        trouble[n++].color = DBG_BAD;
    }
    if (d->usb_errors) {
        snprintf(trouble[n].text, sizeof(trouble[n].text), "UE%u", d->usb_errors > 99 ? 99 : d->usb_errors);
        trouble[n++].color = DBG_WARN;
    }
    if (d->host.drops) {
        snprintf(trouble[n].text, sizeof(trouble[n].text), "DR%d", d->host.drops > 99 ? 99 : d->host.drops);
        trouble[n++].color = DBG_WARN;
    }
    if (d->dongle_temp_known && d->dongle_temp_c >= 60) {
        snprintf(trouble[n].text, sizeof(trouble[n].text), "%dC", d->dongle_temp_c > 99 ? 99 : d->dongle_temp_c);
        trouble[n++].color = DBG_WARN;
    }
    /* one a line, worst at the top, in the gap between the halves under
     * the middle's connection strip, each as high as the keys leave room */
    for (int i = 0, y = STATUS_CONN_Y + STATUS_CONN_H + 3; i < n; i++) {
        const int wide = 5 * (int)strlen(trouble[i].text) - 1, x0 = FX_W / 2 - wide / 2, x1 = x0 + wide - 1;
        for (; y <= STATUS_BATTERY_Y - 9; y++) {
            bool clear = true;
            for (int row = y - 1; clear && row <= y + 7; row++) {
                for (int x = x0 - 2; clear && x <= x1 + 2; x++) {
                    clear = fb[row * FX_W + x] == DBG_BG;
                }
            }
            if (clear) {
                break;
            }
        }
        if (y > STATUS_BATTERY_Y - 9) {
            break; /* no room for the rest */
        }
        put(fb, x0, y, trouble[i].text, trouble[i].color);
        y += 8;
    }

    /* each half's battery */
    status_half(fb, in, 0, 4, STATUS_BATTERY_Y);
    status_half(fb, in, 1, FX_W - 4 - STATUS_BATTERY_W, STATUS_BATTERY_Y);
    put(fb, FX_W / 2 - 2, STATUS_BATTERY_Y, "V", DBG_LABEL);
    put(fb, FX_W / 2 - 4, STATUS_BATTERY_Y + 8, "mW", DBG_LABEL);
    /* one bolt between the bars, under the mW, while either half is on USB
     * power (its bar filling says which) */
    for (int half = 0; half < 2; half++) {
        if (in->status && in->status->charging[half] && !in->status->bolt_off[half]) {
            put(fb, FX_W / 2 - 3, STATUS_BATTERY_Y + 16, FX_BOLT, DBG_TEXT);
            break;
        }
    }
}

/* --- timing a frame's stages, for measuring (fx_stage_text) ----------------- */

#define STAGES 8
#define STAGES_A_LINE 4
static uint32_t (*fx_clock)(void);
static uint32_t stage_at, stage_us[STAGES];
static const char *stage_name[STAGES];
static int n_stages;
static bool stages_held; /* inside another stage that times itself whole (Board's dongle screen) */

void fx_set_clock(uint32_t (*us)(void)) { fx_clock = us; }

/* The stage `name` ends now. A stage named again (each half's) adds to its time. */
static void stage(const char *name) {
    if (!fx_clock || stages_held) {
        return;
    }
    const uint32_t now = fx_clock();
    int i = 0;
    while (i < n_stages && stage_name[i] != name) {
        i++;
    }
    if (i == n_stages) {
        if (n_stages == STAGES) {
            return;
        }
        stage_name[n_stages++] = name;
        stage_us[i] = 0;
    }
    stage_us[i] += now - stage_at;
    stage_at = now;
}

/* Each stage's ms, averaged over a second and only changing once a second,
 * each number two wide, so that they can be read. */
void fx_stage_text(char *text, int size, int line) {
    static uint32_t sum_us[STAGES], frames, from, avg_ms[STAGES];
    static int shown;
    if (line > 0) {
        goto write; /* the frame was counted with the first line */
    }
    for (int i = 0; i < n_stages; i++) {
        sum_us[i] += stage_us[i];
    }
    frames++;
    const uint32_t now = fx_clock ? fx_clock() : 0;
    if (n_stages != shown || now - from >= 1000000) {
        for (int i = 0; i < STAGES; i++) {
            avg_ms[i] = frames ? (sum_us[i] / frames + 500) / 1000 : 0;
            sum_us[i] = 0;
        }
        frames = 0;
        from = now;
        shown = n_stages;
    }
write:;
    int at = 0;
    text[0] = 0;
    for (int i = line * STAGES_A_LINE; i < n_stages && i < (line + 1) * STAGES_A_LINE && at < size; i++) {
        at += snprintf(text + at, size - at, "%s%s%2u", at ? " " : "", stage_name[i],
                       (unsigned)(avg_ms[i] > 99 ? 99 : avg_ms[i]));
    }
}

/* --- showroom: the board in 3D, cel shaded, filmed like a car advert --------- */

/*
 * The board (`shape`, boards.h) built as solids: each half's PCB raised
 * from its outline, the cover over its controller, a keycap on a switch at
 * each key, its dials and rollers; and the dongle behind it. Each face is
 * flat, in one of a few bands of its colour by how the light falls on it,
 * and each solid has a black line round it. There is no depth buffer: the
 * solids are drawn back to front, which their being apart on the desk makes
 * easy, and the canvas holds which solid each pixel shows, for the lines.
 *
 * Quarter millimetres, as in boards.h: x across (the left half's inner edge
 * at -show_gap), y away from you (boards.h's y, which comes towards you,
 * the other way round), z up from the desk.
 */

#define SHOW_BG 1 /* the backdrop: SHOW_BG_N levels, dark to the spotlight */
#define SHOW_BG_N 32
#define SHOW_SHADOWED (SHOW_BG + SHOW_BG_N) /* the same in shadow */
#define SHOW_MAT (SHOW_SHADOWED + SHOW_BG_N)  /* the materials, SHOW_BANDS each */
#define SHOW_BANDS 5
enum { BAND_DARK, BAND_MID, BAND_LIT, BAND_RIM, BAND_GLINT };
/* MAT_HOT: 3 of them, glowing more; MAT_AWAY: on Board, a half not connected (half_look): dropped, asleep,
 * updating */
enum { MAT_CASE, MAT_COVER, MAT_CAP, MAT_EXTRA, MAT_SCREEN, MAT_RUBBER, MAT_GLASS, MAT_DONGLE, MAT_METAL, MAT_DIAL, MAT_HOT,
       MAT_AWAY = MAT_HOT + 3, SHOW_MATS = MAT_AWAY + 3 };
#define SHOW_INK (SHOW_MAT + SHOW_MATS * SHOW_BANDS)
#define SHOW_PICTURE (SHOW_INK + 1) /* on the way in: what was showing, on the tiles it breaks into */
#define SHOW_CAPTION (SHOW_PICTURE + 1) /* SHOW_CAPTION_N levels, faded in */
#define SHOW_CAPTION_N 8
/* Showroom's photographic shading (show_photo): each face lit at its corners
 * and graded smoothly across, in runs of tones PHOTO_STEPS to a stop of
 * light, darkest first: the keycaps' run, and the body's that the case,
 * cover, switches, screens' edges, rollers and the dongle share (each its
 * own number of stops down it; on most boards the keycaps' colour too), and
 * one for the halves' screens (photo_run). After
 * the captions, where Board keeps its own colours. */
#define SHOW_PHOTO (SHOW_CAPTION + SHOW_CAPTION_N)
#define PHOTO_STEPS 4
#define PHOTO_GREY_N 32 /* the keycaps' run and the body's, each */
#define PHOTO_HUE_N 20
#define PHOTO_BODY (SHOW_PHOTO + PHOTO_GREY_N)
#define PHOTO_SCREEN (PHOTO_BODY + PHOTO_GREY_N)
#define PHOTO_END (PHOTO_SCREEN + PHOTO_HUE_N)
_Static_assert(PHOTO_END <= 256, "Showroom's palette runs past 256 colours");
/* Where the run that tone `c` (from SHOW_PHOTO) is in starts, from SHOW_PHOTO. */
static inline unsigned photo_run_from(unsigned c) {
    const unsigned g = PHOTO_GREY_N;
    return c < g ? 0 : c < 2 * g ? g : 2 * g;
}

#define SHOW_PCB 28    /* the case's height */
#define SHOW_COVER 10  /* the cover over the controller, above that: as high as the keycaps' feet */
/* The keys, MX or (showroom_looks' `choc`) low profile, set at the start:
 * how much switch shows under a keycap, the keycap's height, how far in its
 * top is from its foot, and how far a key goes down. */
static float show_switch = 10, show_cap = 22, show_taper = 9, show_press = 8;
#define SHOW_DIAL_R 28 /* a dial's knob at most this round (14 mm across), whatever its footprint */
#define SHOW_NEAR 6.0f /* the nearest anything is drawn to the camera */
#define SHOW_BAR 9     /* the letterbox's bars, rows each */
#define SHOW_SHOT 240  /* a shot's length, 30ths of a second */
#define SHOW_PTS 40    /* the most points a face has (boards.h's outlines have up to 39) */

/* The dongle, behind the board: a wedge with its screen on the slope. */
#define DONGLE_FRONT 150.0f /* y of its front foot */
#define DONGLE_DEEP 150.0f
#define DONGLE_WIDE 200.0f
#define DONGLE_HIGH 170.0f
#define DONGLE_LEAN 46.0f /* how far back the top of its front is */
#define DONGLE_SCREEN_W 150.0f /* and its screen, the panel's shape */
#define DONGLE_SCREEN_H (DONGLE_SCREEN_W * FX_H / FX_W)

static struct {
    float pos[3], r[3], u[3], f[3]; /* where it is; right, up and ahead of it */
    float focal;                    /* pixels from the middle at 45 degrees */
} cam;

static float show_time; /* into the shots, 30ths of a second */
static float show_intro; /* 0..1 through the way in, while it is on */
/* The way out (FX_TR_DETUNE): seconds since the first key, and whether
 * fx_transition_step said so this frame. Showroom flies into the dongle's
 * screen meanwhile (showroom_frame). */
static float show_out;
static bool show_out_now;
#define SHOW_OUT_FLY_FROM 2.8f /* seconds after the key: the typing on the board first, */
#define SHOW_OUT_OVER 4.6f     /* up to an overview of the whole board by here, */
#define SHOW_OUT_FLY_TO 6.4f   /* dropping down to the screen, straight on, filling the picture, */
#define SHOW_OUT_INTO 12.0f    /* then on in between its scanlines, this many times closer by the end */
#define SHOW_OUT_FOCAL 120.0f
static bool show_intro_now; /* fx_transition_step said so this frame */
static float show_bw, show_bd, show_gap; /* a half's width and depth; half the gap between them */
static float show_light[3], show_back[3]; /* to the key light, to the one behind */
/* Board's highlight: halfway between the key light and a fixed eye up in
 * front (not the camera, so a face's tone stays as the camera turns: with
 * flat tones, any change is a face snapping to the next); once, with the light */
static float show_half_eye[3];
static float show_glint;                  /* where the glint's band is across the screen */
static uint8_t show_id;                   /* the last solid's number in the canvas (it stops at 255) */
static uint8_t show_heat[64];             /* how lately each key was pressed */
static int show_keys, show_dials, show_rollers;
static float show_aim[3]; /* the detail shot's subject */

/*
 * The way in: what was showing, as a wall of tiles just in front of the
 * camera, so that at first it is the picture exactly. A sweep across it
 * knocks each tile loose: it tips forward, turns over and falls, a slab
 * with the picture on its face, and the board is behind. Tiles still in
 * the wall are one solid (no lines between them); each loose one is its
 * own, and fx_transition_row finds the picture on it ray by ray, from
 * where it is this frame (its slot: the order it was drawn in).
 */
#define TILE_COLS 10
#define TILE_ROWS 8
#define TILE_W (FX_W / TILE_COLS)
#define TILE_H (FX_H / TILE_ROWS)
#define TILES (TILE_COLS * TILE_ROWS)
#define TILE_DEPTH 0.32f   /* the wall's distance, of the camera's from its target */
#define TILE_THICK 8.0f    /* quarter mm */
#define TILE_FALL 300.0f   /* gravity, quarter mm a second squared: slow motion */
static float wall_pos[3], wall_r[3], wall_u[3], wall_f[3], wall_focal, wall_d; /* the camera the wall was built for */
static uint8_t wall_id, loose_from_id, n_loose;
/* Where a tile's face shows the picture: for the frame's pixel (x, y), the
 * picture's column is (u[0] + u[1] x + u[2] y) / (d[0] + d[1] x + d[2] y),
 * its row the same with v, and the face is turned away where that d isn't
 * below 0 (tile_map). So a pixel takes a division, not a ray's worth of
 * maths. */
static struct wall_tile {
    float u[3], v[3], d[3];
    uint8_t shade; /* how lit (256ths, less one) */
} wall_now; /* the wall still standing, as one tile the size of the picture */
struct __attribute__((__may_alias__)) showroom_own {
    struct wall_tile loose[TILES]; /* on the way in */
};
OWN_FITS(showroom_own);
#define loose (OWN(showroom_own)->loose)

/* The dongle's own screen, in Board: a picture 56x48 (board_thumb), found on
 * the screen ray by ray (FILL_PICTURE). Where the screen is: its top left
 * corner, along its top, down its side, and its normal. */
#define THUMB_W (FX_W * 2 / 5)
#define THUMB_H (FX_H * 2 / 5)
struct __attribute__((__may_alias__)) board_own {
    uint8_t show_thumb[THUMB_H][THUMB_W];
    bool thumb_hot; /* a key glowing in it, or a half not connected */
    /* each row's glowing pixels, from the first to the last (board_edges_draw;
     * first > last: none), for board_glow */
    uint8_t hot_first[FX_H], hot_last[FX_H];
    uint8_t lighter[256]; /* each colour a tone lighter, for the power-up (board_lighter) */
};
OWN_FITS(board_own);
#define show_thumb (OWN(board_own)->show_thumb)
/* How much of show_thumb the picture takes, from its top left: all of it,
 * or a half or a quarter each way while the dongle's screen is small on the
 * picture (board_thumb_level), so each of the picture's pixels lands on about
 * one of the screen's and none flicker in and out as the camera moves. */
static uint8_t show_thumb_w = THUMB_W, show_thumb_h = THUMB_H;
static bool show_live;
/* Whether anything in a glowing key's colours (board_hot_at: a hot key, or
 * a half not connected) may be in the frame, so the edges need only look
 * for them then. */
static bool show_hot;
static uint8_t show_screen_id;
static float show_scr_o[3], show_scr_x[3], show_scr_y[3], show_scr_n[3];

/* The points of the face being drawn, in the camera's space: static, as
 * the dongle's display thread has a small stack, and shared, as RAM is short. */
static float show_cam_pts[SHOW_PTS][3];

static inline void show_next(void) { show_id += show_id < 255; }

static inline float dot3(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static inline void cross3(const float *a, const float *b, float *out) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

static inline void norm3(float *v) {
    const float l = sqrtf(dot3(v, v));
    if (l > 0) {
        v[0] /= l;
        v[1] /= l;
        v[2] /= l;
    }
}

static inline float show_ease(float t) {
    t = clampf(t, 0, 1);
    return t * t * (3 - 2 * t);
}

static void to_cam(const float *p, float *out) {
    const float d[3] = {p[0] - cam.pos[0], p[1] - cam.pos[1], p[2] - cam.pos[2]};
    out[0] = dot3(d, cam.r);
    out[1] = dot3(d, cam.u);
    out[2] = dot3(d, cam.f);
}

/* Whether the 3D screens (Board, Showroom) are smoothed (Scale2x) or doubled
 * in plain 2x2 blocks: smoothed while the camera is close, where it looks
 * best; plain while it is pulled back, where a slow pan makes smoothing's
 * steps on every edge change shape from frame to frame and the outlines
 * wobble (about four times the flicker). By the camera's zoom (focal over
 * distance): Board's wide shots are 0.14-0.17, its close-ups 0.19 and up;
 * a little either side, so it doesn't swap back and forth. */
#define SHOW_SMOOTH_ZOOM 0.185f
#define SHOW_PLAIN_ZOOM 0.175f
static bool show_close = true;

/* The camera `dist` from `target`, round from the front by `yaw` degrees
 * (to the right) and up by `pitch`. */
static void show_camera(const float *target, float yaw, float pitch, float dist, float focal) {
    const float y = yaw * (TWO_PI / 360), p = pitch * (TWO_PI / 360), up[3] = {0, 0, 1};
    cam.pos[0] = target[0] + dist * sinf(y) * cosf(p);
    cam.pos[1] = target[1] - dist * cosf(y) * cosf(p);
    cam.pos[2] = target[2] + dist * sinf(p);
    for (int i = 0; i < 3; i++) {
        cam.f[i] = target[i] - cam.pos[i];
    }
    norm3(cam.f);
    cross3(cam.f, up, cam.r);
    norm3(cam.r);
    cross3(cam.r, cam.f, cam.u);
    cam.focal = focal;
    show_close = focal > (show_close ? SHOW_PLAIN_ZOOM : SHOW_SMOOTH_ZOOM) * dist;
}

/* A point of the board: boards.h's (x, y) on the left half (`side` 1) or
 * mirrored on to the right (-1), `z` up. */
static void show_point(float *out, float x, float y, float z, int side) {
    out[0] = side * (x - show_gap);
    out[1] = -y;
    out[2] = z;
}

/* A point of part `p`, (u, v) from its middle along its sides before it is
 * turned. */
static void part_point(float *out, const struct fx_part *p, float u, float v, float z) {
    /* a part's points come one after another: its turn worked out once */
    static int16_t turned = 0;
    static float c = 1, s = 0;
    if (p->rot != turned) {
        const float a = p->rot * (TWO_PI / 360);
        turned = p->rot;
        c = cosf(a);
        s = sinf(a);
    }
    show_point(out, p->x + u * c - v * s, p->y + u * s + v * c, z, p->kind & FX_PART_RIGHT ? -1 : 1);
}

enum { FILL_SOLID, FILL_GLINT, FILL_FLOOR_SHADOW, FILL_TOP_SHADOW, FILL_PICTURE, FILL_GRADED, FILL_STATIC, FILL_GLASS };

/* Showroom's photographic shading: on, and the face being filled graded
 * across the picture, in 4096ths of a tone (photo_tone(x, y) = c + a x + b y),
 * from palette entry photo_base, kept photo_lo to photo_hi tones above it. */
static bool show_photo;
/* Showroom's dongle screen shows static, dark as an old television's, in
 * scanlines: each pixel a random grey up to
 * PHOTO_STATIC_SPREAD tones below static_level (tones up the grey run),
 * which swells and sinks at random (static_step). static_id: its solid.
 * The scanlines run across the dongle's screen, level with its edges
 * however the camera turns (as the picture's rows, to build 493, they
 * seemed to turn against it): static_lines of them down it, halved until
 * each is STATIC_LINE_PX or more on the picture, none if the screen is
 * too small for STATIC_LINES_LEAST. */
#define PHOTO_STATIC_SPREAD 12
#define STATIC_LINES_MOST 32
#define STATIC_LINES_LEAST 4
#define STATIC_LINE_PX 2.5f
static int static_lines;
static uint8_t static_dark = 4; /* how much darker the dark lines are: more once they are wide */
static float static_level, static_target, static_hold, static_stutter;
static uint8_t static_id;
static uint32_t static_seed = 0x9e3779b9u;
/* The covers over the controllers as clear glass (Showroom): what is under
 * one shows PHOTO_GLASS_DIM tones darker; over the backdrop it shows only
 * its reflection above PHOTO_GLASS_SHOWS. */
static bool show_glass;
#define PHOTO_GLASS_DIM 2
#define PHOTO_GLASS_SHOWS 8
#define PHOTO_GLASS_ALBEDO 0.06f /* how much light it gives back but its reflection of the lamp */
static int32_t photo_a, photo_b, photo_c;
static uint8_t photo_base, photo_lo, photo_hi;
/* a 4x4 Bayer pattern in 4096ths of a tone, for the dithering between tones:
 * over half a tone, so a pixel takes the nearest tone flat but across the
 * middle of a step. Over a whole tone (to build 466) every face was a
 * checkerboard that ran into the next, and on the panel it read as blur. */
static const int16_t photo_dither[16] = {
    1088, 2112, 1344, 2368, 2624, 1600, 2880, 1856, 1472, 2496, 1216, 2240, 3008, 1984, 2752, 1728};

/* Board's shading: each material's SHOW_BANDS entries are tones, darkest
 * first, and a face is flat in the one nearest how lit it is. Nothing in it
 * depends on the camera: with flat tones any change makes a face snap to
 * the next as the camera moves (fog by distance did, until it went). */
static bool show_toned;

/* What the dongle's screen shows along row y from x0 to x1: where the ray
 * through each pixel meets the screen, in show_thumb. The ray moves by
 * cam.r a pixel, so all but one division is worked out once for the row;
 * and that one is only every PICTURE_STEP pixels, in straight lines between
 * (in 16.16), as the floor was: a division a pixel took ~14 ms when the
 * screen filled the shot. */
#define PICTURE_STEP 8
static void show_picture_row(uint8_t *row, int x0, int x1, int y) {
    float d[3], o[3];
    for (int c = 0; c < 3; c++) {
        d[c] = cam.f[c] * cam.focal + cam.r[c] * (x0 + 0.5f - FX_W / 2) + cam.u[c] * (FX_H / 2 - (y + 0.5f));
        o[c] = show_scr_o[c] - cam.pos[c];
    }
    const float xx = show_thumb_w / dot3(show_scr_x, show_scr_x), yy = show_thumb_h / dot3(show_scr_y, show_scr_y);
    const float on = dot3(o, show_scr_n), ox = dot3(o, show_scr_x) * xx, oy = dot3(o, show_scr_y) * yy;
    float across = dot3(d, show_scr_n), dx = dot3(d, show_scr_x) * xx, dy = dot3(d, show_scr_y) * yy;
    const float across_step = dot3(cam.r, show_scr_n) * PICTURE_STEP;
    const float dx_step = dot3(cam.r, show_scr_x) * xx * PICTURE_STEP, dy_step = dot3(cam.r, show_scr_y) * yy * PICTURE_STEP;
    /* where the ray at the next step's start lands, in 16.16 */
    int32_t u = 0, v = 0;
    for (int x = x0;; x += PICTURE_STEP) {
        int32_t u1 = 0, v1 = 0;
        if (across < -1e-6f || across > 1e-6f) {
            const float t = on / across;
            u1 = (int32_t)(clampf(t * dx - ox, 0, show_thumb_w - 0.001f) * 65536);
            v1 = (int32_t)(clampf(t * dy - oy, 0, show_thumb_h - 0.001f) * 65536);
        }
        if (x > x0) {
            const int from = x - PICTURE_STEP, to = x <= x1 + 1 ? x : x1 + 1;
            const int32_t du = (u1 - u) / PICTURE_STEP, dv = (v1 - v) / PICTURE_STEP;
            for (int i = from; i < to; i++) {
                row[i] = show_thumb[v >> 16][u >> 16];
                u += du;
                v += dv;
            }
            if (x > x1) {
                return;
            }
        }
        u = u1;
        v = v1;
        across += across_step;
        dx += dx_step;
        dy += dy_step;
    }
}

/* How far down the dongle's screen the ray through pixel (x, y) meets it,
 * in half scanlines (static_lines * 2 down it), 16.16. */
static int32_t static_half_lines(float x, int y) {
    float d[3], o[3];
    for (int c = 0; c < 3; c++) {
        d[c] = cam.f[c] * cam.focal + cam.r[c] * (x + 0.5f - FX_W / 2) + cam.u[c] * (FX_H / 2 - (y + 0.5f));
        o[c] = show_scr_o[c] - cam.pos[c];
    }
    const float across = dot3(d, show_scr_n);
    if (across > -1e-6f && across < 1e-6f) {
        return 0;
    }
    const float v = (dot3(o, show_scr_n) / across * dot3(d, show_scr_y) - dot3(o, show_scr_y)) / dot3(show_scr_y, show_scr_y);
    return (int32_t)(clampf(v, 0, 1) * (2 * static_lines) * 65536);
}

/* ceilf and floorf, to an int, without the library's calls (the FPU has
 * no rounding of its own); far off the picture is as good as anywhere off it. */
static inline int ceil_int(float v) {
    v = v < -30000 ? -30000 : v > 30000 ? 30000 : v;
    const int i = (int)v;
    return i + ((float)i < v);
}

static inline int floor_int(float v) {
    v = v < -30000 ? -30000 : v > 30000 ? 30000 : v;
    const int i = (int)v;
    return i - ((float)i > v);
}

/* Whether a word of four canvas or frame bytes has a 0 in it. */
#define HAS_ZERO_BYTE(w) (((w) - 0x01010101u) & ~(w) & 0x80808080u)

/*
 * Board's fringe, so its edges move smoothly rather than a whole pixel at a
 * time: a pixel just outside a solid, which the solid covers a quarter of or
 * more (its middle within a quarter of a pixel of the solid's edge), is
 * drawn half way to ink (board_edges_draw). It is marked while the solid is
 * filled, in the canvas's top bit (FX_FRINGE: Board's solids are numbered
 * well under 128), on the solid or backdrop already there, and a solid
 * drawn over it later takes the mark away with its own number.
 * show_fringe_y0 to show_fringe_y1: the rows with marks (y0 > y1: none).
 */
/* show_fill's face on the picture, its points and a copy of the first after
 * the last (static: one display thread, and its stack is small). */
static float show_xy[SHOW_PTS + 5][2];

#define FX_FRINGE 0x80
#define FRINGE_REACH 0.25f /* how far out, in pixels, from the edge */
#define FRINGE_MOST 8.0f   /* along a row, at most (an edge nearly level reaches far) */
static bool show_fringing;
static int show_fringe_y0, show_fringe_y1;

/* Rows y0 to y1 may have marks. */
static inline void show_fringe_rows(int y0, int y1) {
    show_fringe_y0 = y0 < show_fringe_y0 ? (y0 < 0 ? 0 : y0) : show_fringe_y0;
    show_fringe_y1 = y1 > show_fringe_y1 ? (y1 >= FX_H ? FX_H - 1 : y1) : show_fringe_y1;
}

/* Mark row y's pixels x0 to x1 (any of them off the picture left out);
 * show_fringe_rows says which rows. */
static inline void show_fringe_run(uint8_t *ids, int x0, int x1) {
    x0 = x0 < 0 ? 0 : x0;
    x1 = x1 >= FX_W ? FX_W - 1 : x1;
    if (x1 < x0) {
        return;
    }
    const uint8_t own = show_id;
    for (int x = x0; x <= x1; x++) {
        const uint8_t id = ids[x];
        if ((uint8_t)(id & ~FX_FRINGE) < own) { /* not this solid's own */
            ids[x] = id | FX_FRINGE;
        }
    }
}

/* How far along a row an edge going `slope` (x a row) stays within
 * FRINGE_REACH of a pixel's middle. */
static inline float fringe_reach(float slope) {
    const float r = FRINGE_REACH * sqrtf(1 + slope * slope);
    return r < FRINGE_MOST ? r : FRINGE_MOST;
}

/* How far an edge's fringe goes along a row from where the row crosses it:
 * `reach` (fringe_reach), but not past `lo` or `hi`, the edge's own ends
 * (past them the face is further away; a face seen side on is a sliver, and
 * its edges nearly level would otherwise reach out across other parts). */
struct fringe_edge {
    float reach, lo, hi;
};

/* Edge `e` of show_xy, going `slope`. */
static inline struct fringe_edge fringe_edge(int e, float slope) {
    const float a = show_xy[e][0], b = show_xy[e + 1][0];
    return (struct fringe_edge){fringe_reach(slope), (a < b ? a : b) - FRINGE_REACH, (a > b ? a : b) + FRINGE_REACH};
}

/* Where the fringe ends crossing edge `f` at `x`, out to the left (`way` < 0) or right. */
static inline float fringe_out(const struct fringe_edge *f, float x, int way) {
    if (way < 0) {
        return x - f->reach > f->lo ? x - f->reach : f->lo;
    }
    return x + f->reach < f->hi ? x + f->reach : f->hi;
}

/* Whether faces filled in `mode` have a fringe (show_fringing: the shadows don't). */
static inline bool fringe_mode(uint8_t mode) {
    return show_fringing && mode != FILL_FLOOR_SHADOW && mode != FILL_TOP_SHADOW && show_id < FX_FRINGE;
}

/* One row's span of a face, from crossing `from` to `to`, as show_fill's `mode` says; with
 * `fringe`, the fringe beside it, out to `out_from` and `out_to` (fringe_out). */
__attribute__((always_inline)) static inline void show_span(uint8_t *fb, int y, float from_x, float to_x, uint8_t color,
                                                             uint8_t mode, uint8_t from_id, uint8_t glint, bool fringe,
                                                             float out_from, float out_to) {
    int x0 = ceil_int(from_x - 0.5f), x1 = floor_int(to_x - 0.5f);
    if (fringe) {
        /* the pixels whose middles are out to there */
        uint8_t *const ids = canvas + y * FX_W;
        show_fringe_run(ids, ceil_int(out_from - 0.5f), x0 - 1);
        show_fringe_run(ids, (x1 > x0 - 1 ? x1 : x0 - 1) + 1, floor_int(out_to - 0.5f));
    }
    x0 = x0 < 0 ? 0 : x0;
    x1 = x1 >= FX_W ? FX_W - 1 : x1;
    if (x1 < x0) {
        return;
    }
    uint8_t *row = fb + y * FX_W, *ids = canvas + y * FX_W;
    switch (mode) {
    case FILL_FLOOR_SHADOW:
        for (int x = x0; x <= x1; x++) {
            if (!(x & 3) && x + 3 <= x1 && !HAS_ZERO_BYTE(*(const uint32_t *)(ids + x))) {
                x += 3; /* four under solids */
                continue;
            }
            if (ids[x] == 0 && row[x] >= SHOW_BG && row[x] < SHOW_SHADOWED) {
                row[x] += SHOW_BG_N;
            }
        }
        break;
    case FILL_GRADED: {
        /* each pixel its tone, dithered between the two nearest */
        int32_t t = photo_c + photo_b * y + photo_a * x0;
        const int16_t *const d = photo_dither + (y & 3) * 4;
        const int lo = photo_lo, hi = photo_hi;
        const uint8_t base = photo_base;
#define GRADED(x) (base + clamp_int((t + d[(x) & 3]) >> 12, lo, hi))
        int x = x0;
        for (; x <= x1 && (x & 3); x++, t += photo_a) {
            row[x] = (uint8_t)GRADED(x);
        }
        /* four to a word */
        const int32_t a = photo_a;
        for (; x + 3 <= x1; x += 4, t += 4 * a) {
            const uint32_t p0 = GRADED(0), p1 = (t += a, GRADED(1)), p2 = (t += a, GRADED(2)),
                           p3 = (t += a, GRADED(3));
            t -= 3 * a;
            *(uint32_t *)(row + x) = p0 | p1 << 8 | p2 << 16 | p3 << 24;
        }
        for (; x <= x1; x++, t += photo_a) {
            row[x] = (uint8_t)GRADED(x);
        }
#undef GRADED
        memset(ids + x0, show_id, x1 - x0 + 1);
        break;
    }
    case FILL_GLASS: {
        /* clear: what is under it a little darker, in its own run, unless the
         * glass's own reflection (graded, on the body's run) is lighter */
        int32_t t = photo_c + photo_b * y + photo_a * x0;
        const int16_t *const d = photo_dither + (y & 3) * 4;
        for (int x = x0; x <= x1; x++, t += photo_a) {
            const int g = clamp_int((t + d[x & 3]) >> 12, photo_lo, photo_hi);
            const unsigned c = row[x] - SHOW_PHOTO;
            if (c < PHOTO_END - SHOW_PHOTO) {
                const unsigned from = photo_run_from(c), under = c - from;
                const unsigned dim = under > PHOTO_GLASS_DIM ? under - PHOTO_GLASS_DIM : 0;
                row[x] = (uint8_t)(g > (int)dim ? (unsigned)(PHOTO_BODY + g) : SHOW_PHOTO + from + dim);
            } else if (g > PHOTO_GLASS_SHOWS) {
                row[x] = (uint8_t)(PHOTO_BODY + g);
            }
        }
        memset(ids + x0, show_id, x1 - x0 + 1);
        break;
    }
    case FILL_TOP_SHADOW:
        if (show_photo) {
            /* graded: a stop and a half darker, within its run */
            for (int x = x0; x <= x1; x++) {
                const unsigned c = row[x] - SHOW_PHOTO;
                if (ids[x] >= from_id && c < PHOTO_END - SHOW_PHOTO) {
                    const unsigned from = photo_run_from(c);
                    row[x] = (uint8_t)(SHOW_PHOTO + (c >= from + 6 ? c - 6 : from));
                }
            }
            break;
        }
        for (int x = x0; x <= x1; x++) {
            if ((ids[x] & ~FX_FRINGE) >= from_id && row[x] >= SHOW_MAT && row[x] < SHOW_MAT + 2 * SHOW_BANDS) {
                /* the case or the cover, in shadow: Board's two tones darker */
                const int band = row[x] - SHOW_MAT - (row[x] >= SHOW_MAT + SHOW_BANDS ? SHOW_BANDS : 0);
                row[x] -= show_toned ? (band < 2 ? band : 2) : band;
            }
        }
        break;
    case FILL_PICTURE:
        show_picture_row(row, x0, x1, y);
        memset(ids + x0, show_id, x1 - x0 + 1);
        break;
    case FILL_STATIC: {
        /* four random greys a word of noise: a byte each, spread over PHOTO_STATIC_SPREAD tones */
        /* every other scanline darker, as an old television's: where along the row
         * each pixel is down the screen, from its two ends (the screen is small
         * on the picture, so straight between is near enough) */
        const int level = (int)static_level - (static_stutter > 0 ? 8 : 0);
        int32_t down = 0, step = 0;
        if (static_lines) {
            down = static_half_lines((float)x0, y);
            step = x1 > x0 ? (static_half_lines((float)x1, y) - down) / (x1 - x0) : 0;
        }
        uint32_t r = static_seed;
        for (int x = x0; x <= x1; x++, down += step) {
            if (((x - x0) & 3) == 0) {
                r ^= r << 13;
                r ^= r >> 17;
                r ^= r << 5;
            }
            const int t = level - (static_lines && (down >> 16 & 1) ? static_dark : 0) -
                          (int)(((r >> (((x - x0) & 3) * 8)) & 0xff) * PHOTO_STATIC_SPREAD >> 8);
            row[x] = (uint8_t)(PHOTO_BODY + clamp_int(t, 0, PHOTO_GREY_N - 1));
        }
        static_seed = r;
        memset(ids + x0, show_id, x1 - x0 + 1);
        break;
    }
    case FILL_GLINT: {
        memset(row + x0, color, x1 - x0 + 1);
        memset(ids + x0, show_id, x1 - x0 + 1);
        /* the glint's band, a sheen: x + y / 2 - show_glint from 0 to 8,
         * the light caught from behind at its edges */
        const float from = show_glint - y * 0.5f;
        if (from + 9 >= x0 && from - 1 <= x1) {
            const int g0 = (int)from - 1 > x0 ? (int)from - 1 : x0, g1 = (int)from + 9 < x1 ? (int)from + 9 : x1;
            for (int x = g0; x <= g1; x++) {
                const float g = x + y * 0.5f - show_glint;
                if (g >= 0 && g < 8) {
                    row[x] = g >= 2 && g < 6 ? glint : glint - (BAND_GLINT - BAND_RIM);
                }
            }
        }
        break;
    }
    default:
        memset(row + x0, color, x1 - x0 + 1);
        memset(ids + x0, show_id, x1 - x0 + 1);
    }
}


/* The fringe on the row just past show_xy's point `v` (`way` -1: above it,
 * its top; 1: below, its bottom), if that row's middle is within
 * FRINGE_REACH of it: from the point along each side leaving it, as far as
 * that side stays within FRINGE_REACH of the row's middles. A level side
 * there is followed to its end, and the side after it on from there. */
static void show_fringe_cap(int m, int v, int way) {
    const float(*xy)[2] = (const float(*)[2])show_xy;
    const float vy = xy[v][1];
    const int y = way < 0 ? ceil_int(vy - 0.5f) - 1 : floor_int(vy - 0.5f) + 1;
    const float h = way < 0 ? vy - (y + 0.5f) : (y + 0.5f) - vy;
    if (y < 0 || y >= FX_H || h > FRINGE_REACH) {
        return;
    }
    /* round the point itself */
    const float disc = sqrtf(FRINGE_REACH * FRINGE_REACH - h * h);
    float lo = xy[v][0] - disc, hi = xy[v][0] + disc;
    for (int dir = 1; dir >= -1; dir -= 2) {
        int at = v;
        for (int k = 0; k < m; k++) { /* a level side: all of it */
            const int next = at + dir == m ? 0 : at + dir < 0 ? m - 1 : at + dir;
            if (xy[next][1] != vy) {
                break;
            }
            lo = xy[next][0] < lo ? xy[next][0] : lo;
            hi = xy[next][0] > hi ? xy[next][0] : hi;
            at = next;
        }
        const int next = at + dir == m ? 0 : at + dir < 0 ? m - 1 : at + dir;
        const float dy = xy[next][1] - vy, run = dy < 0 ? -dy : dy;
        if (run <= 0) {
            continue;
        }
        /* x along the side a row away from the point, and how far from it (in
         * rows) the side stays within reach of the row's middle */
        const float per = (xy[next][0] - xy[at][0]) / run, x = xy[at][0];
        const float len = FRINGE_REACH * sqrtf(1 + per * per) / (per < 0 ? -per : per > 0 ? per : 1) - h;
        if (len > 0) {
            const float to = x + clampf(per * (len < run ? len : run), -FRINGE_MOST, FRINGE_MOST);
            lo = to < lo ? to : lo;
            hi = to > hi ? to : hi;
        }
    }
    uint8_t *const ids = canvas + y * FX_W;
    show_fringe_rows(y, y);
    show_fringe_run(ids, ceil_int(lo - 0.5f), floor_int(hi - 0.5f));
}

/* A face no row crosses more than twice (going round it, down only once
 * and up only once: every convex one, so keys and sides) is filled by
 * walking its two sides down from the top, each row's crossings worked out
 * as the general way does (the same pixels). Whether it was. */
static bool show_fill_monotone(uint8_t *fb, int m, uint8_t color, uint8_t mode, uint8_t from_id, uint8_t glint) {
    const float(*xy)[2] = (const float(*)[2])show_xy;
    int top = 0, low = 0, turns = 0, first = 0, last = 0;
    for (int i = 0; i < m; i++) {
        top = xy[i][1] < xy[top][1] ? i : top;
        low = xy[i][1] > xy[low][1] ? i : low;
        const float dy = xy[i + 1][1] - xy[i][1];
        const int dir = dy > 0 ? 1 : dy < 0 ? -1 : 0;
        if (dir) {
            turns += last && dir != last;
            first = first ? first : dir;
            last = dir;
        }
    }
    turns += first != last; /* round from the last edge to the first */
    const float bottom = xy[low][1];
    if (turns != 2) {
        return false;
    }
    /* the side going on from the top (edges top, top+1, ...) and the one going
     * back (edges top-1, top-2, ...), each edge as the general way has it */
    int a = top, b = (top + m - 1) % m;
#define EDGE_SLOPE(e) ((xy[(e) + 1][0] - xy[e][0]) / (xy[(e) + 1][1] - xy[e][1]))
    float a_slope = EDGE_SLOPE(a), b_slope = EDGE_SLOPE(b); /* level ones are passed before they are used */
    const bool fringe = fringe_mode(mode);
    struct fringe_edge a_fringe = {0}, b_fringe = {0};
    if (fringe) {
        a_fringe = fringe_edge(a, a_slope);
        b_fringe = fringe_edge(b, b_slope);
        show_fringe_rows((int)xy[top][1], (int)bottom);
        show_fringe_cap(m, top, -1);
    }
    const int y_end = (int)bottom;
    for (int y = xy[top][1] < 0 ? 0 : (int)xy[top][1]; y < FX_H && y <= y_end; y++) {
        const float yc = y + 0.5f;
        if (yc < xy[top][1]) {
            continue;
        }
        if (yc >= bottom) {
            break;
        }
        /* on to the edge each side that this row's middle is above the bottom of */
        while (xy[a + 1][1] <= yc) {
            a = (a + 1) % m;
            a_slope = EDGE_SLOPE(a);
            if (fringe) {
                a_fringe = fringe_edge(a, a_slope);
            }
        }
        while (xy[b][1] <= yc) {
            b = (b + m - 1) % m;
            b_slope = EDGE_SLOPE(b);
            if (fringe) {
                b_fringe = fringe_edge(b, b_slope);
            }
        }
        const float xa = xy[a][0] + (yc - xy[a][1]) * a_slope, xb = xy[b][0] + (yc - xy[b][1]) * b_slope;
        if (xa < xb) {
            show_span(fb, y, xa, xb, color, mode, from_id, glint, fringe, fringe ? fringe_out(&a_fringe, xa, -1) : 0,
                      fringe ? fringe_out(&b_fringe, xb, 1) : 0);
        } else {
            show_span(fb, y, xb, xa, color, mode, from_id, glint, fringe, fringe ? fringe_out(&b_fringe, xb, -1) : 0,
                      fringe ? fringe_out(&a_fringe, xa, 1) : 0);
        }
    }
    if (fringe) {
        show_fringe_cap(m, low, 1);
    }
#undef EDGE_SLOPE
    return true;
}

/* Fill the face whose points, in the camera's space, are `pts`: in `color`,
 * marking the canvas with show_id; or as `mode` says. */
static void show_fill(uint8_t *fb, float (*pts)[3], int n, uint8_t color, uint8_t mode, uint8_t from_id) {
    /* off the near side (static: there is one display thread, and its stack is small) */
    static float clipped[SHOW_PTS + 4][3];
    float(*const xy)[2] = show_xy;
    int m = 0;
    for (int i = 0; i < n; i++) {
        const float *a = pts[i], *b = pts[(i + 1) % n];
        const bool in_a = a[2] >= SHOW_NEAR, in_b = b[2] >= SHOW_NEAR;
        if (in_a && m < SHOW_PTS + 4) {
            clipped[m][0] = a[0];
            clipped[m][1] = a[1];
            clipped[m][2] = a[2];
            m++;
        }
        if (in_a != in_b && m < SHOW_PTS + 4) {
            const float k = (SHOW_NEAR - a[2]) / (b[2] - a[2]);
            for (int c = 0; c < 3; c++) {
                clipped[m][c] = a[c] + (b[c] - a[c]) * k;
            }
            m++;
        }
    }
    if (m < 3) {
        return;
    }
    float top = FX_H, bottom = -1, left = FX_W, right = -1;
    for (int i = 0; i < m; i++) {
        const float per_z = cam.focal / clipped[i][2];
        xy[i][0] = FX_W * 0.5f + clipped[i][0] * per_z;
        xy[i][1] = FX_H * 0.5f - clipped[i][1] * per_z;
        top = xy[i][1] < top ? xy[i][1] : top;
        bottom = xy[i][1] > bottom ? xy[i][1] : bottom;
        left = xy[i][0] < left ? xy[i][0] : left;
        right = xy[i][0] > right ? xy[i][0] : right;
    }
    if (right <= 0 || left >= FX_W) {
        return; /* off the picture's side: no row would have a pixel */
    }
    /* each edge's x across a row down it, once, not on every row it crosses;
     * and the edges in the order their tops come, so each row only looks at
     * those it is between the top and bottom of (live). On the stack: the
     * Waterfowl dongle has no RAM to spare, and the display thread's stack
     * has a few KB */
    static float slope[SHOW_PTS + 4];
    float low[SHOW_PTS + 4], high[SHOW_PTS + 4];
    uint8_t by_top[SHOW_PTS + 4], live[SHOW_PTS + 4];
    xy[m][0] = xy[0][0];
    xy[m][1] = xy[0][1];
    const uint8_t glint = color + (BAND_GLINT - (color - SHOW_MAT) % SHOW_BANDS);
    if (show_fill_monotone(fb, m, color, mode, from_id, glint)) {
        return;
    }
    int edges = 0;
    const bool fringe = fringe_mode(mode);
    struct fringe_edge fringes[SHOW_PTS + 4];
    if (fringe) {
        show_fringe_rows((int)top, (int)bottom);
    }
    for (int i = 0; i < m; i++) {
        const float y0 = xy[i][1], y1 = xy[i + 1][1], dy = y1 - y0;
        slope[i] = dy != 0 ? (xy[i + 1][0] - xy[i][0]) / dy : 0;
        if (dy == 0) {
            continue; /* level: never crossed */
        }
        if (fringe) {
            fringes[i] = fringe_edge(i, slope[i]);
        }
        low[i] = y0 < y1 ? y0 : y1;
        high[i] = y0 < y1 ? y1 : y0;
        int j = edges++;
        for (; j > 0 && low[by_top[j - 1]] > low[i]; j--) {
            by_top[j] = by_top[j - 1];
        }
        by_top[j] = (uint8_t)i;
    }
    int next = 0, n_live = 0;
    for (int y = top < 0 ? 0 : (int)top; y < FX_H && y <= (int)bottom; y++) {
        const float yc = y + 0.5f;
        /* crossed when low <= yc < high, as (a <= yc) != (b <= yc) is */
        for (; next < edges && low[by_top[next]] <= yc; next++) {
            live[n_live++] = by_top[next];
        }
        float xs[32];
        uint8_t edge[32]; /* each crossing's, for its fringe */
        int k = 0;
        for (int l = 0; l < n_live; l++) {
            const int i = live[l];
            if (high[i] <= yc) {
                live[l--] = live[--n_live];
                continue;
            }
            if (k < 32) {
                const float *a = xy[i];
                const float x = a[0] + (yc - a[1]) * slope[i];
                int j = k++;
                for (; j > 0 && xs[j - 1] > x; j--) {
                    xs[j] = xs[j - 1];
                    edge[j] = edge[j - 1];
                }
                xs[j] = x;
                edge[j] = (uint8_t)i;
            }
        }
        for (int c = 0; c + 1 < k; c += 2) {
            show_span(fb, y, xs[c], xs[c + 1], color, mode, from_id, glint, fringe,
                      fringe ? fringe_out(&fringes[edge[c]], xs[c], -1) : 0,
                      fringe ? fringe_out(&fringes[edge[c + 1]], xs[c + 1], 1) : 0);
        }
    }
}

/* Which band a face turned to `n` is in. Not by where the camera is, so a
 * face keeps its band as the camera turns (`view`, to the camera, unused). */
static int show_band(const float *n, const float *view) {
    (void)view;
    const float lit = dot3(n, show_light);
    if (dot3(n, show_back) > 0.4f && lit < 0.3f) { /* caught by the light from behind */
        return BAND_RIM;
    }
    return lit > 0.62f ? BAND_LIT : lit > 0.2f ? BAND_MID : BAND_DARK;
}

/*
 * Showroom's photographic light: a lamp up in front and to the left (the
 * key light's way, PHOTO_LAMP half-widths off), falling off with distance;
 * light from all round, more from above; the light from behind catching
 * faces side on; each material's own shine; and less low down the case,
 * near the desk. Worked out at three corners of a face and graded across it.
 * A material's tones: how many stops down its run it sits (photo_off), and
 * its shine (photo_gloss: the highlight's tightness, as squarings of the
 * cosine, and its strength).
 */
#define PHOTO_LAMP 3.5f
#define PHOTO_KEY 1.4f /* the lamp's light at PHOTO_LAMP off */
#define PHOTO_EXPOSURE 1.2f /* how much the picture is exposed for the light */
static float photo_lamp[3], photo_lamp_r2;
static float photo_off[MAT_HOT];
static uint8_t photo_run[MAT_HOT]; /* each material's run's first entry (photo_palette) */
_Static_assert(MAT_HOT <= sizeof(showroom_looks[0].mat) / sizeof(showroom_looks[0].mat[0]), "showroom_looks' materials");
static struct { uint8_t squarings; float strength; } photo_shine[MAT_HOT]; /* photo_gloss, or the board's own */
static bool photo_dark_dials; /* the board's dials are dark: their marks light */
static const struct { uint8_t squarings; float strength; } photo_gloss[MAT_HOT] = {
    [MAT_CASE] = {5, 0.5f},   [MAT_COVER] = {6, 12.0f}, /* glass: its own light is dim (PHOTO_GLASS_ALBEDO) */  [MAT_CAP] = {3, 0.3f},   [MAT_EXTRA] = {4, 0.4f},
    [MAT_SCREEN] = {6, 0.9f}, [MAT_RUBBER] = {3, 0.1f}, [MAT_GLASS] = {6, 0.9f}, [MAT_DONGLE] = {5, 0.5f},
    [MAT_METAL] = {5, 1.2f},  [MAT_DIAL] = {4, 0.5f},
};

/* log2, near enough (to ~0.005) and with no library call */
static inline float quick_log2(float x) {
    union {
        float f;
        uint32_t i;
    } u = {x};
    const float e = (float)((int)(u.i >> 23) - 128); /* the mantissa's part below gives the 1 back */
    u.i = (u.i & 0x7fffff) | 0x3f800000;
    return e + (-0.34484843f * u.f + 2.02466578f) * u.f - 0.67487759f;
}

/* 1 / sqrt(x), near enough (to ~0.2%) with no divide or square root,
 * which cost the M4 14 cycles each. */
static inline float quick_rsqrt(float x) {
    union {
        float f;
        uint32_t i;
    } u = {x};
    u.i = 0x5f375a86 - (u.i >> 1);
    return u.f * (1.5f - 0.5f * x * u.f * u.f);
}

/* How lit world point `p` on a face turned to `n` of material `mat` is. */
static float photo_light(const float *p, const float *n, int mat) {
    const float l[3] = {photo_lamp[0] - p[0], photo_lamp[1] - p[1], photo_lamp[2] - p[2]};
    const float v[3] = {cam.pos[0] - p[0], cam.pos[1] - p[1], cam.pos[2] - p[2]};
    const float d2 = dot3(l, l), to_l = quick_rsqrt(d2), to_v = quick_rsqrt(dot3(v, v));
    const float falloff = photo_lamp_r2 * to_l * to_l, nl = dot3(n, l) * to_l, nv = dot3(n, v) * to_v;
    const float back = dot3(n, show_back);
    const float h[3] = {l[0] * to_l + v[0] * to_v, l[1] * to_l + v[1] * to_v, l[2] * to_l + v[2] * to_v};
    float shine = dot3(n, h) * quick_rsqrt(dot3(h, h) + 1e-9f);
    shine = shine > 0 ? shine : 0;
    for (int i = photo_shine[mat].squarings; i > 0; i--) {
        shine *= shine;
    }
    float lit = (nl > 0 ? PHOTO_KEY * nl * falloff : 0) + 0.05f + 0.05f * n[2] +
                (back > 0 ? 0.4f * back * (1 - (nv > 0 ? nv : 0)) : 0);
    if (p[2] < SHOW_PCB) {
        lit *= 0.45f + 0.55f * p[2] * (1.0f / SHOW_PCB);
    }
    lit += photo_shine[mat].strength * shine * falloff * (nl > 0);
    return lit > 1e-4f ? lit : 1e-4f;
}

/* A face of material `mat`, its world points `pts` and camera ones `c`
 * (n of them), turned to `normal`: graded across the picture from how lit
 * three of its corners are. */
static void photo_face(uint8_t *fb, const float (*pts)[3], float (*c)[3], int n, const float *normal, int mat) {
    const int run = photo_run[mat];
    const int top = (run < PHOTO_SCREEN ? PHOTO_GREY_N : PHOTO_HUE_N) - 1;
    const int at[3] = {0, n / 3, 2 * n / 3};
    float x[3], y[3], t[3];
    bool flat = false;
    for (int k = 0; k < 3; k++) {
        const float *q = c[at[k]];
        t[k] = PHOTO_STEPS * quick_log2(photo_light(pts[at[k]], normal, mat)) + photo_off[mat];
        flat |= q[2] < SHOW_NEAR;
        const float per_z = flat ? 0 : cam.focal / q[2];
        x[k] = FX_W * 0.5f + q[0] * per_z;
        y[k] = FX_H * 0.5f - q[1] * per_z;
    }
    const float ux = x[1] - x[0], uy = y[1] - y[0], vx = x[2] - x[0], vy = y[2] - y[0];
    const float det = ux * vy - uy * vx;
    float a = 0, b = 0, c0 = (t[0] + t[1] + t[2]) * (1.0f / 3);
    if (!flat && (det > 0.5f || det < -0.5f)) {
        const float dt1 = t[1] - t[0], dt2 = t[2] - t[0];
        a = clampf((dt1 * vy - dt2 * uy) / det, -2, 2);
        b = clampf((dt2 * ux - dt1 * vx) / det, -2, 2);
        c0 = t[0] - a * x[0] - b * y[0];
    }
    photo_a = (int32_t)(a * 4096);
    photo_b = (int32_t)(b * 4096);
    photo_c = (int32_t)(clampf(c0, -1000, 1000) * 4096);
    photo_base = (uint8_t)run;
    /* no lighter or darker than its corners, but for the dither: a face seen
     * nearly edge on is a sliver whose corners nearly line up on the
     * picture, so the grade through them runs wild, and the pixels it
     * catches came out white along the covers' and cases' edges */
    float t_lo = t[0] < t[1] ? t[0] : t[1], t_hi = t[0] < t[1] ? t[1] : t[0];
    t_lo = t[2] < t_lo ? t[2] : t_lo;
    t_hi = t[2] > t_hi ? t[2] : t_hi;
    photo_lo = (uint8_t)clamp_int(floor_int(t_lo), 0, top);
    photo_hi = (uint8_t)clamp_int(ceil_int(t_hi), photo_lo, top);
    show_fill(fb, c, n, (uint8_t)run, show_glass && mat == MAT_COVER ? FILL_GLASS : FILL_GRADED, 0);
}

/* A flat face (world points), if it faces the camera: `n` is its outward
 * normal. `mat` < 0: the dongle's screen. */
/* Board: how much darker the fight is, in tones (0 not fighting): all but
 * the red (eyes, visors, cores) and pressed keys, which go brighter. */
static float show_dim;

/* Board's flat tone for a face of material `mat` turned to `normal`: how
 * lit, 0 to SHOW_BANDS - 1 in tones: the key light, some fill from all
 * round, the light from behind catching it side on, and a highlight where
 * the key light glances off; flat in the nearest. */
static uint8_t show_tone(const float *normal, int mat) {
    const float lit = dot3(normal, show_light), back = dot3(normal, show_back);
    /* the highlight and the light from behind as seen from a fixed eye up in front, not
     * the camera, so a face's tone stays as the camera turns (with flat tones, any
     * change is a face snapping to the next) */
    float shine = dot3(normal, show_half_eye);
    shine = shine > 0.85f ? (shine - 0.85f) * (1 / 0.15f) : 0;
    const float rim = back > 0.2f ? 1.4f * back * clampf((back - 0.2f) * 5, 0, 1) : 0;
    const float tone = 0.2f + 3.2f * (lit > 0 ? lit : 0) + 1.2f * shine * shine + rim +
                       (mat == MAT_DIAL || mat >= MAT_HOT ? show_dim : -show_dim);
    const int k = tone < 0 ? 0 : (int)(tone + 0.5f);
    return (uint8_t)(SHOW_MAT + mat * SHOW_BANDS + (k < SHOW_BANDS ? k : SHOW_BANDS - 1));
}

static void show_face(uint8_t *fb, const float (*pts)[3], int n, const float *normal, int mat, uint8_t mode) {
    const float to_cam_v[3] = {cam.pos[0] - pts[0][0], cam.pos[1] - pts[0][1], cam.pos[2] - pts[0][2]};
    if (dot3(normal, to_cam_v) <= 0) {
        return;
    }
    float(*c)[3] = show_cam_pts;
    n = n > SHOW_PTS ? SHOW_PTS : n;
    for (int i = 0; i < n; i++) {
        to_cam(pts[i], c[i]);
    }
    if (show_photo && mat >= 0 && mat < MAT_HOT && (mode == FILL_SOLID || mode == FILL_GLINT)) {
        photo_face(fb, pts, c, n, normal, mat);
        return;
    }
    show_hot |= mat >= MAT_HOT;
    if (show_toned && mat >= 0 && (mode == FILL_SOLID || mode == FILL_GLINT)) {
        show_fill(fb, c, n, show_tone(normal, mat), FILL_SOLID, 0);
        return;
    }
    float view[3] = {to_cam_v[0], to_cam_v[1], to_cam_v[2]};
    norm3(view);
    const uint8_t color = mat < 0 ? SHOW_PICTURE : (uint8_t)(SHOW_MAT + mat * SHOW_BANDS + show_band(normal, view));
    show_fill(fb, c, n, color, mat < 0 ? (show_live ? FILL_PICTURE : FILL_SOLID) : mode, 0);
}

/* A shadow (FILL_FLOOR_SHADOW on the desk, FILL_TOP_SHADOW on the solids
 * from `from_id` on) where the world points `pts` fall. */
static void show_shadow(uint8_t *fb, const float (*pts)[3], int n, uint8_t mode, uint8_t from_id) {
    float(*c)[3] = show_cam_pts;
    n = n > SHOW_PTS ? SHOW_PTS : n;
    for (int i = 0; i < n; i++) {
        to_cam(pts[i], c[i]);
    }
    show_fill(fb, c, n, 0, mode, from_id);
}

/* Where world point `p` falls on the desk in the key light. */
static void show_on_desk(const float *p, float *out) {
    out[0] = p[0] - show_light[0] * p[2] / show_light[2];
    out[1] = p[1] - show_light[1] * p[2] / show_light[2];
    out[2] = 0;
}

/* Raise boards.h's polygon `outline` (`n` points) from z0 to z1 on half
 * `side`: its walls, far to near, then its top. */
static void show_extrude(uint8_t *fb, const int16_t *outline, int n, float z0, float z1, int side, int mat) {
    static float top[SHOW_PTS][3], depth[SHOW_PTS];
    static uint8_t order[SHOW_PTS];
    float area = 0;
    int walls = 0;
    n = n > SHOW_PTS ? SHOW_PTS : n;
    for (int i = 0; i < n; i++) {
        show_point(top[i], outline[2 * i], outline[2 * i + 1], z1, side);
    }
    for (int i = 0; i < n; i++) {
        const float *a = top[i], *b = top[(i + 1) % n];
        area += a[0] * b[1] - b[0] * a[1];
    }
    for (int i = 0; i < n; i++) {
        const float *a = top[i], *b = top[(i + 1) % n];
        const float mid[3] = {(a[0] + b[0]) / 2 - cam.pos[0], (a[1] + b[1]) / 2 - cam.pos[1], (z0 + z1) / 2 - cam.pos[2]};
        float d = dot3(mid, cam.f);
        int j = walls++;
        for (; j > 0 && depth[j - 1] < d; j--) {
            depth[j] = depth[j - 1];
            order[j] = order[j - 1];
        }
        depth[j] = d;
        order[j] = (uint8_t)i;
    }
    show_next();
    for (int w = 0; w < walls; w++) {
        const float *a = top[order[w]], *b = top[(order[w] + 1) % n];
        float normal[3] = {b[1] - a[1], a[0] - b[0], 0};
        if (area < 0) {
            normal[0] = -normal[0];
            normal[1] = -normal[1];
        }
        norm3(normal);
        const float quad[4][3] = {{a[0], a[1], z0}, {b[0], b[1], z0}, {b[0], b[1], z1}, {a[0], a[1], z1}};
        show_face(fb, quad, 4, normal, mat, FILL_SOLID);
    }
    static const float up[3] = {0, 0, 1};
    show_next();
    show_face(fb, (const float(*)[3])top, n, up, mat, FILL_GLINT);
}

/* The face (a, b, c, ...) of a solid around `mid`: its normal, outward. */
static void show_normal(const float (*pts)[3], const float *mid, float *n) {
    const float e1[3] = {pts[1][0] - pts[0][0], pts[1][1] - pts[0][1], pts[1][2] - pts[0][2]};
    const float e2[3] = {pts[2][0] - pts[0][0], pts[2][1] - pts[0][1], pts[2][2] - pts[0][2]};
    cross3(e1, e2, n);
    const float out[3] = {pts[0][0] + pts[2][0] - 2 * mid[0], pts[0][1] + pts[2][1] - 2 * mid[1],
                          pts[0][2] + pts[2][2] - 2 * mid[2]};
    if (dot3(n, out) < 0) {
        n[0] = -n[0];
        n[1] = -n[1];
        n[2] = -n[2];
    }
    norm3(n);
}

/* Whether the face (a, b, c, ...) of a solid around `mid` faces away from
 * the camera: show_normal's outward normal, not yet normalised (which keeps
 * its sign), against show_face's way to the camera. */
static bool show_turned_away(const float (*pts)[3], const float *mid) {
    const float e1[3] = {pts[1][0] - pts[0][0], pts[1][1] - pts[0][1], pts[1][2] - pts[0][2]};
    const float e2[3] = {pts[2][0] - pts[0][0], pts[2][1] - pts[0][1], pts[2][2] - pts[0][2]};
    float n[3];
    cross3(e1, e2, n);
    const float out[3] = {pts[0][0] + pts[2][0] - 2 * mid[0], pts[0][1] + pts[2][1] - 2 * mid[1],
                          pts[0][2] + pts[2][2] - 2 * mid[2]};
    const float to_cam_v[3] = {cam.pos[0] - pts[0][0], cam.pos[1] - pts[0][1], cam.pos[2] - pts[0][2]};
    const float facing = dot3(n, to_cam_v);
    return dot3(n, out) < 0 ? facing >= 0 : facing <= 0;
}

/* A block on part `p`: hw by hh at its foot (z0), `inset` less at its top
 * (z1); its sides, then (`lid`) its top. */
static void show_box(uint8_t *fb, const struct fx_part *p, float hw, float hh, float inset, float z0, float z1, int mat,
                     bool lid) {
    static const int8_t corner[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    float foot[4][3], top[4][3], mid[3];
    for (int i = 0; i < 4; i++) {
        part_point(foot[i], p, corner[i][0] * hw, corner[i][1] * hh, z0);
        part_point(top[i], p, corner[i][0] * (hw - inset), corner[i][1] * (hh - inset), z1);
    }
    part_point(mid, p, 0, 0, (z0 + z1) / 2);
    show_next();
    for (int i = 0; i < 4; i++) {
        const int j = (i + 1) % 4;
        float side[4][3], n[3];
        memcpy(side[0], foot[i], sizeof(side[0]));
        memcpy(side[1], foot[j], sizeof(side[0]));
        memcpy(side[2], top[j], sizeof(side[0]));
        memcpy(side[3], top[i], sizeof(side[0]));
        if (show_turned_away((const float(*)[3])side, mid)) {
            continue; /* as show_face would, before the normal's square root and divides */
        }
        show_normal((const float(*)[3])side, mid, n);
        show_face(fb, (const float(*)[3])side, 4, n, mat, FILL_SOLID);
    }
    if (lid) { /* one solid with its sides: a line round each would crowd it */
        static const float up[3] = {0, 0, 1};
        show_face(fb, (const float(*)[3])top, 4, up, mat, FILL_GLINT);
    }
}

#define DIAL_SIDES 12

/* A dial: a short cylinder, a mark on its top turned `turn` degrees
 * clockwise (as seen from above). */
static void show_dial(uint8_t *fb, const struct fx_part *p, float r, float z0, float z1, int mat, float turn) {
    float foot[DIAL_SIDES][3], top[DIAL_SIDES][3], mid[3];
    for (int i = 0; i < DIAL_SIDES; i++) {
        const float a = (i + 0.5f) * (TWO_PI / DIAL_SIDES);
        part_point(foot[i], p, r * cosf(a), r * sinf(a), z0);
        part_point(top[i], p, 0.9f * r * cosf(a), 0.9f * r * sinf(a), z1);
    }
    part_point(mid, p, 0, 0, (z0 + z1) / 2);
    show_next();
    for (int i = 0; i < DIAL_SIDES; i++) {
        const int j = (i + 1) % DIAL_SIDES;
        float side[4][3], n[3];
        memcpy(side[0], foot[i], sizeof(side[0]));
        memcpy(side[1], foot[j], sizeof(side[0]));
        memcpy(side[2], top[j], sizeof(side[0]));
        memcpy(side[3], top[i], sizeof(side[0]));
        if (show_turned_away((const float(*)[3])side, mid)) {
            continue; /* as show_face would, before the normal's square root and divides */
        }
        show_normal((const float(*)[3])side, mid, n);
        show_face(fb, (const float(*)[3])side, 4, n, mat, FILL_SOLID);
    }
    static const float up[3] = {0, 0, 1};
    show_next();
    show_face(fb, (const float(*)[3])top, DIAL_SIDES, up, mat, FILL_GLINT);
    /* the mark: from the middle towards the back, turned (the right half is
     * mirrored, so it turns the other way there to turn the same way on it) */
    const float a = (p->kind & FX_PART_RIGHT ? -turn : turn) * (TWO_PI / 360), c = cosf(a), sn = sinf(a);
    static const float mark_uv[4][2] = {{-2.5f, -0.25f}, {2.5f, -0.25f}, {2.5f, -0.8f}, {-2.5f, -0.8f}};
    float mark[4][3];
    for (int i = 0; i < 4; i++) {
        const float u = mark_uv[i][0], v = mark_uv[i][1] * r;
        part_point(mark[i], p, u * c - v * sn, u * sn + v * c, z1);
    }
    show_face(fb, (const float(*)[3])mark, 4, up, !show_photo ? MAT_CASE : photo_dark_dials ? MAT_CAP : MAT_RUBBER,
              FILL_SOLID);
}

#define ROLLER_RIBS 8 /* ribs round the part of it that shows */
#define ROLLER_FROM (-0.25f * TWO_PI / 2) /* that part: from a little under its right side */
#define ROLLER_TO (1.25f * TWO_PI / 2)    /* over the top to a little under its left */

/* A roller: a cylinder lying along the part (front to back), standing well
 * out of the case, `half_len` from its middle to each end, ribbed along its
 * length; rolled `turn` degrees, the top going right (as seen from the
 * front), the way Typist draws it. `sink`: pressed down this far. */
static void show_roller(uint8_t *fb, const struct fx_part *p, float half_len, float r, int mat, float turn,
                        float sink) {
    const float z = SHOW_PCB + 0.75f * r - sink; /* its axis */
    /* where each strip starts round it (0 its right side, pi/2 its top): a
     * rib every so far, moved round by the turn (the right half is
     * mirrored, so it turns the other way there to roll the same way) */
    const float rib = (ROLLER_TO - ROLLER_FROM) / ROLLER_RIBS;
    const float roll = (p->kind & FX_PART_RIGHT ? turn : -turn) * (TWO_PI / 360);
    float at[ROLLER_RIBS + 3];
    int n = 0;
    at[n++] = ROLLER_FROM;
    for (float a = ROLLER_FROM + (roll - ROLLER_FROM) - floorf((roll - ROLLER_FROM) / rib) * rib;
         a < ROLLER_TO && n < ROLLER_RIBS + 2; a += rib) {
        if (a > at[n - 1] + 0.01f) {
            at[n++] = a;
        }
    }
    at[n++] = ROLLER_TO;

    float axis[3];
    part_point(axis, p, 0, 0, z);
    show_next();
    /* its ends (enough points round them for a smooth edge) */
    for (int end = 0; end < 2; end++) {
        float cap[17][3], nrm[3], tip[3];
        for (int k = 0; k < 17; k++) {
            const float a = ROLLER_FROM + k * (ROLLER_TO - ROLLER_FROM) / 16;
            part_point(cap[k], p, r * cosf(a), end ? half_len : -half_len, z + r * sinf(a));
        }
        part_point(tip, p, 0, end ? half_len : -half_len, z);
        for (int c = 0; c < 3; c++) {
            nrm[c] = tip[c] - axis[c];
        }
        norm3(nrm);
        show_face(fb, (const float(*)[3])cap, 17, nrm, mat == MAT_METAL ? MAT_METAL : MAT_RUBBER, FILL_SOLID);
    }
    for (int k = 0; k + 1 < n; k++) {
        float strip[4][3], nrm[3];
        part_point(strip[0], p, r * cosf(at[k]), -half_len, z + r * sinf(at[k]));
        part_point(strip[1], p, r * cosf(at[k]), half_len, z + r * sinf(at[k]));
        part_point(strip[2], p, r * cosf(at[k + 1]), half_len, z + r * sinf(at[k + 1]));
        part_point(strip[3], p, r * cosf(at[k + 1]), -half_len, z + r * sinf(at[k + 1]));
        show_normal((const float(*)[3])strip, axis, nrm);
        /* every other rib dark (but metal, all of it, its ribs in the light): which rib this strip's middle is in */
        const int which = (int)floorf(((at[k] + at[k + 1]) / 2 - roll) / rib);
        show_face(fb, (const float(*)[3])strip, 4, nrm, which & 1 && mat != MAT_METAL ? MAT_RUBBER : mat, FILL_SOLID);
    }
}

/* How far key `key` is down (quarter mm), and the colour it glows (not in
 * Showroom's photographic look: a pressed key just goes down). */
static float show_key_state(const struct fx_input *in, int key, int *mat) {
    const uint8_t heat = key < 64 ? show_heat[key] : 0;
    const bool held = key < 64 && (in->held >> key & 1);
    if (!show_photo) {
        *mat = heat > 170 || held ? MAT_HOT + 2 : heat > 100 ? MAT_HOT + 1 : heat > 30 ? MAT_HOT : *mat;
    }
    return held || heat > 200 ? show_press : 0;
}

/* A part's material, or on Board its half's when that isn't connected
 * (half_look). Not on Showroom: as the screensaver, the halves are mostly
 * asleep. */
static bool show_halves;
static int show_away(const struct fx_input *in, const struct fx_part *p, int mat) {
    const int look = show_halves ? half_look(in, (p->kind & FX_PART_RIGHT) != 0) : HALF_UP;
    return look == HALF_UP ? mat : MAT_AWAY + look - HALF_DROPPED;
}

/* Each key's switch stem under its cap: Showroom's, not Board's. Only
 * where it shows SHOW_STEM_PX pixels high or more: further off the cap
 * hides all but a sliver, and the stems were a sixth of the wide shot. */
static bool show_stems;
#define SHOW_STEM_PX 1.5f
/* Board's: keys knocked off (drawn elsewhere, a bare switch left in their
 * place), keys taken over (in metal), the cases' material, and whether the
 * halves are standing (as mechs: the keys' shadows left out) */
static uint64_t show_keys_off, show_keys_taken;
static int show_case_mat = MAT_CASE;
static bool show_upright;

/* A half's screen, part `p`, at height `z`: its edge, then the screen. */
static void show_screen(uint8_t *fb, const struct fx_part *p, float z) {
    static const int8_t corner[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    static const float up[3] = {0, 0, 1};
    const float hw = p->w / 2.0f, hh = p->h / 2.0f;
    float quad[4][3];
    for (int i = 0; i < 4; i++) {
        part_point(quad[i], p, corner[i][0] * (hw - 2), corner[i][1] * (hh - 2), z);
    }
    show_next();
    show_face(fb, (const float(*)[3])quad, 4, up, MAT_GLASS, FILL_SOLID);
    for (int i = 0; i < 4; i++) {
        part_point(quad[i], p, corner[i][0] * (hw - 8), corner[i][1] * (hh - 8), z);
    }
    show_face(fb, (const float(*)[3])quad, 4, up, MAT_SCREEN, FILL_GLINT);
}

/* Under a glass cover (show_glass), on half `side`: the controller, a
 * board where the screen is (on a half with none, where the other half's
 * is), and the screen on it. */
#define SHOW_CONTROLLER 4 /* the controller's height on the case */
static void show_under_glass(uint8_t *fb, int side) {
    for (int i = 0; i < shape->n_extras; i++) {
        struct fx_part p = shape->extras[i];
        if ((p.kind & FX_PART_KIND) != FX_PART_SCREEN) {
            continue;
        }
        const bool here = (p.kind & FX_PART_BOTH) || ((p.kind & FX_PART_RIGHT) != 0) == (side < 0);
        p.kind = (uint8_t)((p.kind & ~FX_PART_RIGHT) | (side < 0 ? FX_PART_RIGHT : 0));
        show_box(fb, &p, p.w / 2.0f + 10, p.h / 2.0f + 12, 1, SHOW_PCB, SHOW_PCB + SHOW_CONTROLLER, MAT_RUBBER, true);
        if (here) {
            show_screen(fb, &p, SHOW_PCB + SHOW_CONTROLLER + 0.5f);
        }
        return;
    }
}

/* Part `p` (key position `key`, or -1 for an extra). */
static void show_part(uint8_t *fb, const struct fx_input *in, const struct fx_part *p, int key) {
    const float hw = p->w / 2.0f, hh = p->h / 2.0f;
    switch (p->kind & FX_PART_KIND) {
    case FX_PART_KEY: {
        if (key >= 0 && key < 64 && (show_keys_taken >> key & 1)) {
            /* its cap gone: a chrome stem, a red core glowing in it */
            show_box(fb, p, hw - 10, hh - 10, 3, SHOW_PCB, SHOW_PCB + show_switch + 8, MAT_METAL, true);
            show_box(fb, p, hw - 20, hh - 20, 1, SHOW_PCB + show_switch + 8, SHOW_PCB + show_switch + 12, MAT_DIAL, true);
            break;
        }
        int mat = p->kind & FX_PART_EXTRA ? MAT_EXTRA : MAT_CAP;
        const float press = show_key_state(in, key, &mat);
        mat = show_away(in, p, mat);
        const float foot = SHOW_PCB + show_switch - press;
        if (show_stems) {
            float mid[3], c[3];
            part_point(mid, p, 0, 0, SHOW_PCB);
            to_cam(mid, c);
            if (show_switch * cam.focal >= SHOW_STEM_PX * c[2]) {
                show_box(fb, p, hw - 14, hh - 14, 0, SHOW_PCB, foot, MAT_RUBBER, false);
            } else {
                show_next(); /* its number, so the cap's is as it would be */
            }
        }
        show_box(fb, p, hw - 4, hh - 4, show_taper, foot, foot + show_cap, mat, true);
        break;
    }
    case FX_PART_DIAL:
    case FX_PART_ROLLER: {
        /* glowing when turned (a turn comes as a press) or pressed, a little
         * down while pressed, turned as its encoder is */
        /* in Showroom each its own material (the board's own colour, or as the keys) */
        const bool dial = (p->kind & FX_PART_KIND) == FX_PART_DIAL;
        int mat = !show_photo ? MAT_EXTRA : dial ? MAT_DIAL : MAT_METAL;
        show_key_state(in, key, &mat);
        mat = show_away(in, p, mat);
        const bool held = key >= 0 && key < 64 && (in->held >> key & 1);
        const int encoder = key >= 0 ? key_encoder(key) : -1;
        const float turn = encoder >= 0 ? knob_shown[encoder] : 0;
        if ((p->kind & FX_PART_KIND) == FX_PART_DIAL) {
            show_dial(fb, p, hw - 4 < SHOW_DIAL_R ? hw - 4 : SHOW_DIAL_R, SHOW_PCB, SHOW_PCB + 44 - (held ? show_press / 2 : 0), mat, turn);
        } else {
            show_roller(fb, p, hh - 3, hw - 1, mat, turn, held ? show_press / 2 : 0);
        }
        break;
    }
    case FX_PART_SCREEN:
        show_screen(fb, p, SHOW_PCB + (shape->cover ? SHOW_COVER : 0) + 0.5f);
        break;
    default:
        show_box(fb, p, hw, hh, 2, SHOW_PCB, SHOW_PCB + 12, MAT_RUBBER, true);
    }
}

/* Whether a ball (in the space being drawn) is wholly off the picture. */
static bool show_ball_off(const float *mid, float r) {
    float c[3];
    to_cam(mid, c);
    if (c[2] + r < SHOW_NEAR) {
        return true;
    }
    /* each side's plane through the camera: focal * x against half the width * depth */
    const float hw2 = FX_W * 0.5f, hh2 = FX_H * 0.5f, f = cam.focal;
    const float side_x = r * sqrtf(f * f + hw2 * hw2), side_y = r * sqrtf(f * f + hh2 * hh2);
    return f * c[0] - hw2 * c[2] > side_x || -f * c[0] - hw2 * c[2] > side_x || f * c[1] - hh2 * c[2] > side_y ||
           -f * c[1] - hh2 * c[2] > side_y;
}

/* Whether all of part `p` is off the picture: a ball round everything
 * show_part draws for it (keys, dials and rollers stand at most this far
 * above or below the case's top) is wholly past one of the picture's sides
 * or behind the near limit. Nothing it would draw could show. */
static bool show_part_off(const struct fx_part *p) {
    const float hw = p->w / 2.0f, hh = p->h / 2.0f, roller = 1.75f * hw + show_press;
    const float high = roller > 44 ? roller : 44;
    float mid[3];
    part_point(mid, p, 0, 0, SHOW_PCB);
    return show_ball_off(mid, sqrtf(hw * hw + hh * hh + high * high));
}

/* How many solids show_part numbers for part `p` (show_next), so one left
 * out still takes its numbers and those after it are as they would be. */
static int show_part_ids(const struct fx_part *p) {
    switch (p->kind & FX_PART_KIND) {
    case FX_PART_KEY:
        return show_stems ? 2 : 1; /* (a key taken over on Board: 2, but ids after it shifting doesn't matter there) */
    case FX_PART_DIAL:
        return 2;
    default:
        return 1;
    }
}

/* Half `side` (1 left, -1 right): the case, the cover, then its parts far to near. */
static void show_half(uint8_t *fb, const struct fx_input *in, int side) {
    show_extrude(fb, shape->outline, shape->n_outline, 0, SHOW_PCB, side, show_case_mat);
    const uint8_t top_id = show_id;
    if (shape->cover) {
        if (show_glass) {
            show_under_glass(fb, side);
        }
        show_extrude(fb, shape->cover, shape->n_cover, SHOW_PCB, SHOW_PCB + SHOW_COVER, side, MAT_COVER);
    }
    stage("CAS");

    struct fx_part parts[64];
    int16_t keys[64];
    float depth[64];
    int n = 0;
    for (int i = 0; i < shape->n_keys + shape->n_extras && n < 64; i++) {
        struct fx_part p = i < shape->n_keys ? shape->keys[i] : shape->extras[i - shape->n_keys];
        const bool right = p.kind & FX_PART_RIGHT;
        if (i >= shape->n_keys && side < 0 && (p.kind & FX_PART_BOTH)) {
            p.kind |= FX_PART_RIGHT; /* an extra on both halves: the right's */
        } else if (right != (side < 0)) {
            continue;
        }
        float mid[3], d[3];
        part_point(mid, &p, 0, 0, SHOW_PCB);
        for (int c = 0; c < 3; c++) {
            d[c] = mid[c] - cam.pos[c];
        }
        const float far = dot3(d, d);
        int j = n++;
        for (; j > 0 && depth[j - 1] < far; j--) {
            depth[j] = depth[j - 1];
            parts[j] = parts[j - 1];
            keys[j] = keys[j - 1];
        }
        depth[j] = far;
        parts[j] = p;
        keys[j] = (int16_t)(i < shape->n_keys ? i : -1);
    }

    /* each key's shadow on the case, then the parts */
    for (int i = 0; i < n && !show_upright; i++) {
        const struct fx_part *p = &parts[i];
        const int kind = p->kind & FX_PART_KIND;
        if ((kind != FX_PART_KEY && kind != FX_PART_DIAL) || (keys[i] >= 0 && keys[i] < 64 && (show_keys_off >> keys[i] & 1))) {
            continue;
        }
        static const int8_t corner[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
        const float r = p->w / 2.0f - 4, lift = kind == FX_PART_KEY ? show_switch + show_cap * 0.6f : 30;
        float quad[4][3];
        for (int c = 0; c < 4; c++) {
            float at[3];
            part_point(at, p, corner[c][0] * r, corner[c][1] * (p->h / 2.0f - 4), SHOW_PCB);
            quad[c][0] = at[0] - show_light[0] * lift / show_light[2];
            quad[c][1] = at[1] - show_light[1] * lift / show_light[2];
            quad[c][2] = SHOW_PCB;
        }
        show_shadow(fb, (const float(*)[3])quad, 4, FILL_TOP_SHADOW, top_id);
    }
    stage("SHD");
    for (int i = 0; i < n; i++) {
        if (show_glass && shape->cover && (parts[i].kind & FX_PART_KIND) == FX_PART_SCREEN) {
            continue; /* under the glass (show_under_glass) */
        }
        if (show_part_off(&parts[i])) {
            for (int k = show_part_ids(&parts[i]); k > 0; k--) {
                show_next();
            }
            continue;
        }
        if (keys[i] >= 0 && keys[i] < 64 && (show_keys_off >> keys[i] & 1)) {
            /* knocked off: its switch bare */
            const struct fx_part *p = &parts[i];
            show_box(fb, p, p->w / 2.0f - 14, p->h / 2.0f - 14, 2, SHOW_PCB, SHOW_PCB + show_switch + 4, MAT_RUBBER, true);
            continue;
        }
        show_part(fb, in, &parts[i], keys[i]);
    }
    stage("KEY");
}

/* The dongle's screen: its middle, and up it (it leans back). */
static void dongle_screen(float *mid, float *up) {
    const float slope = sqrtf(DONGLE_LEAN * DONGLE_LEAN + DONGLE_HIGH * DONGLE_HIGH);
    up[0] = 0;
    up[1] = DONGLE_LEAN / slope;
    up[2] = DONGLE_HIGH / slope;
    /* a little in front of the face */
    mid[0] = 0;
    mid[1] = DONGLE_FRONT + 0.55f * DONGLE_LEAN - 0.5f * up[2];
    mid[2] = 0.55f * DONGLE_HIGH + 0.5f * up[1];
}

/* The dongle's corners: x -, + by its side view's front foot, back foot,
 * back top, front top. */
static void dongle_corners(float (*out)[3]) {
    const float side[4][2] = {{DONGLE_FRONT, 0},
                              {DONGLE_FRONT + DONGLE_DEEP, 0},
                              {DONGLE_FRONT + DONGLE_DEEP, DONGLE_HIGH},
                              {DONGLE_FRONT + DONGLE_LEAN, DONGLE_HIGH}};
    for (int i = 0; i < 8; i++) {
        out[i][0] = i < 4 ? -DONGLE_WIDE / 2 : DONGLE_WIDE / 2;
        out[i][1] = side[i % 4][0];
        out[i][2] = side[i % 4][1];
    }
}

/* The dongle: its case, and its screen. */
static void show_dongle(uint8_t *fb) {
    float c[8][3], mid[3] = {0, DONGLE_FRONT + DONGLE_DEEP / 2, DONGLE_HIGH / 2};
    dongle_corners(c);
    show_next();
    for (int s = 0; s < 2; s++) {
        const float n[3] = {s ? 1.0f : -1.0f, 0, 0};
        const float(*face)[3] = (const float(*)[3])c[s * 4];
        show_face(fb, face, 4, n, MAT_DONGLE, FILL_SOLID);
    }
    for (int i = 1; i < 4; i++) { /* not its foot */
        const int j = (i + 1) % 4;
        float face[4][3], n[3];
        memcpy(face[0], c[i], sizeof(face[0]));
        memcpy(face[1], c[4 + i], sizeof(face[0]));
        memcpy(face[2], c[4 + j], sizeof(face[0]));
        memcpy(face[3], c[j], sizeof(face[0]));
        show_normal((const float(*)[3])face, mid, n);
        show_face(fb, (const float(*)[3])face, 4, n, MAT_DONGLE, i == 2 ? FILL_GLINT : FILL_SOLID);
    }

    float at[3], up[3], screen[4][3];
    dongle_screen(at, up);
    const float n[3] = {0, -up[2], up[1]};
    for (int i = 0; i < 4; i++) {
        const float across = (i == 1 || i == 2 ? 0.5f : -0.5f) * DONGLE_SCREEN_W;
        const float high = (i < 2 ? 0.5f : -0.5f) * DONGLE_SCREEN_H;
        for (int k = 0; k < 3; k++) {
            screen[i][k] = at[k] + up[k] * high + (k == 0 ? across : 0);
        }
    }
    show_next();
    if (show_photo) {
        /* Showroom: static, lit from within, its scanlines as many as show
         * (STATIC_LINE_PX each, from how tall the screen is on the picture) */
        static_id = show_id;
        for (int k = 0; k < 3; k++) {
            show_scr_o[k] = screen[0][k];
            show_scr_y[k] = screen[3][k] - screen[0][k];
            show_scr_n[k] = n[k];
        }
        float top[3], bottom[3], ends[2][3];
        for (int k = 0; k < 3; k++) {
            ends[0][k] = (screen[0][k] + screen[1][k]) * 0.5f;
            ends[1][k] = (screen[2][k] + screen[3][k]) * 0.5f;
        }
        to_cam(ends[0], top);
        to_cam(ends[1], bottom);
        float tall = 0;
        if (top[2] > SHOW_NEAR && bottom[2] > SHOW_NEAR) {
            const float dx = top[0] / top[2] - bottom[0] / bottom[2], dy = top[1] / top[2] - bottom[1] / bottom[2];
            tall = sqrtf(dx * dx + dy * dy) * cam.focal;
        }
        static_lines = STATIC_LINES_MOST;
        while (static_lines >= STATIC_LINES_LEAST && tall < static_lines * STATIC_LINE_PX) {
            static_lines /= 2;
        }
        static_lines = static_lines >= STATIC_LINES_LEAST ? static_lines : 0;
        static_dark = static_lines && tall > static_lines * 6 ? 9 : 4; /* bands, flying in between them */
        show_face(fb, (const float(*)[3])screen, 4, n, MAT_GLASS, FILL_STATIC);
    } else if (show_live) {
        /* showing the last frame: the corners are top left, top right, bottom right, bottom left */
        for (int k = 0; k < 3; k++) {
            show_scr_o[k] = screen[0][k];
            show_scr_x[k] = screen[1][k] - screen[0][k];
            show_scr_y[k] = screen[3][k] - screen[0][k];
            show_scr_n[k] = n[k];
        }
        show_screen_id = show_id;
        show_hot |= OWN(board_own)->thumb_hot;
        show_face(fb, (const float(*)[3])screen, 4, n, -1, FILL_SOLID);
    } else {
        show_face(fb, (const float(*)[3])screen, 4, n, MAT_GLASS, FILL_GLINT);
    }
}

/* The shadows on the desk: the dongle's, and each half's. */
static void show_desk_shadows(uint8_t *fb) {
    /* the dongle's: round its foot and where its top falls */
    float c[8][3], pts[16][3], hull[17][3];
    dongle_corners(c);
    for (int i = 0; i < 8; i++) {
        show_on_desk(c[i], pts[i]);
        memcpy(pts[8 + i], c[i], sizeof(pts[0]));
        pts[8 + i][2] = 0;
    }
    /* sorted by x then y, and wrapped (Andrew's monotone chain) */
    for (int i = 1; i < 16; i++) {
        float p[3];
        memcpy(p, pts[i], sizeof(p));
        int j = i;
        for (; j > 0 && (pts[j - 1][0] > p[0] || (pts[j - 1][0] == p[0] && pts[j - 1][1] > p[1])); j--) {
            memcpy(pts[j], pts[j - 1], sizeof(p));
        }
        memcpy(pts[j], p, sizeof(p));
    }
    int h = 0;
    for (int pass = 0; pass < 2; pass++) {
        const int start = h;
        for (int k = 0; k < 16; k++) {
            const float *p = pts[pass ? 15 - k : k];
            while (h >= start + 2 && (hull[h - 1][0] - hull[h - 2][0]) * (p[1] - hull[h - 2][1]) -
                                             (hull[h - 1][1] - hull[h - 2][1]) * (p[0] - hull[h - 2][0]) <= 0) {
                h--;
            }
            memcpy(hull[h++], p, sizeof(hull[0]));
        }
        h--;
    }
    show_shadow(fb, (const float(*)[3])hull, h, FILL_FLOOR_SHADOW, 0);

    /* a half's: as far as its keycaps' shadows reach (its foot's own shadow is
     * always under the case, which covers its foot) */
    const float lift = SHOW_PCB + show_switch + show_cap * 0.7f;
    for (int side = -1; side <= 1; side += 2) {
        static float outline[SHOW_PTS][3];
        const int n = shape->n_outline > SHOW_PTS ? SHOW_PTS : shape->n_outline;
        for (int i = 0; i < n; i++) {
            show_point(outline[i], shape->outline[2 * i], shape->outline[2 * i + 1], 0, side);
        }
        for (int i = 0; i < n; i++) {
            outline[i][0] -= show_light[0] * lift / show_light[2];
            outline[i][1] -= show_light[1] * lift / show_light[2];
        }
        show_shadow(fb, (const float(*)[3])outline, n, FILL_FLOOR_SHADOW, 0);
    }
}

/* Row `y` of the backdrop: dark, and lighter where the spotlight falls,
 * dithered; `across` is the light's fall-off by how far from the middle
 * column, the same both sides. */
static void show_backdrop_row(int y, const float *across, uint8_t *row) {
    static const uint8_t bayer[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
    const float dy = (y - FX_H * 0.62f) / (FX_H * 0.62f), down = dy * dy;
    /* this row's light in 16ths of a tone, then its tones dithered */
    int16_t light[FX_W / 2 + 1];
    for (int k = 0; k <= FX_W / 2; k++) {
        const float v = 1 - (across[k] + down);
        light[k] = (int16_t)((v < 0 ? 0 : v * v) * (SHOW_BG_N - 1) * 16);
    }
    const uint8_t *const dither = bayer + (y & 3) * 4;
    for (int x = 0; x < FX_W / 2; x++) {
        row[x] = (uint8_t)(SHOW_BG + ((light[FX_W / 2 - x] + dither[x & 3]) >> 4));
        row[FX_W / 2 + x] = (uint8_t)(SHOW_BG + ((light[x] + dither[(FX_W / 2 + x) & 3]) >> 4));
    }
}

/* The backdrop, drawn after the solids, only where none is. It is the same
 * picture every frame, so it is worked out once into the spare memory if
 * there is some (fx_set_spare: ~6 ms a frame in the emulator to ~1),
 * else row by row each frame. */
static void show_backdrop(uint8_t *fb) {
    float across[FX_W / 2 + 1];
    if (!spare || !spare_backdrop) {
        for (int k = 0; k <= FX_W / 2; k++) {
            const float dx = k / (FX_W * 0.7f);
            across[k] = dx * dx;
        }
    }
    if (spare && !spare_backdrop) {
        for (int y = 0; y < FX_H; y++) {
            show_backdrop_row(y, across, spare + y * FX_W);
        }
        spare_backdrop = true;
    }
    uint32_t tones[FX_W / 4];
    for (int y = 0; y < FX_H; y++) {
        const uint32_t *const ids = (const uint32_t *)(canvas + y * FX_W);
        const uint32_t *row = spare ? (const uint32_t *)(spare + y * FX_W) : tones;
        if (!spare) {
            show_backdrop_row(y, across, (uint8_t *)tones);
        }
        /* where no solid is: four at a time where there are none */
        uint32_t *const f = (uint32_t *)(fb + y * FX_W);
        for (int w = 0; w < FX_W / 4; w++) {
            const uint32_t id = ids[w];
            if (!id) {
                f[w] = row[w];
            } else if (HAS_ZERO_BYTE(id)) {
                /* 0xff in each byte with no solid */
                const uint32_t empty = (((((id & 0x7f7f7f7fu) + 0x7f7f7f7fu) | id) & 0x80808080u) ^ 0x80808080u) >> 7;
                const uint32_t mask = empty * 0xffu;
                f[w] = (f[w] & ~mask) | (row[w] & mask);
            }
        }
    }
}

static float hashf(int x, int y);

/* The wall goes up in front of the camera as it is now, `dist` from its target. */
static void wall_build(float dist) {
    memcpy(wall_pos, cam.pos, sizeof(wall_pos));
    memcpy(wall_r, cam.r, sizeof(wall_r));
    memcpy(wall_u, cam.u, sizeof(wall_u));
    memcpy(wall_f, cam.f, sizeof(wall_f));
    wall_focal = cam.focal;
    wall_d = TILE_DEPTH * dist;
}

/* When tile `i` comes loose, 0..1 through the way in: a sweep from the top
 * left, ragged. */
static float tile_loose_at(int i) {
    const float sweep = 0.6f * (i % TILE_COLS) / (TILE_COLS - 1) + 0.4f * (i / TILE_COLS) / (TILE_ROWS - 1);
    return 0.06f + 0.62f * (0.85f * sweep + 0.15f * hashf(i, 1));
}

/* Where tile `i` is `secs` after it came loose (up to 0: in the wall): its
 * middle, along its top and down its side (its whole width and height), and
 * its face's normal. */
static void tile_place(int i, float secs, float *mid, float *ax, float *ay, float *n) {
    const float k = wall_d / wall_focal;
    const float cx = ((i % TILE_COLS + 0.5f) * TILE_W - FX_W / 2) * k;
    const float cy = -((i / TILE_COLS + 0.5f) * TILE_H - FX_H / 2) * k;
    for (int c = 0; c < 3; c++) {
        mid[c] = wall_pos[c] + wall_r[c] * cx + wall_u[c] * cy + wall_f[c] * wall_d;
        ax[c] = wall_r[c] * TILE_W * k;
        ay[c] = -wall_u[c] * TILE_H * k;
        n[c] = -wall_f[c];
    }
    if (secs <= 0) {
        return;
    }
    /* thrown a little towards the camera and up, then falling; tipping
     * forward over its top, with some twist */
    const float toward = 50 + 90 * hashf(i, 2), aside = (hashf(i, 3) - 0.5f) * 70, up = 30 + 60 * hashf(i, 4);
    for (int c = 0; c < 3; c++) {
        mid[c] += (-wall_f[c] * toward + wall_r[c] * aside) * secs;
    }
    mid[2] += up * secs - 0.5f * TILE_FALL * secs * secs;
    float axis[3];
    for (int c = 0; c < 3; c++) {
        axis[c] = wall_r[c] + wall_u[c] * (hashf(i, 5) - 0.5f) * 0.9f + wall_f[c] * (hashf(i, 6) - 0.5f) * 0.9f;
    }
    norm3(axis);
    const float turn = (1.4f + 1.8f * hashf(i, 7)) * secs, co = cosf(turn), si = sinf(turn);
    float *const vs[3] = {ax, ay, n};
    for (int v = 0; v < 3; v++) { /* Rodrigues: about `axis` by `turn` */
        float x[3];
        const float along = dot3(axis, vs[v]);
        cross3(axis, vs[v], x);
        for (int c = 0; c < 3; c++) {
            vs[v][c] = vs[v][c] * co + x[c] * si + axis[c] * along * (1 - co);
        }
    }
}

/* A tile's face (`out` > 0) or back, its corners clockwise from top left. */
static void tile_face(const float *mid, const float *ax, const float *ay, const float *n, float out,
                      float (*face)[3]) {
    for (int c = 0; c < 3; c++) {
        const float at = mid[c] + n[c] * out;
        face[0][c] = at - ax[c] / 2 - ay[c] / 2;
        face[1][c] = at + ax[c] / 2 - ay[c] / 2;
        face[2][c] = at + ax[c] / 2 + ay[c] / 2;
        face[3][c] = at - ax[c] / 2 + ay[c] / 2;
    }
}

/* A tile's face as the picture's part from (x0, y0), w by h, seen from
 * the camera: its top left corner `o`, along its top `ax` and down its side
 * `ay`, in the camera's space. */
static void tile_map(struct wall_tile *t, const float *o, const float *ax, const float *ay, float x0, float y0,
                     float w, float h) {
    float n[3]; /* towards the camera */
    cross3(ax, ay, n);
    /* the ray through (x, y) is r = (x X + X0, y Y + Y0, 1), meeting the face
     * at (o.n / r.n) r: its column is x0 + w ((o.n) (r.ax) / (r.n) - o.ax) / (ax.ax),
     * r.U / r.n for U below, and its row the same */
    const float on = dot3(o, n), ku = w / dot3(ax, ax), kv = h / dot3(ay, ay);
    const float bu = x0 - dot3(o, ax) * ku, bv = y0 - dot3(o, ay) * kv;
    const float X = 1 / cam.focal, X0 = (0.5f - FX_W / 2) / cam.focal, Y = -1 / cam.focal,
                Y0 = (FX_H / 2 - 0.5f) / cam.focal;
    float U[3], V[3];
    for (int c = 0; c < 3; c++) {
        U[c] = on * ku * ax[c] + bu * n[c];
        V[c] = on * kv * ay[c] + bv * n[c];
    }
    const float *const in[3] = {U, V, n};
    float *const out[3] = {t->u, t->v, t->d};
    for (int k = 0; k < 3; k++) {
        out[k][0] = in[k][0] * X0 + in[k][1] * Y0 + in[k][2];
        out[k][1] = in[k][0] * X;
        out[k][2] = in[k][1] * Y;
    }
}

/* The wall, `t` through the way in: what is left of it, then each loose
 * tile, far to near. */
static void show_wall(uint8_t *fb, float t) {
    const float secs_in = FX_SAVER_IN_MS / 1000.0f;
    uint8_t order[TILES];
    float depth[TILES];
    int n = 0;

    show_next();
    wall_id = show_id;
    {
        float mid[3], ax[3], ay[3], nn[3], quad[4][3];
        const float *basis[3] = {cam.r, cam.u, cam.f};
        float o[3], x[3], y[3];
        tile_place(0, 0, mid, ax, ay, nn);
        tile_face(mid, ax, ay, nn, 0, quad);
        to_cam(quad[0], o);
        for (int c = 0; c < 3; c++) {
            x[c] = dot3(ax, basis[c]) * TILE_COLS;
            y[c] = dot3(ay, basis[c]) * TILE_ROWS;
        }
        tile_map(&wall_now, o, x, y, 0, 0, FX_W, FX_H);
        wall_now.shade = 255;
    }
    for (int i = 0; i < TILES; i++) {
        float mid[3], ax[3], ay[3], nn[3];
        if (t > tile_loose_at(i)) {
            tile_place(i, (t - tile_loose_at(i)) * secs_in, mid, ax, ay, nn);
            const float d[3] = {mid[0] - cam.pos[0], mid[1] - cam.pos[1], mid[2] - cam.pos[2]};
            const float far = dot3(d, cam.f);
            int j = n++;
            for (; j > 0 && depth[j - 1] < far; j--) {
                depth[j] = depth[j - 1];
                order[j] = order[j - 1];
            }
            depth[j] = far;
            order[j] = (uint8_t)i;
        }
    }
    /* what still stands, a face for each run of tiles along a row: each
     * face drawn costs more to set up than its pixels */
    for (int i = 0; i < TILES; i++) {
        if (t > tile_loose_at(i)) {
            continue;
        }
        int last = i;
        while ((last + 1) % TILE_COLS && t <= tile_loose_at(last + 1)) {
            last++;
        }
        float mid[3], ax[3], ay[3], nn[3], first_face[4][3], last_face[4][3];
        tile_place(i, 0, mid, ax, ay, nn);
        tile_face(mid, ax, ay, nn, 0, first_face);
        tile_place(last, 0, mid, ax, ay, nn);
        tile_face(mid, ax, ay, nn, 0, last_face);
        memcpy(first_face[1], last_face[1], sizeof(first_face[1]));
        memcpy(first_face[2], last_face[2], sizeof(first_face[2]));
        show_face(fb, (const float(*)[3])first_face, 4, nn, -1, FILL_SOLID);
        i = last;
    }

    n_loose = 0;
    loose_from_id = (uint8_t)(show_id + 1);
    for (int k = 0; k < n && show_id < 255; k++) {
        const int i = order[k];
        const float secs = (t - tile_loose_at(i)) * secs_in;
        float mid[3], ax[3], ay[3], nn[3], face[4][3], back[4][3];
        tile_place(i, secs, mid, ax, ay, nn);
        /* one fallen out of the picture needn't be set up */
        float at[3];
        to_cam(mid, at);
        const float reach = 0.5f * (sqrtf(dot3(ax, ax)) + sqrtf(dot3(ay, ay))) + TILE_THICK;
        if (at[2] > SHOW_NEAR + reach && (fabsf(at[0]) - reach) * cam.focal > at[2] * (FX_W / 2) + 1) {
            continue;
        }
        if (at[2] > SHOW_NEAR + reach && (fabsf(at[1]) - reach) * cam.focal > at[2] * (FX_H / 2) + 1) {
            continue;
        }
        tile_face(mid, ax, ay, nn, TILE_THICK / 2, face);
        tile_face(mid, ax, ay, nn, -TILE_THICK / 2, back);
        show_next();
        const float behind[3] = {-nn[0], -nn[1], -nn[2]};
        show_face(fb, (const float(*)[3])back, 4, behind, MAT_DONGLE, FILL_SOLID);
        for (int e = 0; e < 4; e++) {
            float edge[4][3], en[3];
            memcpy(edge[0], face[e], sizeof(edge[0]));
            memcpy(edge[1], face[(e + 1) % 4], sizeof(edge[0]));
            memcpy(edge[2], back[(e + 1) % 4], sizeof(edge[0]));
            memcpy(edge[3], back[e], sizeof(edge[0]));
            show_normal((const float(*)[3])edge, mid, en);
            show_face(fb, (const float(*)[3])edge, 4, en, MAT_RUBBER, FILL_SOLID);
        }
        show_face(fb, (const float(*)[3])face, 4, nn, -1, FILL_SOLID);

        /* where the picture on it is, for fx_transition_row; and how lit,
         * taking the light's bands over its first moments loose */
        const float *basis[3] = {cam.r, cam.u, cam.f};
        float o[3], x[3], y[3];
        to_cam(face[0], o);
        for (int c = 0; c < 3; c++) {
            x[c] = dot3(ax, basis[c]);
            y[c] = dot3(ay, basis[c]);
        }
        tile_map(&loose[n_loose], o, x, y, i % TILE_COLS * TILE_W, i / TILE_COLS * TILE_H, TILE_W, TILE_H);
        float view[3] = {cam.pos[0] - mid[0], cam.pos[1] - mid[1], cam.pos[2] - mid[2]};
        norm3(view);
        const int band = show_band(nn, view);
        const float lit = band == BAND_DARK ? 0.5f : band == BAND_MID ? 0.78f : 1;
        loose[n_loose].shade = (uint8_t)(255 * (1 - (1 - lit) * clampf(secs * 1.5f, 0, 1)));
        n_loose++;
    }
}

/* A line round each solid: on its pixels next to one drawn before it (or
 * to the backdrop). */
static void show_ink(uint8_t *fb) {
    for (int y = 0; y < FX_H; y++) {
        uint8_t *const f = fb + y * FX_W;
        const uint8_t *const c = canvas + y * FX_W;
        const int up = y > 0 ? -FX_W : 0, down = y < FX_H - 1 ? FX_W : 0;
        /* four at a time (rows start 4-byte aligned): none where there is no
         * solid, or inside one with the same solid all round */
        for (int x = 0; x < FX_W; x += 4) {
            const uint32_t ids = *(const uint32_t *)(c + x);
            if (!ids) {
                continue;
            }
            if (x > 0 && x + 4 < FX_W && ids == (ids & 0xff) * 0x01010101u &&
                ids == *(const uint32_t *)(c + x + up) && ids == *(const uint32_t *)(c + x + down) &&
                c[x - 1] == (uint8_t)ids && c[x + 4] == (uint8_t)ids) {
                continue;
            }
            for (int k = x; k < x + 4; k++) {
                const uint8_t id = c[k];
                if (id && ((k > 0 && c[k - 1] < id) || (k < FX_W - 1 && c[k + 1] < id) || c[k + up] < id ||
                           c[k + down] < id)) {
                    f[k] = SHOW_INK;
                }
            }
        }
    }
}

/* A tone darker by `by`, within its graded run (other colours as they are). */
static inline uint8_t photo_darker(uint8_t color, unsigned by) {
    const unsigned c = color - SHOW_PHOTO;
    if (c >= PHOTO_END - SHOW_PHOTO) {
        return color;
    }
    const unsigned from = photo_run_from(c);
    return (uint8_t)(SHOW_PHOTO + (c >= from + by ? c - by : from));
}

/* Graded, in place of show_ink's lines: a solid's pixels next to one drawn
 * after it (in front) darker, the gap's shadow round each key, and next to
 * the backdrop a little darker. A solid's own edge against one behind is
 * left clean: darkened (to build 478) it ringed each small key in the
 * case's grey and the wide shots read blurry. And where a solid's
 * faces meet (its tone jumps PHOTO_CREASE or more from a neighbour's in
 * the same solid), the lighter side a stop lighter: the lamp catching the
 * rounded edge, as on a keycap's top. Compared on the tones as drawn, in
 * the keycaps' and body's runs only (the screens are small). */
#define PHOTO_CREASE 3
/* Whether any of four bytes in a and b differ by PHOTO_CREASE or more
 * (now and then by less: then the pixels are looked at one by one). */
static inline bool photo_jump(uint32_t a, uint32_t b) {
    const uint32_t h = 0x80808080u;
    uint32_t d = ((a | h) - (b & ~h)) ^ ((a ^ ~b) & h);       /* a - b in each byte */
    d = ((d & ~h) + 0x01010101u * (PHOTO_CREASE - 1)) ^ (d & h); /* + 2: within -2..2 is 0..4 */
    return (((d + 0x01010101u * (127 - 2 * (PHOTO_CREASE - 1))) | d) & h) != 0; /* any over 4 */
}

static void photo_edges(uint8_t *fb) {
    for (int y = 0; y < FX_H; y++) {
        uint8_t *const f = fb + y * FX_W;
        const uint8_t *const c = canvas + y * FX_W;
        const uint8_t *const below = y < FX_H - 1 ? f + FX_W : f;
        const int up = y > 0 ? -FX_W : 0, down = y < FX_H - 1 ? FX_W : 0;
        uint8_t left = f[0];
        for (int x = 0; x < FX_W; x += 4) {
            const uint32_t ids = *(const uint32_t *)(c + x);
            const uint32_t tones = *(const uint32_t *)(f + x);
            if (!ids) {
                left = f[x + 3];
                continue;
            }
            /* inside one solid, with no tone jumping: nothing to do */
            if (x > 0 && x + 4 < FX_W && ids == (ids & 0xff) * 0x01010101u &&
                ids == *(const uint32_t *)(c + x + up) && ids == *(const uint32_t *)(c + x + down) &&
                c[x - 1] == (uint8_t)ids && c[x + 4] == (uint8_t)ids &&
                !photo_jump(tones, *(const uint32_t *)(below + x)) &&
                !photo_jump(tones, tones << 8 | left) && !photo_jump(tones, tones >> 8 | (uint32_t)f[x + 4] << 24)) {
                left = f[x + 3];
                continue;
            }
            for (int k = x; k < x + 4; k++) {
                const uint8_t id = c[k], was = f[k];
                const uint8_t right = k < FX_W - 1 ? f[k + 1] : was;
                const uint8_t before_left = left;
                left = was;
                if (!id || id == static_id) {
                    continue;
                }
                /* next to a solid in front, two stops darker (the gap's
                 * shadow, round each key); against the backdrop a stop */
                const uint8_t l = k > 0 ? c[k - 1] : id, r = k < FX_W - 1 ? c[k + 1] : id;
                const uint8_t cu = c[k + up], cd = c[k + down];
                const uint8_t lo_lr = l < r ? l : r, lo_ud = cu < cd ? cu : cd;
                const uint8_t hi_lr = l > r ? l : r, hi_ud = cu > cd ? cu : cd;
                if ((hi_lr > hi_ud ? hi_lr : hi_ud) > id) {
                    f[k] = photo_darker(was, PHOTO_STEPS * 2);
                    continue;
                }
                if (!(lo_lr < lo_ud ? lo_lr : lo_ud)) {
                    f[k] = photo_darker(was, PHOTO_STEPS);
                    continue;
                }
                const unsigned t = (unsigned)(was - SHOW_PHOTO), from = t < PHOTO_GREY_N ? 0 : PHOTO_GREY_N;
                if (t < from + PHOTO_CREASE || t >= 2 * PHOTO_GREY_N) {
                    continue;
                }
                /* the darkest neighbour of this solid in the grey run, beside or below
                 * (the one above may be darker already: its edge) */
                unsigned least = t, o;
#define CREASE_NEAR(tone, nid)                                                                                   \
    o = (unsigned)((tone) - SHOW_PHOTO);                                                                         \
    least = (nid) == id && o < least && o >= from ? o : least
                CREASE_NEAR(before_left, l);
                CREASE_NEAR(right, r);
                CREASE_NEAR(below[k], c[k + down]);
#undef CREASE_NEAR
                if (t - least >= PHOTO_CREASE) {
                    const unsigned top = from + PHOTO_GREY_N - 1;
                    f[k] = (uint8_t)(SHOW_PHOTO + (t + PHOTO_STEPS < top ? t + PHOTO_STEPS : top));
                }
            }
        }
    }
}

/*
 * The shots, cut from one to the next, each SHOW_SHOT long: the camera
 * moving from `from` to `to`, each the target (across in half-widths from
 * the middle, back from the board's front edge in its depths, up), then
 * yaw and pitch in degrees and the distance in half-widths. The last ends
 * where the first starts, and the way in ends there too.
 */
enum { SHOW_AT_BOARD, SHOW_AT_AIM };
enum { CAPTION_NONE, CAPTION_NAME, CAPTION_KEYS, CAPTION_ENCODERS };
static const struct {
    float from[6], to[6];
    float focal;
    uint8_t at, caption;
} show_shots[] = {
    /* the hero: all of it, turning slowly */
    {{0, 0.45f, 20, -28, 30, 2.6f}, {0, 0.45f, 20, -8, 24, 2.35f}, 150, SHOW_AT_BOARD, CAPTION_NAME},
    /* low along the left half's keys */
    {{-0.8f, 0.45f, 40, -62, 13, 1.15f}, {-0.3f, 0.55f, 40, -48, 17, 1.05f}, 120, SHOW_AT_BOARD, CAPTION_NONE},
    /* from above, turning */
    {{0, 0.5f, 0, 18, 64, 2.7f}, {0, 0.5f, 0, -14, 74, 2.4f}, 150, SHOW_AT_BOARD, CAPTION_KEYS},
    /* close on the right thumb's dial (or roller, or key) */
    {{0, 0, 10, 30, 36, 0.75f}, {0, 0, 10, 58, 28, 0.6f}, 120, SHOW_AT_AIM, CAPTION_ENCODERS},
    /* the right half, pulling back to all of it */
    {{0.55f, 0.4f, 30, 52, 44, 0.95f}, {0, 0.45f, 20, -28, 30, 2.6f}, 150, SHOW_AT_BOARD, CAPTION_NONE},
};
#define SHOW_SHOTS ((int)(sizeof(show_shots) / sizeof(show_shots[0])))

static char show_captions[4][24];

/* A shot's camera, `u` 0..1 through it: target, yaw, pitch, distance (quarter mm). */
static void shot_camera(int shot, float u, float *target, float *view) {
    const float *a = show_shots[shot].from, *b = show_shots[shot].to;
    const float half = show_bw + show_gap;
    float k[6];
    for (int i = 0; i < 6; i++) {
        k[i] = a[i] + (b[i] - a[i]) * u;
    }
    if (show_shots[shot].at == SHOW_AT_AIM) {
        target[0] = show_aim[0] + k[0];
        target[1] = show_aim[1] + k[1];
        target[2] = show_aim[2] + k[2];
    } else {
        target[0] = k[0] * half;
        target[1] = -show_bd + k[1] * show_bd;
        target[2] = k[2];
    }
    view[0] = k[3];
    view[1] = k[4];
    view[2] = k[5] * half;
}

/* The board's own colour for material `mat` in Showroom (showroom_looks), or NULL. */
static const struct color *photo_own(int mat) {
    const struct color *c = &showroom_looks[shape - fx_boards].mat[mat];
    return c->r || c->g || c->b ? c : NULL;
}

/* A material's colour as light, 0..1 a channel (sRGB taken as gamma 2): the
 * board's own, else the usual; the extra keys, and rollers and dials
 * without their own, as the keycaps. */
static void photo_linear(int mat, float *out) {
    if (!photo_own(mat) && (mat == MAT_EXTRA || mat == MAT_METAL || mat == MAT_DIAL)) {
        mat = MAT_CAP;
    }
    const struct color c = photo_own(mat) ? *photo_own(mat) : showroom_materials[mat][BAND_LIT];
    out[0] = (c.r / 255.0f) * (c.r / 255.0f);
    out[1] = (c.g / 255.0f) * (c.g / 255.0f);
    out[2] = (c.b / 255.0f) * (c.b / 255.0f);
}

/* The graded runs: tone k of a run is its colour in light lowest *
 * 2^(k / PHOTO_STEPS), exposed as film is (rolling off into white); and each
 * material's run (photo_run) and place on it (photo_off). The keycaps' run
 * is their colour; the body's is the case's hue, as light as the keycaps
 * (so a dark case still has its highlights), the others greys on it. The
 * extra keys are the keycaps' colour, and rollers and dials too unless the
 * board has their own (amber, as the README's pictures mark them, was out
 * of place). */
static void photo_palette(uint16_t *palette) {
    const struct { int at, n, mat; float top; } runs[] = {
        {SHOW_PHOTO, PHOTO_GREY_N, MAT_CAP, 2.2f},
        {PHOTO_BODY, PHOTO_GREY_N, MAT_CASE, 2.2f},
        {PHOTO_SCREEN, PHOTO_HUE_N, MAT_SCREEN, 2.0f},
    };
    float lowest[3], run_y[3];
    for (int r = 0; r < 3; r++) {
        float hue[3];
        photo_linear(runs[r].mat, hue);
        run_y[r] = 0.2f * hue[0] + 0.7f * hue[1] + 0.1f * hue[2];
        if (r == 1) {
            for (int i = 0; i < 3; i++) {
                hue[i] *= run_y[0] / (run_y[1] + 1e-6f);
            }
            run_y[1] = run_y[0];
        }
        lowest[r] = runs[r].top / exp2f((runs[r].n - 1) / (float)PHOTO_STEPS);
        for (int k = 0; k < runs[r].n; k++) {
            const float light = lowest[r] * exp2f(k / (float)PHOTO_STEPS);
            uint8_t rgb[3];
            for (int i = 0; i < 3; i++) {
                rgb[i] = (uint8_t)(255 * powf(1 - expf(-0.9f * hue[i] * light), 1 / 2.2f) + 0.5f);
            }
            palette[runs[r].at + k] = color565((struct color){rgb[0], rgb[1], rgb[2]});
        }
    }
    for (int m = 0; m < MAT_HOT; m++) {
        const bool as_keys = m == MAT_CAP || m == MAT_EXTRA || ((m == MAT_METAL || m == MAT_DIAL) && !photo_own(m));
        const int r = as_keys ? 0 : m == MAT_SCREEN ? 2 : 1;
        float c[3];
        photo_linear(m, c);
        if (m == MAT_DIAL) {
            photo_dark_dials = 0.2f * c[0] + 0.7f * c[1] + 0.1f * c[2] < 0.1f;
        }
        photo_shine[m].squarings = photo_gloss[m].squarings;
        photo_shine[m].strength = photo_gloss[m].strength;
        if (m == MAT_CASE && showroom_looks[shape - fx_boards].case_shine > 0) {
            photo_shine[m].squarings = showroom_looks[shape - fx_boards].case_squarings;
            photo_shine[m].strength = showroom_looks[shape - fx_boards].case_shine;
        }
        /* on its own hue's run, the run's colour; on a shared one, its own lightness on it */
        const float albedo = r == 2 ? 1 : (0.2f * c[0] + 0.7f * c[1] + 0.1f * c[2]) / run_y[r];
        photo_run[m] = (uint8_t)runs[r].at;
        photo_off[m] = PHOTO_STEPS * log2f(PHOTO_EXPOSURE * (m == MAT_COVER && show_glass ? PHOTO_GLASS_ALBEDO : albedo) /
                                           lowest[r]);
    }
}

static void showroom_start(uint16_t *palette) {
    show_keys_off = show_keys_taken = 0; /* Board's */
    show_case_mat = MAT_CASE;
    show_upright = false;
    show_dim = 0;
    show_halves = false;
    show_toned = false;
    show_photo = true;
    show_glass = true;
    const bool choc = showroom_looks[shape - fx_boards].choc;
    show_switch = choc ? 4 : 10;
    show_cap = choc ? 12 : 22;
    show_taper = choc ? 3 : 9;
    show_press = choc ? 6 : 8;
    static_level = static_target = 14;
    static_hold = static_stutter = 0;
    show_close = true;
    show_stems = true;
    knobs_start();
    for (int i = 0; i < SHOW_BG_N; i++) {
        const int k = i * 256 / (SHOW_BG_N - 1);
        palette[SHOW_BG + i] = color565(mix(showroom_backdrop[0], showroom_backdrop[1], k));
        palette[SHOW_SHADOWED + i] = color565(mix(showroom_shadow[0], showroom_shadow[1], k));
    }
    for (int m = 0; m < MAT_HOT; m++) {
        for (int b = 0; b < SHOW_BANDS; b++) {
            palette[SHOW_MAT + m * SHOW_BANDS + b] = color565(showroom_materials[m][b]);
        }
    }
    for (int h = 0; h < 3; h++) {
        for (int b = 0; b < SHOW_BANDS; b++) {
            const struct color glow = b == BAND_DARK ? mix(showroom_glow, showroom_ink, 90) : showroom_glow;
            palette[SHOW_MAT + (MAT_HOT + h) * SHOW_BANDS + b] =
                color565(mix(showroom_materials[MAT_CAP][b], b == BAND_GLINT ? (struct color){255, 255, 255} : glow,
                             (h + 1) * 80));
        }
    }
    palette[SHOW_INK] = color565(showroom_ink);
    palette[SHOW_PICTURE] = color565(showroom_materials[MAT_GLASS][BAND_MID]);
    photo_palette(palette);
    for (int i = 0; i < SHOW_CAPTION_N; i++) {
        palette[SHOW_CAPTION + i] = color565(mix((struct color){0, 0, 0}, showroom_caption, (i + 1) * 256 / SHOW_CAPTION_N));
    }

    /* the board's size, what is on it, and the detail shot's subject */
    show_bw = 0;
    show_bd = 0;
    for (int i = 0; i < shape->n_outline; i++) {
        show_bw = -shape->outline[2 * i] > show_bw ? -shape->outline[2 * i] : show_bw;
        show_bd = shape->outline[2 * i + 1] > show_bd ? shape->outline[2 * i + 1] : show_bd;
    }
    show_gap = show_bw * 0.06f;
    show_keys = show_dials = show_rollers = 0;
    int best = -1, best_score = -1;
    for (int i = 0; i < shape->n_keys; i++) {
        const struct fx_part *p = &shape->keys[i];
        const int kind = p->kind & FX_PART_KIND;
        show_keys += kind == FX_PART_KEY;
        show_dials += kind == FX_PART_DIAL;
        show_rollers += kind == FX_PART_ROLLER;
        const int score = !(p->kind & FX_PART_RIGHT) ? -1
                          : kind == FX_PART_DIAL     ? 1000
                          : kind == FX_PART_ROLLER   ? 900
                                                     : (p->rot < 0 ? -p->rot : p->rot);
        if (score > best_score) {
            best_score = score;
            best = i;
        }
    }
    if (best >= 0) {
        part_point(show_aim, &shape->keys[best], 0, 0, SHOW_PCB);
    }
    static const char *const names[FX_BOARDS] = {"WATERFOWL", "AURORA CORNE", "URCHIN", "FORAGER"};
    const int board = (int)(shape - fx_boards);
    snprintf(show_captions[CAPTION_NONE], sizeof(show_captions[0]), "%s", "");
    snprintf(show_captions[CAPTION_NAME], sizeof(show_captions[0]), "%s",
             board >= 0 && board < FX_BOARDS ? names[board] : "");
    snprintf(show_captions[CAPTION_KEYS], sizeof(show_captions[0]), "%d KEYS", show_keys);
    if (show_dials && show_rollers) {
        snprintf(show_captions[CAPTION_ENCODERS], sizeof(show_captions[0]), "%d DIALS  %d ROLLERS", show_dials,
                 show_rollers);
    } else if (show_dials || show_rollers) {
        snprintf(show_captions[CAPTION_ENCODERS], sizeof(show_captions[0]), "%d %s", show_dials + show_rollers,
                 show_dials ? (show_dials > 1 ? "DIALS" : "DIAL") : show_rollers > 1 ? "ROLLERS" : "ROLLER");
    } else {
        show_captions[CAPTION_ENCODERS][0] = 0;
    }

    const float light[3] = {-0.45f, -0.6f, 0.66f}, back[3] = {0.55f, 0.75f, 0.35f};
    memcpy(show_light, light, sizeof(light));
    memcpy(show_back, back, sizeof(back));
    norm3(show_light);
    norm3(show_back);
    static const float eye[3] = {0, -0.5524f, 0.8336f};
    for (int i = 0; i < 3; i++) {
        show_half_eye[i] = show_light[i] + eye[i];
    }
    norm3(show_half_eye);
    /* the lamp higher than the shadows' light, so the keys' tops are lit more than their sides */
    float to_lamp[3] = {-0.3f, -0.4f, 0.87f};
    norm3(to_lamp);
    const float lamp = PHOTO_LAMP * (show_bw + show_gap);
    photo_lamp[0] = to_lamp[0] * lamp;
    photo_lamp[1] = -show_bd / 2 + to_lamp[1] * lamp;
    photo_lamp[2] = to_lamp[2] * lamp;
    photo_lamp_r2 = lamp * lamp;
    memset(show_heat, 0, sizeof(show_heat));
    show_time = 0;
    show_glint = -100;
    show_intro_now = false;
    show_live = false;
    wall_d = 0;
}

/* Each key's glow fading, and those just pressed at full. */
static void show_heat_step(const struct fx_input *in) {
    knobs_step(in); /* the dials' marks and the rollers' ribs turn */
    for (int i = 0; i < 64; i++) {
        const int heat = show_heat[i] - (int)(in->step * 9);
        show_heat[i] = (uint8_t)(heat < 0 ? 0 : heat);
    }
    for (int k = 0; k < in->n_keys; k++) {
        if (in->keys[k] < 64) {
            show_heat[in->keys[k]] = 255;
        }
    }
}

/* The dongle's static: drifting towards a brightness picked at random every
 * few seconds, slowly, so it swells and sinks like breathing; now and then
 * it stutters dark for a moment (static_stutter, 30ths of a second left). */
static void static_step(const struct fx_input *in) {
    static_hold -= in->step;
    if (static_hold <= 0) {
        static_target = 10 + (float)(rnd() % 10);   /* tones up the grey run: dark to mid grey */
        static_hold = 45 + (float)(rnd() % 120);     /* 1.5 to 5.5 s */
        if (rnd() % 4 == 0) {
            static_stutter = 3 + (float)(rnd() % 5); /* a tenth to a quarter of a second dark */
        }
    }
    static_level += (static_target - static_level) * clampf(in->step * 0.04f, 0, 1);
    if (static_stutter > 0) {
        static_stutter -= in->step;
    }
}

static void showroom_frame(uint8_t *fb, const struct fx_input *in) {
    const bool intro = show_intro_now;
    static_step(in);
    show_intro_now = false;
    show_heat_step(in);

    /* where the camera is */
    float target[3], view[3], focal;
    int bar = SHOW_BAR, shot = 0;
    float u = 0;
    if (intro) {
        /* the first shot, from further back and round, closing in all the while */
        shot_camera(0, 0, target, view);
        view[2] *= 1 + 0.25f * (1 - show_ease(show_intro));
        view[0] -= 14 * (1 - show_ease(show_intro));
        focal = show_shots[0].focal;
        bar = (int)(SHOW_BAR * show_ease((show_intro - 0.15f) / 0.4f) + 0.5f);
        show_time = 0;
    } else {
        const float was = show_time;
        show_time += in->step * (1 + in->energy * 0.6f);
        if (show_out_now) {
            /* on the way out the shot carries on but never cuts to the
             * next: the camera leaves from wherever it is */
            const float end = (floorf(was / SHOW_SHOT) + 1) * SHOW_SHOT - 0.01f;
            show_time = show_time < end ? show_time : end > was ? end : was;
        }
        shot = (int)(show_time / SHOW_SHOT) % SHOW_SHOTS;
        u = fmodf(show_time, SHOW_SHOT) / SHOW_SHOT;
        shot_camera(shot, 0.5f * u + 0.5f * show_ease(u), target, view);
        focal = show_shots[shot].focal;
    }
    if (show_out_now) {
        /* the way out: from the shot up to an overview of the board, then
         * dropping down towards it and into the dongle's screen, straight
         * on, until it fills the picture */
        const float up_k = show_ease((show_out - SHOW_OUT_FLY_FROM) / (SHOW_OUT_OVER - SHOW_OUT_FLY_FROM));
        const float drop = clampf((show_out - SHOW_OUT_OVER) / (SHOW_OUT_FLY_TO - SHOW_OUT_OVER), 0, 1);
        float over_t[3], over_v[3], end_t[3], end_v[3], up[3];
        shot_camera(2, 0.5f, over_t, over_v); /* from above */
        over_v[0] = 0;
        over_v[2] *= 1.1f;
        dongle_screen(end_t, up);
        end_v[0] = 0;
        end_v[1] = atan2f(up[1], up[2]) * (360 / TWO_PI);
        end_v[2] = SHOW_OUT_FOCAL * DONGLE_SCREEN_W / (FX_W * 0.94f);
        /* up and over */
        for (int i = 0; i < 3; i++) {
            target[i] += (over_t[i] - target[i]) * up_k;
        }
        view[0] += (over_v[0] - view[0]) * up_k;
        view[1] += (over_v[1] - view[1]) * up_k;
        view[2] = expf(logf(view[2]) + (logf(over_v[2]) - logf(view[2])) * up_k);
        focal += (show_shots[2].focal - focal) * up_k;
        /* and down: tipping forward first, then falling in faster and faster */
        const float tip = show_ease(drop * 1.4f), fall = drop * drop * (3 - 2 * drop) * 0.4f + drop * drop * 0.6f;
        for (int i = 0; i < 3; i++) {
            target[i] += (end_t[i] - target[i]) * show_ease(drop * 1.2f);
        }
        view[1] += (end_v[1] - view[1]) * tip;
        view[2] = expf(logf(view[2]) + (logf(end_v[2]) - logf(view[2])) * fall);
        focal += (SHOW_OUT_FOCAL - focal) * fall;
        /* and on in, between the scanlines */
        const float into = clampf((show_out - SHOW_OUT_FLY_TO) / (FX_SAVER_OUT_MS / 1000.0f - SHOW_OUT_FLY_TO), 0, 1);
        view[2] /= 1 + (SHOW_OUT_INTO - 1) * into * into;
        bar = (int)(SHOW_BAR * (1 - up_k) + 0.5f);
        if (drop > 0.6f) {
            static_target = 21; /* the static coming up as it closes in */
            static_hold = 30;
            static_stutter = 0;
        }
    }
    show_out_now = false;
    show_camera(target, view[0], view[1], view[2], focal);
    show_glint += in->step * 1.8f; /* across every 7 s */
    if (show_glint > 300) {
        show_glint = -80;
    }

    memset(canvas, 0, PIXELS);
    show_id = 0;
    show_dongle(fb);
    /* the half beyond the gap from the camera first */
    show_half(fb, in, cam.pos[0] > 0 ? 1 : -1);
    show_half(fb, in, cam.pos[0] > 0 ? -1 : 1);
    show_backdrop(fb);
    show_desk_shadows(fb);
    if (intro) {
        if (!wall_d) {
            wall_build(view[2]);
        }
        show_wall(fb, show_intro);
    }
    if (show_photo) {
        photo_edges(fb);
    } else {
        show_ink(fb);
    }

    /* the letterbox, and a caption in it now and then */
    memset(fb, 0, (size_t)bar * FX_W);
    memset(fb + (FX_H - bar) * FX_W, 0, (size_t)bar * FX_W);
    const char *caption = intro ? "" : show_captions[show_shots[shot].caption];
    const int fade = (int)(show_ease((u - 0.08f) / 0.12f) * (1 - show_ease((u - 0.76f) / 0.12f)) * SHOW_CAPTION_N);
    if (*caption && fade > 0 && bar >= 8) {
        /* letter-spaced, unless that would run into the corners */
        const int len = (int)strlen(caption), pitch = len * 7 > 110 ? 6 : 7, left = (FX_W - (len * pitch - 2)) / 2;
        for (int i = 0; i < len; i++) {
            glyph(fb, left + i * pitch, FX_H - bar + (bar - 7) / 2, caption[i],
                  (uint8_t)(SHOW_CAPTION + (fade > SHOW_CAPTION_N ? SHOW_CAPTION_N : fade) - 1));
        }
    }
}


/* --- board: the board in neon, cut like a fight scene as you type ------------ */

/*
 * Showroom's board (its solids, camera and fills) inked: each face flat in
 * a tone of its colour by how lit it is, thin ink lines round each solid
 * and where its faces meet, flying through space (board_floor: stars streaking
 * past, into hyperspace as you speed up). While you type, the camera
 * cuts from key to key, closer and quicker the faster you go, drifting and
 * tilting within each shot, the pressed keys glowing and the edges
 * streaking on a fast move. Shortcuts (a key with Ctrl, Alt or Cmd)
 * one after another power it up from the third on (board_power_draw):
 * the camera cuts to the key and the picture surges, then the shortcut
 * shows over it with its count. Every shortcut strikes its key with
 * lightning, knocking bits of keycap off into space (board_strike_draw).
 * When you stop, it slows at once and pulls back to the whole board,
 * panning slowly.
 *
 * It is in the theme's colours (board_colors). The palette is Showroom's
 * (so its fills draw as they are), coloured differently, and these after it.
 */
#define BOARD_EDGE (SHOW_CAPTION + SHOW_CAPTION_N) /* each material's edge: SHOW_MATS of them */
#define BOARD_CREASE (BOARD_EDGE + SHOW_MATS)       /* and where two of its faces meet, dimmer */
#define BOARD_GLOW (BOARD_CREASE + SHOW_MATS)       /* round a glowing key: 2, nearest first */
#define BOARD_TRAIL (BOARD_GLOW + 2)                /* streaking behind the edges: BOARD_TRAILS, brightest first */
#define BOARD_TRAILS 4
#define BOARD_DARK (BOARD_TRAIL + BOARD_TRAILS) /* the shortcut's plate, */
#define BOARD_LIGHT (BOARD_DARK + 1)            /* its letters, */
#define BOARD_INK (BOARD_LIGHT + 1)             /* the lines */
#define BOARD_BOLT (BOARD_INK + 1)              /* lightning: its core, then its glow */

#define BOARD_CALM 24.0f    /* 30ths of a second without a key before it pulls back */
#define BOARD_POWER 20.0f   /* the power-up's length, 30ths of a second */
#define BOARD_POWER_FROM 3  /* shortcuts one after another before it powers up */
#define BOARD_SHOWN 45.0f   /* and how long the shortcut shows */
#define BOARD_STREAK 60.0f  /* a shortcut within this of the last adds to the count */

/* A view: what it looks at, from round the front (yaw, degrees to the
 * right), up (pitch) and how far, the lens, and the tilt (roll, degrees). */
struct board_view {
    float target[3], yaw, pitch, dist, focal, roll;
};
static struct board_view board_now, board_drift; /* where the camera is, and how it moves (a 30th of a second) */
static float board_pace;   /* 0..1: how hard the cuts come */
static float board_quiet;  /* 30ths of a second since a key */
static float board_shot;   /* left of this shot */
static float board_pan;    /* the pulled-back view's pan, radians */
static float board_power;  /* into the power-up, or < 0 */
static float board_shown;  /* left of the shortcut showing */
static float board_since;  /* since the last shortcut */
static uint8_t board_count; /* shortcuts one after another */
static uint8_t board_aim;   /* the key the camera is on */
#define BOARD_THUMB_SEEN 100 /* pixels: the dongle's screen less than this on the picture isn't drawn again */
static struct view thumb_view; /* where the board is on the dongle's screen (board_thumb) */
static int8_t thumb_looks[2];  /* each half's look (show_away) its case is drawn in there, -2 not yet */
static uint8_t thumb_level;    /* how small it is drawn: THUMB_W >> thumb_level across (board_thumb_level) */
static char board_label[12];

/* the backdrop (board_floor): space, and stars streaming past */
#define BOARD_STAR_N 6 /* its tones, at SHOW_BG: space, then the stars, dimmest first */
#define BOARD_FRINGE 8 /* and after them, each half way to ink */
#define BOARD_PLANET 16 /* the planet's tones, dark to lit, then its ring's two (their fringes BOARD_FRINGE on) */
_Static_assert(BOARD_FRINGE >= BOARD_STAR_N && BOARD_FRINGE + BOARD_STAR_N <= SHOW_BG_N, "the fringe's tones");
#define BOARD_STARS 420      /* in a box round the camera, a tenth or so in view at a time */
#define BOARD_SPACE 1500.0f  /* the box's half width, mm (the board is ~300 across) */
#define BOARD_TUNNEL 0.1f    /* none nearer the line the camera flies along than this of it */
#define BOARD_CRUISE 4.0f    /* how fast it flies with no typing, mm a 30th of a second; */
#define BOARD_WARP 70.0f     /* flat out, more, */
#define BOARD_SURGE 140.0f   /* and powering up */

/* lightning on a shortcut, and the bits it knocks off (board_strike_draw) */
#define BOARD_STRIKE 10.0f   /* the bolt's flickering, 30ths of a second */
#define BOARD_BITS 14        /* bits a strike knocks off, */
#define BOARD_BITS_LIFE 36.0f /* flying this long */

static float board_flown, board_speed; /* how far through space, mm, and how fast, mm a 30th of a second */
static struct {
    float t; /* 30ths of a second since it struck, or more than BOARD_BITS_LIFE: none */
    uint8_t key;
    uint32_t seed;
} board_strikes[2];

static int direction(float dx, float dy);
static uint32_t hash(int x, int y);
static void big_text(uint8_t *fb, int x, int y, const char *s, uint8_t color);

/* Where key position `key`'s cap is. */
static void board_key_at(int key, float *out) {
    if (key < shape->n_keys) {
        part_point(out, &shape->keys[key], 0, 0, SHOW_PCB + show_switch + show_cap / 2);
    } else {
        out[0] = 0;
        out[1] = -show_bd / 2;
        out[2] = SHOW_PCB;
    }
}

/* The whole board, from the front, panning slowly. */
static void board_wide(struct board_view *v) {
    const float half = show_bw + show_gap;
    v->target[0] = 0;
    v->target[1] = -show_bd * 0.55f;
    v->target[2] = 20;
    v->yaw = 26 * sinf(board_pan);
    v->pitch = 24 + 6 * sinf(board_pan * 0.7f);
    v->dist = 1.9f * half;
    v->focal = 150;
    v->roll = 0;
}

/* Cut to a shot of key `key`: the faster the typing, the closer, lower,
 * more tilted and shorter, and the more it moves. `hard`: a shortcut's. */
static void dongle_screen(float *mid, float *up);

/* Cut to the dongle's own screen, from in front and above the board: the
 * picture in the picture. */
static void board_cut_dongle(void) {
    float up[3];
    dongle_screen(board_now.target, up);
    board_now.yaw = rndf() * 25;
    board_now.pitch = 10 + 8 * rndf();
    board_now.dist = DONGLE_SCREEN_W * (1.7f + 0.3f * rndf());
    board_now.focal = 115;
    board_now.roll = rndf() * 6 * board_pace;
    memset(&board_drift, 0, sizeof(board_drift));
    board_drift.dist = -board_now.dist * 0.006f;
    board_drift.yaw = rndf() * 0.3f;
    board_shot = 50 - 25 * board_pace;
}

static void board_cut(int key, bool hard) {
    const float half = show_bw + show_gap, pace = hard ? 1 : board_pace;
    if (!hard && rnd() % 7 == 0) {
        board_cut_dongle();
        return;
    }
    board_key_at(key, board_now.target);
    board_now.target[0] += rndf() * 25;
    board_now.target[1] += rndf() * 25;
    /* from the key's own side of the board, mostly */
    const float outward = board_now.target[0] < 0 ? -1 : 1;
    board_now.yaw = outward * (25 + 30 * rndf()) + rndf() * 30;
    board_now.pitch = hard ? 22 + 6 * rndf() : 34 - 22 * pace + 10 * rndf();
    board_now.dist = half * (hard ? 0.7f : 1.25f - 0.8f * pace) * (1 + 0.15f * rndf());
    board_now.focal = 115;
    board_now.roll = rndf() * (hard ? 16 : 4 + 14 * pace);
    memset(&board_drift, 0, sizeof(board_drift));
    board_drift.yaw = rndf() * (0.4f + 1.6f * pace);
    board_drift.dist = -board_now.dist * 0.004f * (1 + pace);
    board_drift.roll = rndf() * 0.3f * pace;
    board_drift.pitch = rndf() * 0.3f;
    board_shot = (60 - 48 * pace) * (0.85f + 0.3f * (rndf() * 0.5f + 0.5f));
    board_aim = (uint8_t)key;
}

static int brightness_of(struct color c) { return c.r * 3 + c.g * 6 + c.b; }

/* Board in the theme's colours, inked: each face flat in one of five
 * tones of its colour by how lit it is (the cases and dongle the theme's
 * body, the caps its cap, the extra keys and dials its glow), from near the
 * ink in shadow to a highlight; an ink line round every solid; the pressed
 * keys in its layer colour. The backdrop its background, the stars in its
 * main accent (label) up to white; the shortcut's plate in its darkest and
 * lightest; lightning white (on a light theme, its text) in its glow.
 * On a light theme the ink is its text colour. */
static void board_colors(uint16_t *palette) {
    const struct scheme *t = scheme;
    const bool light = brightness_of(t->bg) > brightness_of(t->text);
    const struct color black = {0, 0, 0}, base = t->bg, ink = light ? t->text : black;
    palette[BOARD_INK] = color565(ink);
    /* the backdrop (board_floor): space, then the stars from far to near, in its main accent up to white
     * (on a light theme: to its text colour); and each in shadow, for Showroom's desk shadows */
    static const uint8_t star[BOARD_STAR_N - 1] = {80, 135, 190, 255, 0};
    for (int i = 0; i < BOARD_STAR_N; i++) {
        const struct color tone = i == 0                ? base
                                  : i == BOARD_STAR_N - 1 ? (light ? t->text : t->bright)
                                                          : mix(base, t->label, star[i - 1]);
        const struct color shadowed = light ? mix(tone, t->text, 50) : mix(black, tone, 110);
        palette[SHOW_BG + i] = color565(tone);
        palette[SHOW_SHADOWED + i] = color565(shadowed);
        palette[SHOW_BG + BOARD_FRINGE + i] = color565(mix(tone, ink, 128));
        palette[SHOW_SHADOWED + BOARD_FRINGE + i] = color565(mix(shadowed, ink, 128));
    }
    const struct color planet[5] = {mix(base, t->glow, 70), mix(base, t->glow, 150), t->glow, mix(base, t->label, 110),
                                    mix(base, t->label, 200)};
    for (int i = 0; i < 5; i++) {
        palette[SHOW_BG + BOARD_PLANET + i] = color565(planet[i]);
        palette[SHOW_BG + BOARD_PLANET + BOARD_FRINGE + i] = color565(mix(planet[i], ink, 128));
    }
    /* each material lit; a pressed key's own colour; a half not connected: red, grey or green */
    const struct color own[MAT_HOT] = {
        t->body,                   mix(black, t->body, 160), /* the case; the controller's cover, darker */
        t->cap,                    t->glow,                  /* keycaps; the extra keys */
        mix(base, t->label, 90),   mix(base, t->dim, 90),    /* the halves' screens; switches */
        mix(base, t->label, 70),   t->body,                  /* screen edges; the dongle */
        {185, 192, 204},           {255, 36, 16}};           /* (Showroom's rollers and dials) the chrome under the damage; its red core and eyes */
    const struct color away[3] = {t->bad, t->label, t->good};
    for (int m = 0; m < SHOW_MATS; m++) {
        const bool hot = m >= MAT_HOT && m < MAT_AWAY, gone = m >= MAT_AWAY;
        const int h = m - MAT_HOT;
        const struct color lit = gone ? away[m - MAT_AWAY] : hot ? mix(base, t->layer, 170 + h * 40) : own[m];
        /* its tones (show_toned), from its colour in shadow up to a highlight */
        uint16_t *const tones = &palette[SHOW_MAT + m * SHOW_BANDS];
        static const uint8_t dark[2][3] = {{30, 95, 165}, {110, 165, 215}}; /* toward the ink: dark and light themes */
        static const uint8_t chrome[3] = {115, 165, 210}; /* chrome stays light enough to show against space */
        for (int k = 0; k < 3; k++) {
            tones[k] = color565(mix(ink, lit, m == MAT_METAL ? chrome[k] : dark[light][k]));
        }
        tones[3] = color565(lit);
        /* the highlight: toward white, but a dropped half's red stays red (mixed with white it read pink) */
        tones[4] = color565(m == MAT_AWAY ? lit : mix(lit, light ? base : t->bright, 110));
        /* the lines: ink, but round a pressed key in its colour */
        /* (the chrome's in the main accent, dim: a rim that shows it against space) */
        const struct color e = hot ? mix(t->layer, t->bright, 60 + h * 60) : m == MAT_METAL && !light ? mix(black, t->label, 150) : ink;
        palette[BOARD_EDGE + m] = color565(e);
        palette[BOARD_CREASE + m] = color565(hot ? mix(base, e, 200) : ink);
    }
    palette[SHOW_PICTURE] = color565(mix(base, t->label, 120));
    palette[BOARD_GLOW] = color565(mix(base, t->layer, 150));
    palette[BOARD_GLOW + 1] = color565(mix(base, t->layer, 70));
    for (int i = 0; i < BOARD_TRAILS; i++) {
        palette[BOARD_TRAIL + i] = color565(mix(base, t->label, 170 - i * 40));
    }
    palette[BOARD_DARK] = color565(light ? t->text : black);
    palette[BOARD_BOLT] = color565(light ? t->text : t->bright);
    palette[BOARD_BOLT + 1] = color565(t->glow);
    palette[BOARD_LIGHT] = color565(light ? t->bg : mix(t->text, t->bright, 128));
}

static void board_looks(void);
static void board_lighter(void);
static void board_damage_reset(void);

static void board_start(uint16_t *palette) {
    showroom_start(palette); /* the board's size, the lights, the keys' glow; board_colors colours it */
    show_halves = true;      /* each half as half_look has it */
    show_stems = false;      /* the caps hide them all but a few pixels, and they cost ~1 fps */
    show_toned = true;       /* its faces in tones of their colour */
    show_photo = false;
    show_glass = false;
    board_flown = (float)(rnd() % 3000);
    board_damage_reset();
    board_speed = BOARD_CRUISE;
    board_strikes[0].t = board_strikes[1].t = 1000;
    board_looks();
    board_lighter();
    show_glint = -10000; /* no glint sweeping over it */
    show_live = true;    /* the dongle's screen shows the last frame */
    board_pace = 0;
    board_quiet = 1000;
    board_shot = 0;
    board_pan = 0;
    board_power = -1;
    thumb_looks[0] = thumb_looks[1] = -2;
    thumb_level = 0;
    OWN(board_own)->thumb_hot = true; /* not drawn yet: whatever is there */
    board_shown = 0;
    board_since = 1000;
    board_count = 0;
    board_wide(&board_now);
    memset(&board_drift, 0, sizeof(board_drift));
}

/* Clips the line (x0, y0)-(x1, y1) to the picture; false: none of it is on it. */
static bool clip_line(float *x0, float *y0, float *x1, float *y1) {
    float t0 = 0, t1 = 1;
    const float dx = *x1 - *x0, dy = *y1 - *y0;
    const float p[4] = {-dx, dx, -dy, dy}, q[4] = {*x0, FX_W - 1 - *x0, *y0, FX_H - 1 - *y0};
    for (int i = 0; i < 4; i++) {
        if (p[i] == 0) {
            if (q[i] < 0) {
                return false;
            }
        } else {
            const float r = q[i] / p[i];
            if (p[i] < 0) {
                t0 = r > t0 ? r : t0;
            } else {
                t1 = r < t1 ? r : t1;
            }
        }
    }
    if (t0 > t1) {
        return false;
    }
    *x1 = *x0 + dx * t1;
    *y1 = *y0 + dy * t1;
    *x0 += dx * t0;
    *y0 += dy * t0;
    return true;
}

/* A point `p` (from the camera, in the world's directions) on the picture;
 * false if it is behind the camera. */
static bool board_project(const float *p, float *x, float *y, float *depth) {
    const float z = dot3(p, cam.f);
    if (z < 1) {
        return false;
    }
    *x = FX_W * 0.5f + cam.focal * dot3(p, cam.r) / z;
    *y = FX_H * 0.5f - cam.focal * dot3(p, cam.u) / z;
    *depth = z;
    return true;
}

/* The stars: flying past from far behind the board toward the front
 * (along -y), in a box round the camera that it never leaves, so they turn
 * with the camera but don't come nearer as it moves. Each from its number
 * and how far it has flown, so none are kept. A streak behind each, longer
 * the faster, into hyperspace flat out; nearer is brighter. Only on space. */
static void board_stars(uint8_t *fb) {
    const float trail = 1 + board_speed * 2.2f, span = 2 * BOARD_SPACE;
    /* fighting: a third of them, and dim */
    const int n = show_dim > 0 ? BOARD_STARS / 3 : BOARD_STARS, brightest = show_dim > 0 ? 2 : BOARD_STAR_N - 1;
    for (int i = 0; i < n; i++) {
        const uint32_t h = hash(i, 7919), h2 = hash(i, 104729);
        float x = (int32_t)(h & 0xffff) / 32768.0f - 1, z = (int32_t)(h >> 16) / 32768.0f - 1;
        const float r2 = x * x + z * z;
        if (r2 < BOARD_TUNNEL * BOARD_TUNNEL) {
            if (r2 < 1e-6f) {
                continue;
            }
            const float out = BOARD_TUNNEL / sqrtf(r2);
            x *= out;
            z *= out;
        }
        float y = (h2 & 0xffff) * (span / 65536) - board_flown;
        y -= floorf(y / span) * span; /* 0..span */
        float head[3] = {x * BOARD_SPACE, y - BOARD_SPACE, z * BOARD_SPACE};
        float tail[3] = {head[0], head[1] + trail, head[2]};
        /* an end of it behind the camera, or so near it would streak right across: cut short */
        const float near = 60, hz = dot3(head, cam.f), tz = dot3(tail, cam.f);
        if (hz < near && tz < near) {
            continue;
        }
        if (hz < near || tz < near) {
            float *const behind = hz < near ? head : tail;
            const float *const front = hz < near ? tail : head;
            const float k = (dot3(front, cam.f) - near) / fabsf(hz - tz);
            for (int c = 0; c < 3; c++) {
                behind[c] = front[c] + (behind[c] - front[c]) * k;
            }
        }
        float x0, y0, x1, y1, d0, d1;
        board_project(head, &x0, &y0, &d0);
        board_project(tail, &x1, &y1, &d1);
        if (!clip_line(&x0, &y0, &x1, &y1)) {
            continue;
        }
        /* nearer, brighter: the nearest few white; and some stars brighter than others */
        const int tone = clamp_int(BOARD_STAR_N - 1 - (int)(d0 * (3.2f / BOARD_SPACE)) + (int)(h2 >> 30) / 3, 1,
                                   brightest);
        int ax = (int)x0, ay = (int)y0;
        const int bx = (int)x1, by = (int)y1;
        const int dx = bx > ax ? bx - ax : ax - bx, sx = ax < bx ? 1 : -1;
        const int dy = by > ay ? ay - by : by - ay, sy = ay < by ? 1 : -1;
        /* the tail a tone dimmer once it is long */
        const int dim_from = (dx > -dy ? dx : -dy) / 2;
        for (int err = dx + dy, n = 0;; n++) {
            const int at = ay * FX_W + ax;
            if (fb[at] == SHOW_BG && !canvas[at]) {
                fb[at] = (uint8_t)(SHOW_BG + (n > dim_from && n > 2 && tone > 1 ? tone - 1 : tone));
            }
            if (ax == bx && ay == by) {
                break;
            }
            const int e2 = 2 * err;
            if (e2 >= dy) {
                err += dy;
                ax += sx;
            }
            if (e2 <= dx) {
                err += dx;
                ay += sy;
            }
        }
    }
}

/* A planet far off, ringed, in flat tones of the theme's glow (a hard
 * terminator and two bands, an ink rim), its ring in the main accent:
 * colour without a gradient. Turns with the camera as the stars do; over
 * space only (the stars after it, so they pass behind). */
static inline void board_put(uint8_t *px, int tone) {
    if (*px == SHOW_BG) {
        *px = (uint8_t)(SHOW_BG + tone);
    } else if (*px == SHOW_BG + BOARD_FRINGE) {
        *px = (uint8_t)(SHOW_BG + BOARD_FRINGE + tone);
    }
}

static void board_planet(uint8_t *fb) {
    static const float dir[3] = {0.42f, 0.86f, 0.29f}; /* behind the board, up and to the right */
    const float z = dot3(dir, cam.f);
    if (z < 0.3f) {
        return;
    }
    const float cx = FX_W * 0.5f + cam.focal * dot3(dir, cam.r) / z, cy = FX_H * 0.5f - cam.focal * dot3(dir, cam.u) / z;
    const float r = cam.focal * 0.17f, ring_in = 1.4f * r, ring_out = 2.05f * r, flat = 0.28f;
    if (cx + ring_out < 0 || cx - ring_out >= FX_W || cy + r < 0 || cy - r >= FX_H) {
        return;
    }
    static const float light[3] = {-0.62f, -0.45f, 0.64f}; /* from the upper left, toward us */
    const int y0 = clamp_int((int)(cy - r - 1), 0, FX_H - 1), y1 = clamp_int((int)(cy + r + 1), 0, FX_H - 1);
    const int x0 = clamp_int((int)(cx - ring_out - 1), 0, FX_W - 1), x1 = clamp_int((int)(cx + ring_out + 1), 0, FX_W - 1);
    const float r2 = r * r, inv = 1 / r;
    for (int y = y0; y <= y1; y++) {
        uint8_t *const row = fb + y * FX_W;
        const float dy = y + 0.5f - cy, ny = dy * inv;
        for (int x = x0; x <= x1; x++) {
            const float dx = x + 0.5f - cx, d2 = dx * dx + dy * dy;
            /* the ring: an ellipse round it, behind it above its middle, in front below */
            const float q = sqrtf(dx * dx + (dy / flat) * (dy / flat));
            const bool ring = q > ring_in && q < ring_out && (q < 1.68f * r || q > 1.76f * r);
            if (d2 < r2 && !(ring && dy > 0)) {
                if (d2 > (r - 1.2f) * (r - 1.2f)) {
                    if (row[x] == SHOW_BG) {
                        row[x] = BOARD_INK;
                    }
                    continue;
                }
                const float nx = dx * inv, nz = sqrtf(1 - nx * nx - ny * ny);
                const float lit = nx * light[0] + ny * light[1] + nz * light[2];
                int tone = lit > 0.62f ? 2 : lit > 0.08f ? 1 : 0;
                /* its bands, a tone down */
                const float band = ny + 0.12f * nx;
                if (tone && ((band > -0.35f && band < -0.18f) || (band > 0.22f && band < 0.3f))) {
                    tone--;
                }
                board_put(&row[x], BOARD_PLANET + tone);
            } else if (ring) {
                board_put(&row[x], BOARD_PLANET + (q > 1.76f * r ? 3 : 4));
            }
        }
    }
}

/* The backdrop where no solid is (drawn after them): space, four pixels to
 * a word, the pixels just outside a solid's edge half way to ink; then the
 * stars. */
static void board_floor(uint8_t *fb) {
    const uint32_t space = SHOW_BG * 0x01010101u;
    for (int y = 0; y < FX_H; y++) {
        uint8_t *const row = fb + y * FX_W;
        uint32_t *const words = (uint32_t *)row;
        const uint32_t *const id_words = (const uint32_t *)(canvas + y * FX_W);
        for (int g = 0; g < FX_W / 4; g++) {
            const uint32_t id = id_words[g];
            if (!id) {
                words[g] = space;
                continue;
            }
            if (!HAS_ZERO_BYTE(id & 0x7f7f7f7fu)) {
                continue; /* all four under solids */
            }
            for (int k = 0; k < 4; k++) {
                const uint8_t one = (uint8_t)(id >> (k * 8));
                if (!one) {
                    row[g * 4 + k] = SHOW_BG;
                } else if (one == FX_FRINGE) {
                    row[g * 4 + k] = SHOW_BG + BOARD_FRINGE;
                    canvas[y * FX_W + g * 4 + k] = 0;
                }
            }
        }
    }
    if (show_dim <= 0) {
        board_planet(fb); /* (fighting, only a few dim stars: it is darker) */
    }
    board_stars(fb);
}

/* A small random number generator of its own, so a strike's shape is the
 * same each frame it is drawn. -1..1 */
static float strike_rndf(uint32_t *s) {
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return (int32_t)(*s & 0xffff) / 32768.0f - 1;
}

/* A jagged bolt from (x0, y0) to (x1, y1): its glow round a white core. */
static void board_bolt(uint8_t *fb, float x0, float y0, float x1, float y1, uint32_t *s, int forks) {
    enum { N = 16 };
    /* static, as the display thread's stack is small: the bolt's, and its forks' */
    static float paths[2][2][N + 1];
    float *const px = paths[forks == 0][0], *const py = paths[forks == 0][1];
    px[0] = x0;
    py[0] = y0;
    px[N] = x1;
    py[N] = y1;
    const float len = sqrtf((x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0));
    if (len < 1) {
        return;
    }
    const float nx = -(y1 - y0) / len, ny = (x1 - x0) / len;
    for (int step = N / 2, k = 0; step >= 1; step /= 2, k++) {
        for (int i = step; i < N; i += 2 * step) {
            const float off = strike_rndf(s) * len * 0.3f / (1 << k);
            px[i] = (px[i - step] + px[i + step]) / 2 + nx * off;
            py[i] = (py[i - step] + py[i + step]) / 2 + ny * off;
        }
    }
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < N; i++) {
            float ax = px[i], ay = py[i], bx = px[i + 1], by = py[i + 1];
            if (!clip_line(&ax, &ay, &bx, &by)) {
                continue;
            }
            if (pass == 0) {
                for (int d = -1; d <= 1; d += 2) {
                    line(fb, (int)ax + d, (int)ay, (int)bx + d, (int)by, BOARD_BOLT + 1);
                    line(fb, (int)ax, (int)ay + d, (int)bx, (int)by + d, BOARD_BOLT + 1);
                }
            } else {
                line(fb, (int)ax, (int)ay, (int)bx, (int)by, BOARD_BOLT);
            }
        }
    }
    /* a fork or two off the way down, shorter and heading off to one side */
    for (int f = 0; f < forks; f++) {
        const int at = 3 + (int)((strike_rndf(s) + 1) * 4.5f);
        const float side = strike_rndf(s) < 0 ? -1 : 1, reach = len * (0.18f + 0.1f * strike_rndf(s));
        const float ex = px[at] + ((x1 - x0) / len * 0.6f + nx * side) * reach;
        const float ey = py[at] + ((y1 - y0) / len * 0.6f + ny * side) * reach;
        board_bolt(fb, px[at], py[at], ex, ey, s, 0);
    }
}

static void board_key_world(int key, float *out);
static float hashf(int x, int y);

/* Each strike: lightning down onto its key from high above it, flickering
 * and striking again a little differently twice, the picture flashing a
 * tone up as it first hits; and bits of keycap flying off it, spinning,
 * falling and left behind as the board flies on. In 3D, so they stay on
 * the key as the camera moves. */
static void board_strike_draw(uint8_t *fb) {
    const uint8_t *const lighter = OWN(board_own)->lighter;
    for (int n = 0; n < 2; n++) {
        const float t = board_strikes[n].t;
        if (t > BOARD_BITS_LIFE) {
            continue;
        }
        float key[3];
        board_key_world(board_strikes[n].key, key);
        for (int c = 0; c < 3; c++) {
            key[c] -= cam.pos[c];
        }
        /* the bits */
        for (int j = 0; j < BOARD_BITS; j++) {
            uint32_t s = board_strikes[n].seed + (uint32_t)j * 2654435761u;
            s = s ? s : 1;
            const float vx = strike_rndf(&s) * 3.5f, vy = strike_rndf(&s) * 3.5f, vz = 3 + 2 * (strike_rndf(&s) + 1);
            const float at[3] = {key[0] + vx * t, key[1] + vy * t - 0.004f * board_speed * t * t,
                                 key[2] + vz * t - 0.13f * t * t};
            float x, y, depth;
            if (!board_project(at, &x, &y, &depth)) {
                continue;
            }
            const int size = clamp_int((int)(cam.focal * (5 + (j & 3)) / depth), 2, 6);
            const bool spark = j % 4 == 0;
            if (spark && t > 12) {
                continue;
            }
            /* turning over: a different tone of the cap each few frames */
            const uint8_t c = spark ? BOARD_BOLT : (uint8_t)(SHOW_MAT + MAT_CAP * SHOW_BANDS + 1 + ((j + (int)(t / 3)) % 4));
            const int x0 = (int)x - size / 2, y0 = (int)y - size / 2;
            for (int py = y0 - 1; py <= y0 + size; py++) {
                for (int px = x0 - 1; px <= x0 + size; px++) {
                    const bool rim = py < y0 || py == y0 + size || px < x0 || px == x0 + size;
                    if (!rim) {
                        plot(fb, px, py, c);
                    } else if (size > 1 && !spark) {
                        plot(fb, px, py, BOARD_INK);
                    }
                }
            }
        }
        /* the bolt, on for a moment, off, and again */
        const int flick = t < 2.5f ? 0 : t < 4 ? -1 : t < 6 ? 1 : t < 7.5f ? -1 : t < BOARD_STRIKE ? 2 : -1;
        if (flick < 0) {
            continue;
        }
        if (t < 1) {
            for (int i = 0; i < PIXELS; i++) {
                fb[i] = lighter[fb[i]];
            }
        }
        uint32_t s = board_strikes[n].seed ^ 0x9e3779b9u;
        float sky[3] = {key[0] + strike_rndf(&s) * 120, key[1] + strike_rndf(&s) * 120, key[2] + 700};
        float kx, ky, kd, sx, sy, sd;
        if (!board_project(key, &kx, &ky, &kd)) {
            continue;
        }
        if (!board_project(sky, &sx, &sy, &sd) || sy > ky - 20 || sd < 60) {
            /* the sky above it behind the camera, or below: from the top of the picture */
            sx = kx + strike_rndf(&s) * 25;
            sy = -4;
        }
        s += (uint32_t)flick * 0x6d2b79f5u;
        s = s ? s : 1;
        board_bolt(fb, sx, sy, kx, ky, &s, 3);
        /* where it hits, a burst of sparks */
        for (int r = 0; flick == 0 && r < 7; r++) {
            const float a = r * (TWO_PI / 7) + strike_rndf(&s) * 0.4f, l = 6 + 5 * (strike_rndf(&s) + 1);
            line(fb, (int)kx, (int)ky, (int)(kx + cosf(a) * l), (int)(ky + sinf(a) * l * 0.7f), r & 1 ? BOARD_BOLT + 1 : BOARD_BOLT);
        }
    }
}

static inline uint8_t board_mat(uint8_t c) {
    return c >= SHOW_MAT && c < SHOW_INK ? (uint8_t)((c - SHOW_MAT) / SHOW_BANDS) : MAT_GLASS;
}

static inline bool board_hot_at(uint8_t c) {
    return (c >= SHOW_MAT + MAT_HOT * SHOW_BANDS && c < SHOW_INK) ||
           (c >= BOARD_EDGE + MAT_HOT && c < BOARD_EDGE + SHOW_MATS) ||
           (c >= BOARD_CREASE + MAT_HOT && c < BOARD_CREASE + SHOW_MATS);
}

/* What each colour is to the edges and the glow (board_looks): */
#define LOOK_HOT 1   /* a glowing key's (board_hot_at) */
#define LOOK_CASE 2 /* the case's or the cover's, which the glow shows on */
static uint8_t board_look[256];
static uint8_t board_mat_of[256]; /* board_mat's, looked up */

static void board_looks(void) {
    for (int c = 0; c < 256; c++) {
        board_look[c] = (board_hot_at((uint8_t)c) ? LOOK_HOT : 0) |
                        (c >= SHOW_MAT && c < SHOW_MAT + 2 * SHOW_BANDS ? LOOK_CASE : 0);
        board_mat_of[c] = board_mat((uint8_t)c);
    }
}

/* The rows the glowing keys are on, from board_edges_draw: y0 > y1 when
 * none are (and where on each row: board_own's hot_first, hot_last). */
static int hot_y0, hot_y1;

/* One pixel's edge or crease (board_edges_draw), `left` and `right` its
 * neighbours' offsets (0 at the row's ends); with `look_hot`, whether it is
 * a glowing key's. */
static inline __attribute__((always_inline)) void board_edge_at(uint8_t *f, const uint8_t *c, int x, int left,
                                                                int right, int up, int down, uint8_t screen_id,
                                                                bool look_hot, int *first, int *last) {
    const uint8_t id = c[x];
    if (!id) {
        return;
    }
    const uint8_t was = f[x];
    if (c[x + left] < id || c[x + right] < id || c[x + up] < id || c[x + down] < id) {
        f[x] = (uint8_t)(BOARD_EDGE + board_mat_of[was]);
    } else if (id != screen_id &&
               ((c[x + right] == id && f[x + right] != was) || (c[x + down] == id && f[x + down] != was))) {
        /* those to the right and below are not drawn over yet; not across the dongle's picture */
        f[x] = (uint8_t)(BOARD_CREASE + board_mat_of[was]);
    }
    if (look_hot && (board_look[f[x]] & LOOK_HOT)) {
        *first = x < *first ? x : *first;
        *last = x;
    }
}

/* The edges: round each solid (on its pixels next to one drawn before it,
 * as show_ink), and dimmer where two of its faces meet. And where the
 * glowing keys are, for board_glow. Off the picture's sides a pixel's
 * neighbour is itself, which is never an edge or a crease. */
/* Row y's fringe marks (show_fringe_at) taken off the canvas into `marks`:
 * whether it had any. (Only on solids: board_floor took the backdrop's.) */
static bool board_take_fringe(int y, uint32_t *marks) {
    if (y < show_fringe_y0 || y > show_fringe_y1) {
        return false;
    }
    uint32_t *const ids = (uint32_t *)(canvas + y * FX_W);
    for (int g = 0; g < FX_W / 4; g++) {
        marks[g] = ids[g] & 0x80808080u;
        ids[g] &= 0x7f7f7f7fu;
    }
    return true;
}

/* Colour `c` half way to ink, for the fringe: a material's tone two or one
 * nearer the ink (its tones run from near the ink up: half of each is
 * nearest band / 2). Anything else as it is. */
static inline uint8_t board_fringe_of(uint8_t c) {
    if (c < SHOW_MAT || c >= SHOW_INK) {
        return c;
    }
    const int band = c - SHOW_MAT - board_mat_of[c] * SHOW_BANDS;
    return (uint8_t)(c - band + (band >> 1));
}

static void board_edges_draw(uint8_t *fb) {
    struct board_own *const own = OWN(board_own);
    hot_y0 = FX_H;
    hot_y1 = -1;
    const uint8_t screen_id = show_screen_id;
    const bool look_hot = show_hot; /* nothing glows: no need to look */
    /* the fringe's marks, a row ahead (the rows next to one are read with it) */
    uint32_t marks[2][FX_W / 4];
    bool marked[2] = {board_take_fringe(0, marks[0]), false};
    for (int y = 0; y < FX_H; y++) {
        uint8_t *const f = fb + y * FX_W;
        const uint8_t *const c = canvas + y * FX_W;
        const int up = y > 0 ? -FX_W : 0, down = y < FX_H - 1 ? FX_W : 0;
        int first = FX_W, last = -1; /* the row's glowing pixels */
        marked[(y + 1) & 1] = y + 1 < FX_H && board_take_fringe(y + 1, marks[(y + 1) & 1]);
        const uint32_t *const mark = marked[y & 1] ? marks[y & 1] : NULL;
        /* four at a time (rows start 4-byte aligned); the row's ends with
         * their neighbours clamped, the rest without */
        for (int x = 0; x < FX_W; x += 4) {
            const uint32_t ids = *(const uint32_t *)(c + x);
            if (!ids) { /* empty floor */
                continue;
            }
            if (mark && mark[x >> 2]) {
                /* the fringe on it: each pixel as below, then half way to ink if not an edge */
                const uint32_t m = mark[x >> 2];
                for (int k = x; k < x + 4; k++) {
                    const uint8_t was = f[k];
                    board_edge_at(f, c, k, k > 0 ? -1 : 0, k < FX_W - 1 ? 1 : 0, up, down, screen_id, look_hot,
                                  &first, &last);
                    if ((m >> ((k - x) * 8) & 0x80) && f[k] == was && c[k] != screen_id) {
                        f[k] = board_fringe_of(was);
                    }
                }
                continue;
            }
            if (x + 4 < FX_W) {
                /* inside one solid, all one colour, the same as round them: nothing to draw */
                const uint32_t colors = *(const uint32_t *)(f + x);
                if (ids == (ids & 0xff) * 0x01010101u && ids == *(const uint32_t *)(c + x + up) &&
                    ids == *(const uint32_t *)(c + x + down) && c[x + (x > 0 ? -1 : 0)] == (uint8_t)ids &&
                    c[x + 4] == (uint8_t)ids && colors == (colors & 0xff) * 0x01010101u &&
                    f[x + 4] == (uint8_t)colors && colors == *(const uint32_t *)(f + x + down)) {
                    if (look_hot && (board_look[(uint8_t)colors] & LOOK_HOT)) {
                        first = x < first ? x : first;
                        last = x + 3;
                    }
                    continue;
                }
            }
            if (x > 0 && x + 4 < FX_W) {
                for (int k = x; k < x + 4; k++) {
                    board_edge_at(f, c, k, -1, 1, up, down, screen_id, look_hot, &first, &last);
                }
            } else {
                for (int k = x; k < x + 4; k++) {
                    board_edge_at(f, c, k, k > 0 ? -1 : 0, k < FX_W - 1 ? 1 : 0, up, down, screen_id, look_hot, &first,
                                  &last);
                }
            }
        }
        own->hot_first[y] = (uint8_t)first;
        own->hot_last[y] = (uint8_t)(last < 0 ? 0 : last);
        if (last >= 0) {
            hot_y0 = y < hot_y0 ? y : hot_y0;
            hot_y1 = y;
        }
    }
}

/* The glow round a pressed key: on the backdrop and the case beside it,
 * two pixels out from where the glowing keys are (BOARD_GLOW next to them,
 * BOARD_GLOW + 1 next to that). One sweep down the rows, the second ring a
 * row behind the first, each only over the columns next to what it grows
 * from. */
static void board_glow(uint8_t *fb) {
    if (hot_y1 < hot_y0) {
        return;
    }
    const struct board_own *const own = OWN(board_own);
    /* where the first ring is on the last three rows (by y % 3; first > last: none) */
    int ring_first[3] = {FX_W, FX_W, FX_W}, ring_last[3] = {-1, -1, -1};
    const int y0 = hot_y0 > 0 ? hot_y0 - 1 : 0, y1 = hot_y1 + 1 < FX_H ? hot_y1 + 1 : FX_H - 1;
    for (int y = y0 - 1; y <= y1 + 2; y++) {
        const int at = (y + 3) % 3;
        ring_first[at] = FX_W;
        ring_last[at] = -1;
        if (y >= y0 && y <= y1) {
            /* the first ring on row y: next to a glowing pixel on it or a row next to it */
            int from = FX_W, to = -1;
            for (int k = y - 1; k <= y + 1; k++) {
                if (k >= 0 && k < FX_H && own->hot_first[k] <= own->hot_last[k]) {
                    from = own->hot_first[k] < from ? own->hot_first[k] : from;
                    to = own->hot_last[k] > to ? own->hot_last[k] : to;
                }
            }
            from = from > 0 ? from - 1 : 0;
            to = to < FX_W - 1 ? to + 1 : FX_W - 1;
            for (int x = from; x <= to; x++) {
                const int i = y * FX_W + x;
                const uint8_t c = fb[i];
                if ((canvas[i] && !(board_look[c] & LOOK_CASE)) || c == BOARD_GLOW) {
                    continue;
                }
                if ((x > 0 && (board_look[fb[i - 1]] & LOOK_HOT)) || (x < FX_W - 1 && (board_look[fb[i + 1]] & LOOK_HOT)) ||
                    (y > 0 && (board_look[fb[i - FX_W]] & LOOK_HOT)) ||
                    (y < FX_H - 1 && (board_look[fb[i + FX_W]] & LOOK_HOT))) {
                    fb[i] = BOARD_GLOW;
                    ring_first[at] = x < ring_first[at] ? x : ring_first[at];
                    ring_last[at] = x;
                }
            }
        }
        /* the second ring on the row above, now the first is done round it */
        const int r = y - 1;
        if (r < 0 || r >= FX_H || r < y0 - 1) {
            continue;
        }
        int from = FX_W, to = -1;
        for (int k = 0; k < 3; k++) {
            from = ring_first[k] < from ? ring_first[k] : from;
            to = ring_last[k] > to ? ring_last[k] : to;
        }
        from = from > 0 ? from - 1 : 0;
        to = to < FX_W - 1 ? to + 1 : FX_W - 1;
        for (int x = from; x <= to; x++) {
            const int i = r * FX_W + x;
            const uint8_t c = fb[i];
            if ((canvas[i] && !(board_look[c] & LOOK_CASE)) || c == BOARD_GLOW) {
                continue;
            }
            if ((x > 0 && fb[i - 1] == BOARD_GLOW) || (x < FX_W - 1 && fb[i + 1] == BOARD_GLOW) ||
                (r > 0 && fb[i - FX_W] == BOARD_GLOW) || (r < FX_H - 1 && fb[i + FX_W] == BOARD_GLOW)) {
                fb[i] = BOARD_GLOW + 1;
            }
        }
    }
}

/* Streaks behind the edges, `length` pixels the way the picture is moving
 * from (`way` 1: they trail to the right), on the backdrop. */
static void board_trails(uint8_t *fb, int length, int way) {
    for (int y = 0; y < FX_H; y++) {
        /* an edge is on a solid: none on the row, nothing to trail */
        const uint32_t *ids = (const uint32_t *)(canvas + y * FX_W);
        uint32_t any = 0;
        for (int g = 0; g < FX_W / 4; g++) {
            any |= ids[g];
        }
        if (!any) {
            continue;
        }
        int left = 0;
        for (int k = 0; k < FX_W; k++) {
            const int x = way > 0 ? k : FX_W - 1 - k, i = y * FX_W + x;
            const uint8_t c = fb[i];
            if (c >= BOARD_EDGE && c < BOARD_EDGE + SHOW_MATS) {
                left = length;
            } else if (left > 0) {
                if (!canvas[i]) {
                    const int level = (length - left) * BOARD_TRAILS / length;
                    fb[i] = (uint8_t)(BOARD_TRAIL + level);
                }
                left--;
            }
        }
    }
}

/* Whether pixel i (at x, y) is on the edge of its solid. */
static inline bool board_rim(int x, int y, int i) {
    const uint8_t id = canvas[i];
    return (x > 0 && canvas[i - 1] < id) || (x < FX_W - 1 && canvas[i + 1] < id) ||
           (y > 0 && canvas[i - FX_W] < id) || (y < FX_H - 1 && canvas[i + FX_W] < id);
}

/* Each colour a tone lighter, into board_own's `lighter`: a face's, or the
 * backdrop's (lit or in shadow); anything else as it is. */
static void board_lighter(void) {
    uint8_t *const lighter = OWN(board_own)->lighter;
    for (int c = 0; c < 256; c++) {
        const int bg = c >= SHOW_SHADOWED ? c - SHOW_SHADOWED : c - SHOW_BG;
        const bool up = c >= SHOW_MAT && c < SHOW_INK ? c - SHOW_MAT - board_mat_of[c] * SHOW_BANDS < BAND_GLINT
                                                       : c < SHOW_MAT && bg >= 0 && bg < BOARD_STAR_N - 1;
        lighter[c] = (uint8_t)(up ? c + 1 : c);
    }
}

/*
 * Powering up, `t` 30ths of a second in, from (cx, cy): like a 90s game's
 * charge on an old set. For a moment the whole picture comes up a tone; a
 * ring of light swells out from the key, pushing the picture aside as it
 * passes; and every row sways, as a set's picture did on a surge, settling
 * as the ring fades. Timed by `t`, so it goes at the same pace however
 * quickly frames come.
 */
static void board_power_draw(uint8_t *fb, float cx, float cy, float t) {
    const float k = t / BOARD_POWER, fade = (1 - k) * (1 - k);
    const float ring = 6 + t * 7, width = 7, push = 4 * fade, sway = 2.5f * fade;
    const float outer = (ring + width) * (ring + width), inner = ring > width ? (ring - width) * (ring - width) : 0;
    const bool flash = t < 3;
    const uint8_t *const lighter = OWN(board_own)->lighter;
    uint8_t row[FX_W];
    for (int y = 0; y < FX_H; y++) {
        uint8_t *const out = fb + y * FX_W;
        memcpy(row, out, FX_W);
        /* the row swayed */
        const int shift = clamp_int((int)lroundf(sway * sinf(y * 0.3f - t * 0.9f)), -8, 8);
        if (shift > 0) {
            memcpy(out + shift, row, FX_W - shift);
            memset(out, row[0], shift);
        } else if (shift < 0) {
            memcpy(out, row - shift, FX_W + shift);
            memset(out + FX_W + shift, row[FX_W - 1], -shift);
        }
        /* the ring where it crosses the row, either side of the key */
        const float dy = y + 0.5f - cy, dy2 = dy * dy;
        if (dy2 < outer) {
            const float reach = sqrtf(outer - dy2), hole = dy2 < inner ? sqrtf(inner - dy2) : 0;
            for (int side = -1; side <= 1; side += 2) {
                const int a = (int)(cx + side * hole), b = (int)(cx + side * reach);
                const int x0 = clamp_int(a < b ? a : b, 0, FX_W - 1), x1 = clamp_int(a < b ? b : a, 0, FX_W - 1);
                for (int x = x0; x <= x1; x++) {
                    const float dx = x + 0.5f - cx, off = fabsf(sqrtf(dx * dx + dy2) - ring);
                    if (off < width) {
                        const float p = 1 - off / width;
                        const uint8_t c = row[clamp_int(x - shift - (int)((dx < 0 ? -push : push) * p), 0, FX_W - 1)];
                        out[x] = !flash && p > 0.35f ? lighter[c] : c;
                    }
                }
            }
        }
        /* and for a moment, all of it a tone up */
        for (int x = 0; flash && x < FX_W; x++) {
            out[x] = lighter[out[x]];
        }
    }
}

/* The shortcut, big, on a plate at the top, and the count beside it. */
static void board_label_draw(uint8_t *fb) {
    char count[5] = "";
    if (board_count > 1) {
        snprintf(count, sizeof(count), "x%u", board_count > 99 ? 99 : board_count);
    }
    const int len = (int)strlen(board_label), n = (int)strlen(count);
    const int w = len * 10 - 2 + (n ? 4 + n * 6 - 1 : 0), x = (FX_W - w) / 2, y = 16; /* under the frame rate, if that shows */
    const uint8_t rim = BOARD_EDGE + MAT_HOT + 2;
    for (int py = y - 4; py <= y + 17; py++) {
        for (int px = x - 5; px <= x + w + 4; px++) {
            const bool edge = py == y - 4 || py == y + 17 || px == x - 5 || px == x + w + 4;
            plot(fb, px, py, edge ? rim : BOARD_DARK);
        }
    }
    big_text(fb, x, y, board_label, BOARD_LIGHT);
    for (int k = 0; k < n; k++) {
        glyph(fb, x + len * 10 + 2 + k * 6, y + 7, count[k], rim);
    }
}

/* How small to draw the dongle's screen's picture for it to cover `px`
 * pixels: the biggest that has no more than about twice as many pixels
 * (more and some are skipped, a different few each frame, which flickers),
 * moving on a little past each size so it doesn't swap back and forth. */
static uint8_t board_thumb_level(float px) {
    uint8_t level = 0;
    while (level < 2 && (THUMB_W >> level) * (THUMB_H >> level) > 2 * px * (level < thumb_level ? 0.8f : 1)) {
        level++;
    }
    return level;
}

/* The dongle's own screen: the board flat from above, as Typist has it, in
 * Board's tones (each half's case and cover, its keys and knobs lit as they
 * are), into show_thumb, through the top left THUMB_W by THUMB_H of fb (the
 * frame is drawn over it next). The cases, covers and the rest stay as they
 * are, so they are only drawn again when a half's look changes (and at the
 * start); otherwise only the keys are, over the last picture. */
#define THUMB_TONE(mat, k) ((uint8_t)(SHOW_MAT + (mat) * SHOW_BANDS + (k)))
static void board_thumb(uint8_t *fb, const struct fx_input *in, uint8_t level) {
    stages_held = true; /* all of it is SCR */
    const struct view *v = &thumb_view;
    float pts[2 * 48];
    int8_t looks[2];
    for (int right = 0; right < 2; right++) {
        const struct fx_part half = {.kind = right ? FX_PART_RIGHT : 0};
        looks[right] = (int8_t)show_away(in, &half, -1); /* -1: up */
    }
    bool hot = looks[0] >= 0 || looks[1] >= 0;
    const int w = THUMB_W >> level, h = THUMB_H >> level, margin = 2 >> level;
    if (looks[0] != thumb_looks[0] || looks[1] != thumb_looks[1] || level != thumb_level) {
        thumb_looks[0] = looks[0];
        thumb_looks[1] = looks[1];
        thumb_level = level;
        show_thumb_w = (uint8_t)w;
        show_thumb_h = (uint8_t)h;
        thumb_view = shape_view(margin, margin, w - 2 * margin, h - 2 * margin, 4 >> level, true);
        for (int y = 0; y < h; y++) {
            fx_fill(fb + y * FX_W, SHOW_BG, w);
        }
        for (int right = 0; right < 2; right++) {
            const int away = looks[right]; /* a half that isn't connected all in its look */
            fill_poly(fb, pts, outline_px(v, shape->outline, shape->n_outline < 48 ? shape->n_outline : 48, right, pts),
                      THUMB_TONE(away < 0 ? MAT_CASE : away, 1));
            if (shape->cover) {
                fill_poly(fb, pts, outline_px(v, shape->cover, shape->n_cover < 48 ? shape->n_cover : 48, right, pts),
                          THUMB_TONE(away < 0 ? MAT_COVER : away, 2));
            }
        }
        for (int i = 0; i < shape->n_extras; i++) {
            const struct fx_part *p = &shape->extras[i];
            for (int right = 0; right < ((p->kind & FX_PART_BOTH) ? 2 : 1); right++) {
                const bool screen = (p->kind & FX_PART_KIND) == FX_PART_SCREEN;
                part_quad(v, p, right || (p->kind & FX_PART_RIGHT), 0.5f, pts);
                fill_poly(fb, pts, 4, screen ? THUMB_TONE(MAT_SCREEN, 1) : THUMB_TONE(MAT_RUBBER, 2));
            }
        }
    } else {
        for (int y = 0; y < h; y++) {
            fx_copy(fb + y * FX_W, show_thumb[y], w);
        }
    }
    for (int key = 0; key < shape->n_keys; key++) {
        const struct fx_part *p = &shape->keys[key];
        int mat = (p->kind & FX_PART_KIND) != FX_PART_KEY || (p->kind & FX_PART_EXTRA) ? MAT_EXTRA : MAT_CAP;
        show_key_state(in, key, &mat);
        mat = show_away(in, p, mat);
        hot |= mat >= MAT_HOT;
        if (level < 2) {
            part_quad(v, p, p->kind & FX_PART_RIGHT, level ? 0.2f : 0.6f, pts);
            fill_poly(fb, pts, 4, THUMB_TONE(mat, 3));
        } else { /* a key about a pixel across: a dot, so none is lost */
            part_quad(v, p, p->kind & FX_PART_RIGHT, 0, pts);
            fb[(int)((pts[1] + pts[5]) * 0.5f) * FX_W + (int)((pts[0] + pts[4]) * 0.5f)] = THUMB_TONE(mat, 3);
        }
    }
    for (int y = 0; y < h; y++) {
        fx_copy(show_thumb[y], fb + y * FX_W, w);
    }
    OWN(board_own)->thumb_hot = hot;
    stages_held = false;
}

/* About how many of the picture's pixels the dongle's screen covers with
 * the camera as it is: the area inside its corners on the picture, times
 * how much of the box round them is on the picture; none when it faces
 * away, all when a corner is behind the camera. */
static float board_screen_px(void) {
    float at[3], up[3], c[3];
    dongle_screen(at, up);
    const float n[3] = {0, -up[2], up[1]}, to[3] = {cam.pos[0] - at[0], cam.pos[1] - at[1], cam.pos[2] - at[2]};
    if (dot3(n, to) <= 0) {
        return 0;
    }
    float xy[4][2], left = 1e9f, right = -1e9f, top = 1e9f, bottom = -1e9f, area = 0;
    for (int i = 0; i < 4; i++) {
        const float across = (i == 1 || i == 2 ? 0.5f : -0.5f) * DONGLE_SCREEN_W;
        const float high = (i < 2 ? 0.5f : -0.5f) * DONGLE_SCREEN_H;
        const float p[3] = {at[0] + across, at[1] + up[1] * high, at[2] + up[2] * high};
        to_cam(p, c);
        if (c[2] < SHOW_NEAR) {
            return FX_W * FX_H;
        }
        xy[i][0] = FX_W * 0.5f + cam.focal * c[0] / c[2];
        xy[i][1] = FX_H * 0.5f - cam.focal * c[1] / c[2];
        left = xy[i][0] < left ? xy[i][0] : left;
        right = xy[i][0] > right ? xy[i][0] : right;
        top = xy[i][1] < top ? xy[i][1] : top;
        bottom = xy[i][1] > bottom ? xy[i][1] : bottom;
    }
    if (right <= 0 || left >= FX_W || bottom <= 0 || top >= FX_H || right <= left || bottom <= top) {
        return 0;
    }
    for (int i = 0; i < 4; i++) {
        const int j = (i + 1) % 4;
        area += xy[i][0] * xy[j][1] - xy[j][0] * xy[i][1];
    }
    const float seen = ((right < FX_W ? right : FX_W) - (left > 0 ? left : 0)) *
                       ((bottom < FX_H ? bottom : FX_H) - (top > 0 ? top : 0));
    return fabsf(area) * 0.5f * seen / ((right - left) * (bottom - top));
}

/* --- Board's damage and the machine inside it ------------------------------ */

/*
 * The board is a machine in disguise. Every shortcut's lightning knocks
 * keycaps off (board_fliers): they tumble away, arcs crackling back to
 * their bare switches, and come back down, unless the damage has gone too
 * far: then they are lost to space and the switch under them shows chrome
 * and a red core (show_keys_taken). Damage (board_damage) builds with each
 * strike and heals slowly when you stop; past BOARD_EXPOSED the cases are
 * chrome too, and the dongle's screen turns into a face (board_face).
 * BOARD_ROBOT_FROM shortcuts in a row and it stands up (board_robot): the
 * dongle rises as a head and chest, the halves hang as arms, four ribbed
 * legs unfold, and it stalks through space, the camera low, until it
 * folds back down.
 *
 * Each moving part is drawn as it is but from a moved camera
 * (board_body_enter): the camera and lights taken into the part's own
 * space, so all of the drawing, culling and shading works unchanged.
 */
struct board_xf {
    float r[3][3]; /* its axes in the world: r[row][axis] */
    float t[3], s; /* world = s * r * local + t */
};

static void xf_ident(struct board_xf *x) {
    memset(x, 0, sizeof(*x));
    x->r[0][0] = x->r[1][1] = x->r[2][2] = 1;
    x->s = 1;
}

/* Turned `a` radians about its own axis `axis`. */
static void xf_turn(struct board_xf *x, int axis, float a) {
    const float c = cosf(a), sn = sinf(a);
    const int i = (axis + 1) % 3, j = (axis + 2) % 3;
    for (int k = 0; k < 3; k++) {
        const float ri = x->r[k][i], rj = x->r[k][j];
        x->r[k][i] = ri * c + rj * sn;
        x->r[k][j] = rj * c - ri * sn;
    }
}

static void xf_point(const struct board_xf *x, const float *l, float *w) {
    for (int k = 0; k < 3; k++) {
        w[k] = x->t[k] + x->s * (x->r[k][0] * l[0] + x->r[k][1] * l[1] + x->r[k][2] * l[2]);
    }
}

/* Moved so that its point `pivot` is at `at`. */
static void xf_place(struct board_xf *x, const float *pivot, const float *at) {
    float w[3];
    x->t[0] = x->t[1] = x->t[2] = 0;
    xf_point(x, pivot, w);
    for (int k = 0; k < 3; k++) {
        x->t[k] = at[k] - w[k];
    }
}

/* a then b: out = a(b(local)) */
static void xf_then(const struct board_xf *a, const struct board_xf *b, struct board_xf *out) {
    struct board_xf o;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            o.r[i][j] = a->r[i][0] * b->r[0][j] + a->r[i][1] * b->r[1][j] + a->r[i][2] * b->r[2][j];
        }
    }
    xf_point(a, b->t, o.t);
    o.s = a->s * b->s;
    *out = o;
}

/* Part of the way from a to b (the axes straightened again after). */
static void xf_blend(const struct board_xf *a, const struct board_xf *b, float k, struct board_xf *out) {
    struct board_xf o;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            o.r[i][j] = a->r[i][j] + (b->r[i][j] - a->r[i][j]) * k;
        }
        o.t[i] = a->t[i] + (b->t[i] - a->t[i]) * k;
    }
    o.s = a->s + (b->s - a->s) * k;
    /* Gram-Schmidt on the columns */
    float c0[3] = {o.r[0][0], o.r[1][0], o.r[2][0]}, c1[3] = {o.r[0][1], o.r[1][1], o.r[2][1]}, c2[3];
    norm3(c0);
    const float d = dot3(c0, c1);
    for (int i = 0; i < 3; i++) {
        c1[i] -= c0[i] * d;
    }
    norm3(c1);
    cross3(c0, c1, c2);
    for (int i = 0; i < 3; i++) {
        o.r[i][0] = c0[i];
        o.r[i][1] = c1[i];
        o.r[i][2] = c2[i];
    }
    *out = o;
}

static struct {
    float pos[3], r[3], u[3], f[3], light[3], back[3], eye[3];
} body_saved;

/* Draw what follows as if moved by x: the camera and lights taken into its space. */
static void board_body_enter(const struct board_xf *x) {
    memcpy(body_saved.pos, cam.pos, sizeof(cam.pos));
    memcpy(body_saved.r, cam.r, sizeof(cam.r));
    memcpy(body_saved.u, cam.u, sizeof(cam.u));
    memcpy(body_saved.f, cam.f, sizeof(cam.f));
    memcpy(body_saved.light, show_light, sizeof(show_light));
    memcpy(body_saved.back, show_back, sizeof(show_back));
    memcpy(body_saved.eye, show_half_eye, sizeof(show_half_eye));
    const float d[3] = {cam.pos[0] - x->t[0], cam.pos[1] - x->t[1], cam.pos[2] - x->t[2]};
    float *const dirs[7] = {cam.pos, cam.r, cam.u, cam.f, show_light, show_back, show_half_eye};
    const float *const from[7] = {d, body_saved.r, body_saved.u, body_saved.f, body_saved.light, body_saved.back, body_saved.eye};
    for (int v = 0; v < 7; v++) {
        for (int j = 0; j < 3; j++) {
            dirs[v][j] = x->r[0][j] * from[v][0] + x->r[1][j] * from[v][1] + x->r[2][j] * from[v][2];
        }
    }
    for (int j = 0; j < 3; j++) {
        cam.pos[j] /= x->s;
    }
}

static void board_body_leave(void) {
    memcpy(cam.pos, body_saved.pos, sizeof(cam.pos));
    memcpy(cam.r, body_saved.r, sizeof(cam.r));
    memcpy(cam.u, body_saved.u, sizeof(cam.u));
    memcpy(cam.f, body_saved.f, sizeof(cam.f));
    memcpy(show_light, body_saved.light, sizeof(show_light));
    memcpy(show_back, body_saved.back, sizeof(show_back));
    memcpy(show_half_eye, body_saved.eye, sizeof(show_half_eye));
}

/* A block from (x0, y0, z0) to (x1, y1, z1) (x0 < x1 and so on), in the
 * space being drawn. Its faces are square to the axes, so which face the
 * camera and their normals are plain, and its corners are taken to the
 * camera once for the three faces that show (the most drawn solid in the
 * fight: the bones and heads). */
static void board_block(uint8_t *fb, float x0, float y0, float z0, float x1, float y1, float z1, int mat) {
    const float lo[3] = {x0, y0, z0}, hi[3] = {x1, y1, z1};
    /* its faces, low x, high x, low y ...: corners (bits: x, y, z) round each */
    static const uint8_t faces[6][4] = {{0, 2, 6, 4}, {1, 5, 7, 3}, {0, 4, 5, 1}, {2, 3, 7, 6}, {0, 1, 3, 2}, {4, 6, 7, 5}};
    show_next();
    float c[8][3];
    uint8_t done = 0;
    for (int f = 0; f < 6; f++) {
        const int axis = f >> 1;
        if (f & 1 ? cam.pos[axis] <= hi[axis] : cam.pos[axis] >= lo[axis]) {
            continue; /* turned away */
        }
        float q[4][3];
        for (int i = 0; i < 4; i++) {
            const int k = faces[f][i];
            if (!(done >> k & 1)) {
                const float p[3] = {k & 1 ? x1 : x0, k & 2 ? y1 : y0, k & 4 ? z1 : z0};
                to_cam(p, c[k]);
                done |= (uint8_t)(1 << k);
            }
            memcpy(q[i], c[k], sizeof(q[i]));
        }
        float n[3] = {0, 0, 0};
        n[axis] = f & 1 ? 1 : -1;
        show_fill(fb, q, 4, show_tone(n, mat), FILL_SOLID, 0);
    }
}

/* A bone from a to b (world), ribbed like a spine: `n` vertebrae, thick
 * and thin, in chrome, a red core showing between. */
static void board_bone(uint8_t *fb, const float *a, const float *b, float r, int n) {
    struct board_xf x;
    float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const float len = sqrtf(dot3(d, d));
    if (len < 1) {
        return;
    }
    norm3(d);
    /* its z along the bone, x level */
    float side[3] = {d[1], -d[0], 0}, up[3];
    if (dot3(side, side) < 1e-4f) {
        side[0] = 1;
        side[1] = 0;
    }
    norm3(side);
    cross3(d, side, up);
    xf_ident(&x);
    for (int k = 0; k < 3; k++) {
        x.r[k][0] = side[k];
        x.r[k][1] = up[k];
        x.r[k][2] = d[k];
        x.t[k] = a[k];
    }
    board_body_enter(&x);
    if (n <= 1) {
        /* plain: a limb, a joint at its end */
        board_block(fb, -r * 0.7f, -r * 0.7f, 0, r * 0.7f, r * 0.7f, len, MAT_METAL);
        board_block(fb, -r, -r, len - r, r, r, len + r * 0.6f, MAT_METAL);
        board_body_leave();
        return;
    }
    const float step = len / n;
    /* the core first (it is inside): a strip turned to the camera, glowing
     * (its brightest tone, so the camera doesn't change it), then the
     * vertebrae far to near */
    const float v = sqrtf(cam.pos[0] * cam.pos[0] + cam.pos[1] * cam.pos[1]);
    if (v > 1) {
        const float sx = -cam.pos[1] / v * r * 0.35f, sy = cam.pos[0] / v * r * 0.35f;
        const float strip[4][3] = {{sx, sy, 0}, {sx, sy, len}, {-sx, -sy, len}, {-sx, -sy, 0}};
        float c[4][3];
        for (int i = 0; i < 4; i++) {
            to_cam(strip[i], c[i]);
        }
        show_next();
        show_fill(fb, c, 4, SHOW_MAT + MAT_DIAL * SHOW_BANDS + SHOW_BANDS - 1, FILL_SOLID, 0);
    }
    const bool from_far = dot3(cam.pos, (const float[3]){0, 0, 1}) < len / 2;
    for (int i = 0; i < n; i++) {
        const int k = from_far ? n - 1 - i : i;
        const float w = k % 2 ? r : r * 0.75f, z0 = k * step + step * 0.07f, z1 = (k + 1) * step - step * 0.07f;
        board_block(fb, -w, -w, z0, w, w, z1, MAT_METAL);
    }
    board_body_leave();
}

/* --- the damage --- */
#define BOARD_FLIERS 8
#define FLY_BACK 54.0f     /* 30ths of a second up before a key comes back, */
#define FLY_HOME 22.0f     /* and coming back */
#define BOARD_EXPOSED 0.6f /* damage past which the cases are chrome and the dongle shows the face */
#define ROBOT_RISE 75.0f   /* 30ths of a second standing up (and folding back) */
#define FIGHT_FAST 0.65f   /* typing this fast (board_pace, about 45 wpm) */
#ifndef FIGHT_AFTER
#define FIGHT_AFTER 1800.0f /* for this long (30ths of a second: a minute) and they stand up to fight; */
#endif
#define FIGHT_SLOW 0.3f    /* slower than this (about 20 wpm), */
#define FIGHT_GIVE_UP 600.0f /* for this long (20 s) and they fold back down */
/* the end, after a knockout (30ths of a second in): the loser blown apart; the dongle's front
 * legs reach for the winner, lift it to its face, and it throws it at the camera or lunges to
 * bite; the glass cracks, then falls away over the board as it was */
#define END_GRAB 40.0f
#define END_LIFT 60.0f
#define END_HELD 90.0f
#define END_GO 102.0f
#define END_HIT 120.0f
#define END_CUT 142.0f
#define END_DONE 172.0f
enum { ROBOT_OFF, ROBOT_UP, ROBOT_FIGHT, ROBOT_DOWN, ROBOT_END };

static struct {
    float t; /* since it was knocked off; more than FLY_BACK + FLY_HOME: none */
    uint8_t key;
    bool lost; /* not coming back */
    uint32_t seed;
} board_fliers[BOARD_FLIERS];
static float board_damage; /* 0..1 */
#define DAMAGE_FAST 0.87f    /* shortcuts only add to it while typing this fast (board_pace, about 80 wpm), */
#define DAMAGE_HEAL 9000.0f  /* and it heals from all to none over this long otherwise (30ths of a second: 5 min) */
static float board_robot_t; /* 30ths of a second since it stood up; < 0 not */
static uint8_t board_phase;  /* ROBOT_* */
static float board_phase_t;  /* into it */
static float board_fast, board_slow; /* how long the typing has been fast, or slow while they fight */
static int8_t board_winner = -1;
static bool board_bite;      /* the end: the dongle bites at the camera, rather than throws */
static float board_crack[3]; /* where the glass cracks (x, y), and its pattern's seed */
static float board_robot_k; /* 0 flat .. 1 standing */
static float board_walk;    /* the stride's phase, radians */
static float board_stomp;   /* a foot just came down: the camera shakes */

enum { BODY_LEFT, BODY_RIGHT, BODY_DONGLE, BODIES };
static struct board_xf board_body[BODIES];

/* Key `key`'s half's body. */
static const struct board_xf *board_half_xf(int key) {
    return &board_body[key < shape->n_keys && (shape->keys[key].kind & FX_PART_RIGHT) ? BODY_RIGHT : BODY_LEFT];
}

/* Where key `key`'s cap is in the world, as its half has moved. */
static void board_key_world(int key, float *out) {
    float at[3];
    board_key_at(key, at);
    xf_point(board_half_xf(key), at, out);
}

/* A flier's body: tumbling off its switch and back. */
static void board_flier_xf(int n, struct board_xf *out) {
    const int key = board_fliers[n].key;
    uint32_t s = board_fliers[n].seed;
    const float vx = strike_rndf(&s) * 1.8f, vy = strike_rndf(&s) * 1.8f, vz = 3.2f + (strike_rndf(&s) + 1);
    const float wx = strike_rndf(&s) * 0.1f, wy = strike_rndf(&s) * 0.1f, wz = strike_rndf(&s) * 0.06f;
    const float t = board_fliers[n].t, u = board_fliers[n].lost || t < FLY_BACK ? t : FLY_BACK;
    const float home = board_fliers[n].lost || t < FLY_BACK ? 0 : show_ease((t - FLY_BACK) / FLY_HOME);
    float pivot[3], at[3];
    board_key_at(key, pivot);
    /* lost: left behind as the board flies on */
    const float drift = board_fliers[n].lost ? 0.004f * board_speed * u * u : 0;
    at[0] = pivot[0] + vx * u * (1 - home);
    at[1] = pivot[1] + (vy * u - drift) * (1 - home);
    at[2] = pivot[2] + (vz * u - 0.06f * u * u) * (1 - home);
    struct board_xf k;
    xf_ident(&k);
    xf_turn(&k, 0, wx * u * (1 - home));
    xf_turn(&k, 1, wy * u * (1 - home));
    xf_turn(&k, 2, wz * u * (1 - home));
    xf_place(&k, pivot, at);
    xf_then(board_half_xf(key), &k, out);
}

/* Knock key `key` and up to two of its neighbours off. */
static void board_knock(int key) {
    if (key >= shape->n_keys || key >= 64) {
        return;
    }
    const struct fx_part *p = &shape->keys[key];
    int picked[3] = {key, -1, -1}, n = 1;
    for (int tries = 0; tries < 12 && n < 3; tries++) {
        const int other = (int)(rnd() % shape->n_keys);
        const struct fx_part *q = &shape->keys[other];
        const int dx = q->x - p->x, dy = q->y - p->y;
        if (other != key && other != picked[1] && other < 64 && (q->kind & FX_PART_RIGHT) == (p->kind & FX_PART_RIGHT) &&
            dx * dx + dy * dy < 2 * 80 * 80 && rnd() % 2) {
            picked[n++] = other;
        }
    }
    for (int i = 0; i < n; i++) {
        const int k = picked[i];
        if (show_keys_off >> k & 1 || show_keys_taken >> k & 1) {
            continue;
        }
        /* the free slot, or the one nearest done */
        int slot = 0;
        for (int j = 1; j < BOARD_FLIERS; j++) {
            slot = board_fliers[j].t > board_fliers[slot].t ? j : slot;
        }
        if (board_fliers[slot].t <= FLY_BACK + FLY_HOME) {
            show_keys_off &= ~(1ull << board_fliers[slot].key);
        }
        board_fliers[slot].t = 0;
        board_fliers[slot].key = (uint8_t)k;
        board_fliers[slot].seed = rnd() | 1;
        board_fliers[slot].lost = board_damage > BOARD_EXPOSED && rnd() % 3;
        show_keys_off |= 1ull << k;
    }
}

/* The keys taken over: as the damage grows, more of them (the same ones
 * each time), lost keys always. */
static uint64_t board_lost;
static void board_damage_step(float step) {
    board_damage = clampf(board_damage - (board_pace < DAMAGE_FAST && board_robot_t < 0 ? step / DAMAGE_HEAL : 0), 0, 1);
    if (board_damage < 0.25f) {
        board_lost = 0; /* healed */
    }
    show_keys_off = 0;
    for (int n = 0; n < BOARD_FLIERS; n++) {
        board_fliers[n].t += step;
        const bool flying = board_fliers[n].t <= (board_fliers[n].lost ? 4 * FLY_BACK : FLY_BACK + FLY_HOME);
        if (board_fliers[n].lost && board_fliers[n].t > 0) {
            board_lost |= 1ull << board_fliers[n].key;
        }
        if (flying && !board_fliers[n].lost) {
            show_keys_off |= 1ull << board_fliers[n].key;
        }
    }
    show_keys_taken = board_lost;
    for (int k = 0; k < shape->n_keys && k < 64; k++) {
        if (hashf(k, 77) < (board_damage - 0.3f) * 0.8f) {
            show_keys_taken |= 1ull << k;
        }
    }
    show_case_mat = board_damage > BOARD_EXPOSED + 0.25f || board_robot_k > 0.5f ? MAT_METAL : MAT_CASE;
}

/* --- the fight --- */
/*
 * Each half stands up as a mech, its keys its chest, a chrome head with a
 * red visor on top, ribbed arms and legs, and the two fight: typing on a
 * half throws its mech's punch (a shortcut a heavy one), and each hit
 * strikes the other's keys with lightning and knocks its caps off. The
 * dongle looms behind them, huge on four spider legs, its face on its
 * screen, breathing and turning to whoever was just hit. The camera
 * sweeps round as a 90s battle scene's, with fixed cuts to the hit, to
 * low under the dongle's face, and over its shoulder.
 */
#define FIGHT_D 520.0f     /* each mech from the middle */
#define MECH_HIP 300.0f    /* its hips' height */
#define MECH_THIGH 175.0f
#define MECH_SHIN 185.0f
#define MECH_UPPER 165.0f
#define MECH_FORE 175.0f
#define MECH_TURN 0.75f    /* each turned this far (radians) toward the camera from facing the other */
#define ATTACK 16.0f       /* a punch, 30ths of a second: wind up, out, back */
#define BOARD_GLOOM 1.4f  /* how much darker the fight is, in tones (show_dim) */
#define BOSS_SCALE 4.0f
#define BOSS_Y 1500.0f     /* the dongle's middle, behind the fight */
#define BOSS_HIGH 640.0f   /* its underside */
#define BONES 24

static struct {
    float attack; /* into its punch, or < 0 */
    float hit;    /* 1 just hit, fading */
    bool heavy;
    uint8_t arm;  /* which arm punches */
    float hp;     /* 1 fresh, 0 knocked out */
} board_mech[2];
static struct board_xf board_carry[2]; /* each mech moved as a whole: the loser blown off, the winner carried */
static int8_t board_victim = -1; /* the last hit, for the dongle to look at */
static float board_shot_t;       /* the fight's camera: into this shot, */
static uint8_t board_shot_kind;  /* and which (FIGHT_SHOT_*) */
enum { FIGHT_WIDE, FIGHT_HIT, FIGHT_BOSS, FIGHT_OVER, FIGHT_LOW, FIGHT_SHOTS };
static int8_t board_shot_side = 1; /* which side the shot is from */
#define FIGHT_HOLD 180.0f  /* a shot held this long (30ths of a second), */
#define FIGHT_HIT_HOLD 45.0f /* a cut to a hit this long */
/* the bones this frame: ends (world), how thick, ribbed */
static struct {
    int16_t a[3], b[3];
    uint8_t r, ribs;
} board_bones[BONES];
static uint8_t board_n_bones;

static void bone_add(const float *a, const float *b, float r, int ribs) {
    if (board_n_bones >= BONES) {
        return;
    }
    for (int k = 0; k < 3; k++) {
        board_bones[board_n_bones].a[k] = (int16_t)clampf(a[k], -32000, 32000);
        board_bones[board_n_bones].b[k] = (int16_t)clampf(b[k], -32000, 32000);
    }
    board_bones[board_n_bones].r = (uint8_t)r;
    board_bones[board_n_bones++].ribs = (uint8_t)ribs;
}

/* Two bones from a reaching for `to` (pulled in if too far), the joint
 * bent toward `hint`; adds both. */
static void bone_limb(const float *a, const float *to, float l1, float l2, const float *hint, float r, int ribs) {
    float d[3] = {to[0] - a[0], to[1] - a[1], to[2] - a[2]}, end[3], joint[3];
    float len = sqrtf(dot3(d, d));
    if (len < 1) {
        return;
    }
    norm3(d);
    len = fminf(len, (l1 + l2) * 0.98f);
    len = fmaxf(len, fabsf(l1 - l2) + 1);
    for (int k = 0; k < 3; k++) {
        end[k] = a[k] + d[k] * len;
    }
    const float along = (l1 * l1 - l2 * l2 + len * len) / (2 * len), h = sqrtf(fmaxf(l1 * l1 - along * along, 0));
    float perp[3] = {hint[0], hint[1], hint[2]};
    const float in = dot3(perp, d);
    for (int k = 0; k < 3; k++) {
        perp[k] -= d[k] * in;
    }
    norm3(perp);
    for (int k = 0; k < 3; k++) {
        joint[k] = a[k] + d[k] * along + perp[k] * h;
    }
    bone_add(a, joint, r, ribs);
    bone_add(joint, end, r * 0.85f, ribs);
}

/* Mech `i`'s root: where it stands, turned to the other and the camera. */
static void mech_root(int i, struct board_xf *x) {
    const float toward = i ? -1 : 1; /* the other is this way along x */
    const float a = board_mech[i].attack, lunge = a > 0.25f * ATTACK && a < 0.75f * ATTACK ? 1 : 0;
    const float back = board_mech[i].hit * 70;
    xf_ident(x);
    /* facing (sin h, -cos h): along x to the other, turned toward the camera at -y */
    xf_turn(x, 2, toward * (TWO_PI / 4 - MECH_TURN) + 0.15f * board_mech[i].hit * toward);
    const float o[3] = {0, 0, 0}, at[3] = {-toward * (FIGHT_D - 110 * lunge * board_robot_k + back), 0, 0};
    xf_place(x, o, at);
    xf_then(&board_carry[i], x, x);
}

/* Mech i is gone: blown apart, only its chest left tumbling away. */
static inline bool mech_gone(int i) { return board_phase == ROBOT_END && board_winner == 1 - i; }

/* Its chest (the half), standing: keys forward, thumbs down, leaning into a punch or back from a hit. */
static void mech_chest(int i, const struct board_xf *root, struct board_xf *out) {
    struct board_xf c;
    xf_ident(&c);
    /* local x across, y (the half's depth) up, z (its keys) forward (-y) */
    c.r[0][0] = 1;
    c.r[1][0] = 0;
    c.r[2][0] = 0;
    c.r[0][1] = 0;
    c.r[1][1] = 0;
    c.r[2][1] = 1;
    c.r[0][2] = 0;
    c.r[1][2] = -1;
    c.r[2][2] = 0;
    const float a = board_mech[i].attack;
    const float lean = (a >= 0 ? 0.25f * sinf(a / ATTACK * TWO_PI / 2) : 0) - 0.35f * board_mech[i].hit;
    struct board_xf turn;
    xf_ident(&turn);
    xf_turn(&turn, 0, lean);
    xf_then(&turn, &c, &c);
    const float sign = i ? 1 : -1, bob = 8 * sinf(board_walk * 2 + i);
    const float mid[3] = {sign * (show_gap + show_bw / 2), -show_bd / 2, SHOW_PCB / 2};
    const float at[3] = {0, 0, MECH_HIP + show_bd / 2 + 40 + bob};
    xf_place(&c, mid, at);
    xf_then(root, &c, out);
}

/* A point on mech i's chest: (u across, v up) from its middle, w out in front, in the world. */
static void mech_on(const struct board_xf *chest, int i, float u, float v, float w, float *out) {
    const float sign = i ? 1 : -1;
    const float l[3] = {sign * (show_gap + show_bw / 2) + u, -show_bd / 2 + v, SHOW_PCB / 2 + w};
    xf_point(chest, l, out);
}

/* Its head: a chrome block on its chest's top, a red visor across it. */
static void mech_head(int i, const struct board_xf *chest, struct board_xf *out) {
    float top[3];
    mech_on(chest, i, 0, show_bd / 2 + 10, 0, top);
    *out = *chest;
    /* in the chest's own space: just its middle moved to the top */
    const float o[3] = {0, 0, 0};
    xf_place(out, o, top);
}

/* The bones of mech i (legs, arms) and of the dongle's legs, into board_bones. */
static void board_fight_bones(void) {
    board_n_bones = 0;
    const float k = show_ease(board_robot_k * 1.6f - 0.4f); /* the limbs out once it is mostly up */
    if (k <= 0) {
        return;
    }
    for (int i = 0; i < 2; i++) {
        if (mech_gone(i)) {
            continue;
        }
        struct board_xf root, chest;
        mech_root(i, &root);
        mech_chest(i, &root, &chest);
        float fwd[3], up[3] = {0, 0, 1};
        const float lf[3] = {0, -1, 0};
        for (int c = 0; c < 3; c++) {
            fwd[c] = root.r[c][0] * lf[0] + root.r[c][1] * lf[1] + root.r[c][2] * lf[2];
        }
        /* legs: from under the chest, feet apart, one forward */
        for (int s = 0; s < 2; s++) {
            float hip[3], foot[3], hint[3];
            mech_on(&chest, i, (s ? 1 : -1) * show_bw * 0.25f, -show_bd / 2 - 10, 0, hip);
            const float fl[3] = {(s ? 1 : -1) * 120.0f, (s ? -1 : 1) * 70.0f, 0};
            xf_point(&root, fl, foot);
            for (int c = 0; c < 3; c++) {
                foot[c] = hip[c] + (foot[c] - hip[c]) * k;
                hint[c] = fwd[c] + up[c] * 0.3f;
            }
            bone_limb(hip, foot, MECH_THIGH * k + 1, MECH_SHIN * k + 1, hint, 26, 1);
        }
        /* arms: from the chest's top corners; guarding, or one punching at the other's chest */
        for (int s = 0; s < 2; s++) {
            float shoulder[3], fist[3], hint[3];
            const float side = s ? 1 : -1;
            mech_on(&chest, i, side * (show_bw / 2 + 25), show_bd / 2 - 40, 0, shoulder);
            mech_on(&chest, i, side * show_bw * 0.2f, show_bd * 0.25f, 170, fist);
            const float a = board_mech[i].attack;
            if (a >= 0 && s == board_mech[i].arm) {
                /* wound back, then out at the other's chest, then back */
                struct board_xf oroot, ochest;
                mech_root(1 - i, &oroot);
                mech_chest(1 - i, &oroot, &ochest);
                float target[3];
                mech_on(&ochest, 1 - i, 0, show_bd * 0.1f, 0, target);
                const float p = a / ATTACK, out = p < 0.25f ? -0.3f * p / 0.25f : p < 0.5f ? -0.3f + 1.3f * (p - 0.25f) / 0.25f
                                                                                    : 1 - (p - 0.5f) / 0.5f;
                for (int c = 0; c < 3; c++) {
                    fist[c] += (target[c] - fist[c]) * out;
                }
            }
            for (int c = 0; c < 3; c++) {
                fist[c] = shoulder[c] + (fist[c] - shoulder[c]) * k;
                hint[c] = -up[c] + side * root.r[c][0] * 0.6f;
            }
            bone_limb(shoulder, fist, MECH_UPPER * k + 1, MECH_FORE * k + 1, hint, 22, 1);
        }
    }
    /* the dongle's legs: spines, knees high, feet wide round it */
    for (int leg = 0; leg < 4; leg++) {
        const float sx = leg & 1 ? 1 : -1, sy = leg & 2 ? 1 : -1;
        float hip[3];
        const float under[3] = {sx * 70, DONGLE_FRONT + DONGLE_DEEP / 2 + sy * 50, 0};
        xf_point(&board_body[BODY_DONGLE], under, hip);
        const float stand[3] = {sx * 1150, BOSS_Y + sy * 620 + 30 * sinf(board_walk * 0.5f + leg), 0};
        float foot[3];
        const float hint[3] = {sx * 0.3f, 0, 1};
        for (int c = 0; c < 3; c++) {
            foot[c] = hip[c] + (stand[c] - hip[c]) * k;
        }
        /* at the end its front legs grab the winner, letting go as it goes */
        const float pt = board_phase_t, let_go = board_bite ? END_HELD : END_GO;
        const float g = board_phase != ROBOT_END || sy > 0 || board_winner < 0 ? 0
                        : pt < let_go ? show_ease((pt - END_GRAB) / (END_LIFT - END_GRAB))
                                      : 1 - show_ease((pt - let_go) / 10);
        if (g > 0) {
            float at[3];
            mech_on(&board_body[board_winner ? BODY_RIGHT : BODY_LEFT], board_winner, sx * show_bw * 0.45f, 0, 0, at);
            for (int c = 0; c < 3; c++) {
                foot[c] += (at[c] - foot[c]) * g;
            }
        }
        bone_limb(hip, foot, 900 * k + 1, 1100 * k + 1, hint, 52, 4);
        (void)0;
    }
}

/* Where each part is now: flat, or standing to fight, or part way, each
 * in its turn (the dongle rising first, then the halves). */
static void board_bodies_step(void) {
    for (int b = 0; b < BODIES; b++) {
        xf_ident(&board_body[b]);
    }
    if (board_robot_k <= 0) {
        board_n_bones = 0;
        return;
    }
    struct board_xf standing[BODIES];
    for (int i = 0; i < 2; i++) {
        struct board_xf root;
        mech_root(i, &root);
        mech_chest(i, &root, &standing[i ? BODY_RIGHT : BODY_LEFT]);
    }
    /* the dongle: huge, hunched over the fight, breathing, turning to whoever was hit */
    struct board_xf *d = &standing[BODY_DONGLE];
    xf_ident(d);
    d->s = BOSS_SCALE * (1 + 0.025f * sinf(board_walk * 0.6f));
    xf_turn(d, 2, board_victim < 0 ? 0 : board_victim ? -0.3f : 0.3f);
    xf_turn(d, 0, 0.3f + 0.04f * sinf(board_walk * 0.6f));
    float at[3] = {0, BOSS_Y, BOSS_HIGH};
    const float bottom[3] = {0, DONGLE_FRONT + DONGLE_DEEP / 2, 0};
    if (board_phase == ROBOT_END && board_bite && board_phase_t > END_HELD) {
        /* lunging at the camera, its face filling it */
        const float l = show_ease((board_phase_t - END_HELD) / (END_HIT - END_HELD));
        const float face[3] = {cam.pos[0] + cam.f[0] * 900, cam.pos[1] + cam.f[1] * 900, cam.pos[2] + cam.f[2] * 900 - 500};
        for (int c = 0; c < 3; c++) {
            at[c] += (face[c] - at[c]) * l;
        }
    }
    xf_place(d, bottom, at);
    static const float from[BODIES] = {0.3f, 0.3f, 0}, span[BODIES] = {0.7f, 0.7f, 0.7f};
    for (int b = 0; b < BODIES; b++) {
        struct board_xf flat;
        xf_ident(&flat);
        xf_blend(&flat, &standing[b], show_ease((board_robot_k - from[b]) / span[b]), &board_body[b]);
    }
    board_fight_bones();
}

/* Everything that moves, far to near: the dongle and the halves (flat:
 * the dongle first, it is behind), the heads and bones while they fight,
 * the fliers. */
static void board_draw_bodies(uint8_t *fb, const struct fx_input *in) {
    struct { float depth; int8_t what; } list[BODIES + 2 + BONES + BOARD_FLIERS];
    enum { HEAD = BODIES, BONE = BODIES + 2, FLIER = BONE + BONES };
    int n = 0;
    struct board_xf heads[2];
    for (int b = 0; b < BODIES; b++) {
        float mid[3];
        const float local[3] = {b == BODY_DONGLE ? 0 : (b == BODY_LEFT ? -1 : 1) * (show_gap + show_bw / 2),
                                b == BODY_DONGLE ? DONGLE_FRONT + DONGLE_DEEP / 2 : -show_bd / 2,
                                b == BODY_DONGLE ? DONGLE_HIGH / 2 : SHOW_PCB / 2};
        xf_point(&board_body[b], local, mid);
        const float d[3] = {mid[0] - cam.pos[0], mid[1] - cam.pos[1], mid[2] - cam.pos[2]};
        list[n].depth = board_robot_k > 0 ? dot3(d, d) : b == BODY_DONGLE ? 1e12f : 1e10f + d[0] * d[0];
        list[n++].what = (int8_t)b;
    }
    if (board_robot_k > 0.6f) {
        for (int i = 0; i < 2; i++) {
            mech_head(i, &board_body[i ? BODY_RIGHT : BODY_LEFT], &heads[i]);
            if (mech_gone(i)) {
                continue;
            }
            const float d[3] = {heads[i].t[0] - cam.pos[0], heads[i].t[1] - cam.pos[1], heads[i].t[2] - cam.pos[2]};
            list[n].depth = dot3(d, d);
            list[n++].what = (int8_t)(HEAD + i);
        }
    }
    for (int b = 0; b < board_n_bones; b++) {
        const float m[3] = {(board_bones[b].a[0] + board_bones[b].b[0]) * 0.5f - cam.pos[0],
                            (board_bones[b].a[1] + board_bones[b].b[1]) * 0.5f - cam.pos[1],
                            (board_bones[b].a[2] + board_bones[b].b[2]) * 0.5f - cam.pos[2]};
        list[n].depth = dot3(m, m);
        list[n++].what = (int8_t)(BONE + b);
    }
    for (int f = 0; f < BOARD_FLIERS; f++) {
        if (board_fliers[f].t <= (board_fliers[f].lost ? 4 * FLY_BACK : FLY_BACK + FLY_HOME)) {
            struct board_xf x;
            board_flier_xf(f, &x);
            const float d[3] = {x.t[0] - cam.pos[0], x.t[1] - cam.pos[1], x.t[2] - cam.pos[2]};
            list[n].depth = board_robot_k > 0 ? dot3(d, d) : 0; /* flat: on top of the board, nearest */
            list[n++].what = (int8_t)(FLIER + f);
        }
    }
    /* far to near (an insertion sort: there are few) */
    for (int i = 1; i < n; i++) {
        for (int j = i; j > 0 && list[j - 1].depth < list[j].depth; j--) {
            const __typeof__(list[0]) t = list[j];
            list[j] = list[j - 1];
            list[j - 1] = t;
        }
    }
    show_upright = board_robot_k > 0.3f;
    show_dim = board_robot_k * BOARD_GLOOM;
    for (int i = 0; i < n; i++) {
        const int w = list[i].what;
        if (w < BODIES) {
            board_body_enter(&board_body[w]);
            if (w == BODY_DONGLE) {
                show_dongle(fb);
                stage("DGL");
            } else {
                show_half(fb, in, w == BODY_LEFT ? 1 : -1);
            }
            board_body_leave();
        } else if (w < BONE) {
            /* the head, in its chest's space: a block, a visor across its front */
            const int h = w - HEAD;
            board_body_enter(&heads[h]);
            if (!show_ball_off((const float[3]){0, 55, 0}, 90)) {
                board_block(fb, -55, 0, -45, 55, 110, 45, MAT_METAL); /* (its y up, z out in front) */
                board_block(fb, -48, 58, 38, 48, 78, 54, MAT_DIAL);
            }
            board_body_leave();
        } else if (w < FLIER) {
            const int b = w - BONE;
            const float a[3] = {board_bones[b].a[0], board_bones[b].a[1], board_bones[b].a[2]};
            const float e[3] = {board_bones[b].b[0], board_bones[b].b[1], board_bones[b].b[2]};
            const float mid[3] = {(a[0] + e[0]) / 2, (a[1] + e[1]) / 2, (a[2] + e[2]) / 2};
            const float half[3] = {e[0] - mid[0], e[1] - mid[1], e[2] - mid[2]};
            if (!show_ball_off(mid, sqrtf(dot3(half, half)) + board_bones[b].r * 1.8f)) {
                board_bone(fb, a, e, board_bones[b].r, board_bones[b].ribs);
            }
        } else {
            struct board_xf x;
            const int f = w - FLIER;
            board_flier_xf(f, &x);
            board_body_enter(&x);
            show_part(fb, in, &shape->keys[board_fliers[f].key], board_fliers[f].key);
            board_body_leave();
        }
    }
}

/* Arcs from each knocked-off key back to its switch, crackling on and off. */
static void board_arcs(uint8_t *fb) {
    for (int f = 0; f < BOARD_FLIERS; f++) {
        const float t = board_fliers[f].t;
        if (t < 2 || t > (board_fliers[f].lost ? 30 : FLY_BACK + FLY_HOME * 0.6f)) {
            continue;
        }
        uint32_t s = board_fliers[f].seed + (uint32_t)(t * 0.7f) * 0x9e3779b9u;
        s = s ? s : 1;
        if (strike_rndf(&s) < -0.3f) {
            continue; /* off this moment */
        }
        const int key = board_fliers[f].key;
        float slot[3], from[3], cap[3], x0, y0, x1, y1, d;
        part_point(slot, &shape->keys[key], 0, 0, SHOW_PCB + show_switch);
        xf_point(board_half_xf(key), slot, from);
        struct board_xf x;
        board_flier_xf(f, &x);
        board_key_at(key, cap);
        cap[2] -= show_cap / 2;
        float to[3];
        xf_point(&x, cap, to);
        for (int k = 0; k < 3; k++) {
            from[k] -= cam.pos[k];
            to[k] -= cam.pos[k];
        }
        if (board_project(from, &x0, &y0, &d) && board_project(to, &x1, &y1, &d)) {
            board_bolt(fb, x0, y0, x1, y1, &s, 0);
        }
    }
}

/* The dongle's screen as a face: eyes glaring red from under a brow, the
 * pupils on the camera, and a grille of chrome teeth chattering over a red
 * glow. Drawn into the picture the dongle's screen shows (show_thumb). */
static void board_face(float t) {
    uint8_t(*const p)[THUMB_W] = show_thumb;
    const uint8_t dark = BOARD_DARK, red = THUMB_TONE(MAT_DIAL, 3), hot = THUMB_TONE(MAT_DIAL, 4),
                  glow = THUMB_TONE(MAT_DIAL, 1), steel = THUMB_TONE(MAT_METAL, 3), shine = THUMB_TONE(MAT_METAL, 4),
                  shade = THUMB_TONE(MAT_METAL, 1);
    for (int y = 0; y < THUMB_H; y++) {
        memset(p[y], dark, THUMB_W);
    }
    /* where it looks: toward the camera, a little each way */
    const float look = clampf(dot3(cam.r, (const float[3]){1, 0, 0}) * 2, -2, 2);
    const float blink = fmodf(t, 140) < 4 ? 0.2f : 1;
    for (int e = 0; e < 2; e++) {
        const float cx = e ? 38.5f : 17.5f, cy = 17, rx = 9, ry = 6 * blink;
        for (int y = 8; y < 26; y++) {
            for (int x = (int)(cx - rx - 1); x <= (int)(cx + rx + 1); x++) {
                const float dx = (x + 0.5f - cx) / rx, dy = (y + 0.5f - cy) / ry;
                /* the brow cuts in, down toward the middle: angry */
                const float brow = (y + 0.5f) - (cy - ry * 0.4f + (e ? -1 : 1) * (x + 0.5f - cx) * 0.45f);
                if (dx * dx + dy * dy < 1 && brow > 0) {
                    const float px = (x + 0.5f - cx - look * 2.5f) / 2.2f, d2 = px * px;
                    p[y][x] = d2 < 0.3f ? dark : d2 < 1.2f ? hot : red;
                } else if (dx * dx + dy * dy < 1.6f && brow > -2) {
                    p[y][x] = glow; /* its glow round it */
                }
            }
        }
    }
    /* the teeth: two rows, the jaw chattering */
    const int gap = 1 + (int)(2.5f * (0.5f + 0.5f * sinf(t * 0.9f)) * (0.5f + 0.5f * sinf(t * 0.23f)));
    const int top = 31, mid = 37, w = 6;
    for (int y = top - 2; y < mid + gap + 7 && y < THUMB_H; y++) {
        for (int x = 8; x < 48; x++) {
            p[y][x] = glow;
        }
    }
    for (int i = 0; i < 7; i++) {
        const int x0 = 9 + i * w;
        for (int row = 0; row < 2; row++) {
            const int y0 = row ? mid + gap : top, y1 = row ? mid + gap + 5 : mid;
            for (int y = y0; y < y1 && y < THUMB_H; y++) {
                for (int x = x0; x < x0 + w - 1; x++) {
                    /* each tooth pointed at its tip */
                    const int tip = row ? y - y0 : y1 - 1 - y, in = x - x0;
                    if (tip == 0 && (in == 0 || in == w - 2)) {
                        continue;
                    }
                    p[y][x] = in == 0 ? shine : in == w - 2 ? shade : steel;
                }
            }
        }
    }
    show_thumb_w = THUMB_W;
    show_thumb_h = THUMB_H;
    thumb_looks[0] = thumb_looks[1] = -2; /* the board drawn again in it after */
    OWN(board_own)->thumb_hot = true;
}

/* A key on half `right` (0 left), at random. */
static int board_key_on(int right) {
    for (int tries = 0; tries < 20; tries++) {
        const int k = (int)(rnd() % shape->n_keys);
        if (((shape->keys[k].kind & FX_PART_RIGHT) != 0) == (right != 0) && k < 64) {
            return k;
        }
    }
    return 0;
}

/* Mech i throws a punch (`heavy`: a shortcut's). */
static void board_punch(int i, bool heavy) {
    if (board_mech[i].attack >= 0 || board_phase != ROBOT_FIGHT) {
        return;
    }
    board_mech[i].attack = 0;
    board_mech[i].heavy = heavy;
    board_mech[i].arm = (uint8_t)(rnd() & 1);
}

/* How much a landed punch takes off: at 90 wpm a fight lasts about a minute. */
#ifndef FIGHT_HIT_HP
#define FIGHT_HIT_HP 0.044f
#endif
#define FIGHT_BLOCKED 35 /* percent of punches blocked */

static void board_robot_begin(void) {
    board_robot_t = 0;
    board_phase = ROBOT_UP;
    board_phase_t = 0;
    board_walk = 0;
    board_winner = -1;
    board_slow = 0;
    for (int i = 0; i < 2; i++) {
        board_mech[i].attack = -1;
        board_mech[i].hit = 0;
        board_mech[i].hp = 1;
        xf_ident(&board_carry[i]);
    }
    board_shot_kind = FIGHT_WIDE;
    board_shot_side = (int8_t)(rnd() & 1 ? 1 : -1);
    board_shot_t = 0;
    board_crack[2] = 0;
}

/* The glass cracked where the winner or the dongle hit it, `t` 30ths of a
 * second on: a flash, then cracks out from the hit with rings between
 * them; once the board is back, the pieces falling away, each at its own
 * pace. */
static void board_crack_draw(uint8_t *fb, float t) {
    if (t < 2) {
        const uint8_t *const lighter = OWN(board_own)->lighter;
        for (int i = 0; i < PIXELS; i++) {
            fb[i] = lighter[lighter[fb[i]]];
        }
    }
    enum { N = 11, SEGS = 5 };
    const float cx = board_crack[0], cy = board_crack[1], fall = fmaxf(t - (END_CUT - END_HIT), 0);
    uint32_t seed = (uint32_t)board_crack[2];
    float ring[2][N][2];
    for (int i = 0; i < N; i++) {
        float a = i * (TWO_PI / N) + strike_rndf(&seed) * 0.25f, x = cx, y = cy;
        const float len = 75 + 45 * (strike_rndf(&seed) + 1), drop = fall * fall * 0.12f * (1 + i % 3);
        for (int k = 0; k < SEGS; k++) {
            a += strike_rndf(&seed) * 0.35f;
            const float nx = x + cosf(a) * len / SEGS, ny = y + sinf(a) * len / SEGS;
            line(fb, (int)x + 1, (int)(y + drop) + 1, (int)nx + 1, (int)(ny + drop) + 1, BOARD_INK);
            line(fb, (int)x, (int)(y + drop), (int)nx, (int)(ny + drop), BOARD_BOLT);
            if (k == 0 || k == 2) {
                ring[k / 2][i][0] = nx;
                ring[k / 2][i][1] = ny + drop;
            }
            x = nx;
            y = ny;
        }
    }
    for (int r = 0; r < 2; r++) {
        for (int i = 0; i < N; i++) {
            const int j = (i + 1) % N;
            if (strike_rndf(&seed) > 0.3f) {
                line(fb, (int)ring[r][i][0], (int)ring[r][i][1], (int)ring[r][j][0], (int)ring[r][j][1], BOARD_BOLT);
            }
        }
    }
    /* where it hit: crushed white */
    for (int y = -4; y <= 4 && fall == 0; y++) {
        for (int x = -4; x <= 4; x++) {
            if (x * x + y * y <= 16) {
                plot(fb, (int)cx + x, (int)cy + y, x * x + y * y > 9 ? BOARD_INK : BOARD_BOLT);
            }
        }
    }
}

static void board_robot_off(void) {
    board_robot_t = -1;
    board_phase = ROBOT_OFF;
    board_robot_k = 0;
    board_victim = -1;
    board_fast = 0;
    for (int i = 0; i < 2; i++) {
        xf_ident(&board_carry[i]);
    }
}

/* A mech's chest's middle in the world, as it is now. */
static void mech_middle(int i, float *out) {
    struct board_xf root, chest;
    mech_root(i, &root);
    mech_chest(i, &root, &chest);
    mech_on(&chest, i, 0, 0, 0, out);
}

/* The end, `pt` 30ths of a second after the knockout: where the loser and winner are carried. */
static void board_end_step(float pt, float s) {
    const int w = board_winner, l = 1 - w;
    if (pt <= s) {
        /* the knockout: lightning, keys blown off for good, a surge */
        for (int n = 0; n < 2; n++) {
            const int key = board_key_on(l);
            board_strikes[n].t = 0;
            board_strikes[n].key = (uint8_t)key;
            board_strikes[n].seed = rnd() | 1;
            board_knock(key);
            board_aim = (uint8_t)key;
        }
        board_power = 0;
        board_stomp = 2;
        board_victim = (int8_t)w;
        board_bite = rnd() & 1;
        /* the camera: still, in front, low, so what comes at it comes straight at it */
        board_now.target[0] = 0;
        board_now.target[1] = 450;
        board_now.target[2] = 650;
        board_now.yaw = 0;
        board_now.pitch = 6;
        board_now.dist = 2700;
        board_now.focal = 150;
        board_now.roll = 0;
    }
    /* the loser: its chest tumbling away, off and up */
    const float toward = l ? -1 : 1;
    struct board_xf *c = &board_carry[l];
    xf_ident(c);
    xf_turn(c, 1, pt * 0.09f * toward);
    xf_turn(c, 0, pt * 0.05f);
    float mid[3], at[3];
    xf_ident(&board_carry[l]);
    mech_middle(l, mid);
    xf_ident(c);
    xf_turn(c, 1, pt * 0.09f * toward);
    xf_turn(c, 0, pt * 0.05f);
    at[0] = mid[0] - toward * 16 * pt;
    at[1] = mid[1] + 9 * pt;
    at[2] = mid[2] + 14 * pt - 0.1f * pt * pt;
    xf_place(c, mid, at);
    if (pt >= END_HIT && board_crack[2] == 0) {
        board_crack[0] = FX_W / 2 + rndf() * 18;
        board_crack[1] = FX_H / 2 + rndf() * 12;
        board_crack[2] = (float)(rnd() % 60000 + 1);
        board_stomp = 2.5f;
    }
    /* the winner: lifted to the dongle's face, then thrown at the camera */
    struct board_xf *k = &board_carry[w];
    xf_ident(k);
    if (pt < END_LIFT) {
        return;
    }
    float from[3], face[3], up[3], held[3];
    mech_middle(w, from); /* with no carry */
    dongle_screen(mid, up);
    xf_point(&board_body[BODY_DONGLE], mid, face);
    held[0] = face[0] * 0.3f;
    held[1] = face[1] - 700;
    held[2] = face[2] - 350 + 20 * sinf(pt * 1.3f); /* shaken */
    float to[3];
    const float lift = show_ease((pt - END_LIFT) / (END_HELD - END_LIFT));
    for (int i = 0; i < 3; i++) {
        to[i] = from[i] + (held[i] - from[i]) * lift;
    }
    if (pt > END_GO && !board_bite) {
        /* thrown: faster and faster, straight at the lens, tumbling */
        const float f = clampf((pt - END_GO) / (END_HIT - END_GO), 0, 1), e = f * f;
        const float lens[3] = {cam.pos[0] + cam.f[0] * 160, cam.pos[1] + cam.f[1] * 160, cam.pos[2] + cam.f[2] * 160};
        for (int i = 0; i < 3; i++) {
            to[i] += (lens[i] - to[i]) * e;
        }
        xf_turn(k, 0, -e * 2.5f);
    } else if (pt > END_HELD && board_bite) {
        /* dropped as it lunges */
        const float f = pt - END_HELD;
        to[2] -= 0.6f * f * f;
    }
    xf_place(k, from, to);
}

/* Standing up, fighting, the end or folding back down; the camera as a battle scene's. */
static void board_robot_step(const struct fx_input *in) {
    const float s = in->step;
    board_robot_t += s;
    board_phase_t += s;
    board_walk += 0.075f * s;
    const float pt = board_phase_t;
    switch (board_phase) {
    case ROBOT_UP:
        board_robot_k = pt / ROBOT_RISE;
        if (pt >= ROBOT_RISE) {
            board_phase = ROBOT_FIGHT;
            board_phase_t = 0;
            board_robot_k = 1;
        }
        break;
    case ROBOT_DOWN:
        board_robot_k = 1 - pt / ROBOT_RISE;
        if (pt >= ROBOT_RISE) {
            board_robot_off();
            return;
        }
        break;
    case ROBOT_END:
        board_robot_k = 1;
        if (pt >= END_CUT) {
            /* back to the board as it was, healed: only the glass falling away is left */
            board_damage_reset();
            board_phase = ROBOT_END; /* (reset, but the glass is still to fall) */
            board_phase_t = pt;
            board_robot_t = -1;
            board_robot_k = 0;
            board_victim = -1;
            board_fast = 0;
            for (int i = 0; i < 2; i++) {
                xf_ident(&board_carry[i]);
            }
            board_wide(&board_now);
            return; /* board_phase stays ROBOT_END until the glass has fallen (board_crack_draw) */
        }
        board_end_step(pt, s);
        break;
    default:
        break;
    }

    if (board_phase == ROBOT_FIGHT) {
        /* typing slowly for a while: they give up and fold */
        board_slow = board_pace < FIGHT_SLOW ? board_slow + s : 0;
        if (board_slow > FIGHT_GIVE_UP) {
            board_phase = ROBOT_DOWN;
            board_phase_t = 0;
        }
        /* the typing throws the punches: each half its own mech's; and now and then on their own */
        for (int k = 0; k < in->n_keys; k++) {
            const int key = in->keys[k];
            board_punch(key < shape->n_keys && (shape->keys[key].kind & FX_PART_RIGHT) ? 1 : 0, in->combo_mods != 0);
        }
        if (rnd() % 1000 < (unsigned)(14 * s)) {
            board_punch((int)(rnd() & 1), false);
        }
    }
    for (int i = 0; i < 2; i++) {
        board_mech[i].hit *= powf(0.88f, s);
        if (board_mech[i].attack < 0) {
            continue;
        }
        const float was = board_mech[i].attack;
        board_mech[i].attack += s;
        if (was < 0.5f * ATTACK && board_mech[i].attack >= 0.5f * ATTACK && board_phase == ROBOT_FIGHT) {
            const int other = 1 - i;
            if (!board_mech[i].heavy && rnd() % 100 < FIGHT_BLOCKED) {
                board_mech[other].hit = 0.4f; /* blocked: a jolt, no more */
                board_stomp = 0.3f;
            } else {
                /* it lands: lightning on the other's keys, caps off */
                const int key = board_key_on(other);
                const int n = board_strikes[0].t < board_strikes[1].t;
                board_strikes[n].t = 0;
                board_strikes[n].key = (uint8_t)key;
                board_strikes[n].seed = rnd() | 1;
                board_knock(key);
                if (board_mech[i].heavy) {
                    board_knock(board_key_on(other));
                    board_power = 0;
                    board_aim = (uint8_t)key;
                }
                board_mech[other].hit = board_mech[i].heavy ? 1.6f : 1;
                board_mech[other].attack = -1; /* knocked out of its own */
                board_mech[other].hp -= FIGHT_HIT_HP * (board_mech[i].heavy ? 3 : 1);
                board_damage = clampf(board_damage + 0.008f, 0, 1); /* the longer they fight, the more is lost */
                board_victim = (int8_t)other;
                board_stomp = board_mech[i].heavy ? 1.5f : 0.8f;
                if (board_mech[i].heavy || rnd() % 10 == 0) {
                    board_shot_kind = FIGHT_HIT;
                    board_shot_t = 0;
                }
                if (board_mech[other].hp <= 0) {
                    /* knocked out: the end */
                    board_phase = ROBOT_END;
                    board_phase_t = 0;
                    board_winner = (int8_t)i;
                    board_mech[0].attack = board_mech[1].attack = -1;
                    board_end_step(0, s);
                }
            }
        }
        if (board_mech[i].attack >= ATTACK) {
            board_mech[i].attack = -1;
        }
    }
    board_stomp *= powf(0.8f, s);
    if (board_phase == ROBOT_END) {
        /* the camera stays put, shaking */
        board_now.roll = rndf() * 3 * board_stomp;
        if (board_bite && pt > END_HELD) {
            board_stomp = 0.6f; /* the ground shaking as it comes */
        }
        return;
    }

    /* the camera: fixed angles held a while, as in a survival horror game:
     * high in a corner, low on the floor, under the dongle's face, over its
     * shoulder; cut now and then to the one hit */
    board_shot_t += s;
    if (board_shot_t > (board_shot_kind == FIGHT_HIT ? FIGHT_HIT_HOLD : FIGHT_HOLD)) {
        static const uint8_t next[] = {FIGHT_WIDE, FIGHT_BOSS, FIGHT_LOW, FIGHT_OVER};
        const uint8_t was = board_shot_kind;
        do {
            board_shot_kind = next[rnd() % 4];
        } while (board_shot_kind == was);
        board_shot_side = (int8_t)(rnd() & 1 ? 1 : -1);
        board_shot_t = 0;
    }
    struct board_view v;
    const float shake = board_stomp, side = board_shot_side;
    v.focal = 150;
    v.roll = 0;
    if (board_robot_k < 1 || board_shot_kind == FIGHT_WIDE) {
        /* high in a corner, looking down on it */
        v.target[0] = 0;
        v.target[1] = 450;
        v.target[2] = 520;
        v.yaw = side * 38;
        v.pitch = 30;
        v.dist = 2700;
    } else if (board_shot_kind == FIGHT_HIT && board_victim >= 0) {
        float at[3];
        mech_on(&board_body[board_victim ? BODY_RIGHT : BODY_LEFT], board_victim, 0, 0, 0, at);
        /* between it and the middle, from its side, low */
        v.target[0] = at[0] * 0.6f;
        v.target[1] = at[1];
        v.target[2] = at[2] * 0.8f;
        v.yaw = (board_victim ? 1 : -1) * 30;
        v.pitch = 6;
        v.dist = 1350;
        v.roll = (board_victim ? 1 : -1) * 9;
    } else if (board_shot_kind == FIGHT_BOSS) {
        /* low, looking up into its face */
        v.target[0] = 0;
        v.target[1] = BOSS_Y - 300;
        v.target[2] = BOSS_HIGH + 450;
        v.yaw = side * 12;
        v.pitch = -12;
        v.dist = 1900;
        v.roll = -side * 6;
    } else if (board_shot_kind == FIGHT_LOW) {
        /* on the floor, the mechs towering, the dongle over them */
        v.target[0] = 0;
        v.target[1] = 300;
        v.target[2] = 560;
        v.yaw = side * 18;
        v.pitch = 1;
        v.dist = 2000;
        v.roll = side * 3;
    } else {
        /* from behind it, high and off to one side, down onto the fight: its
         * shoulder and a leg in the corner, not across the picture */
        v.target[0] = side * 150;
        v.target[1] = -200;
        v.target[2] = 300;
        v.yaw = 180 + side * 52;
        v.pitch = 50;
        v.dist = 3000;
    }
    for (int c = 0; c < 3; c++) {
        v.target[c] += rndf() * 16 * shake;
    }
    v.roll += rndf() * 4 * shake;
    /* a cut is a cut (only while fighting); otherwise eased */
    const bool cut = board_robot_k >= 1 && board_shot_t <= s;
    const float k = cut ? 1 : 1 - powf(0.92f, s);
    for (int c = 0; c < 3; c++) {
        board_now.target[c] += (v.target[c] - board_now.target[c]) * k;
    }
    board_now.yaw += (v.yaw - board_now.yaw) * k;
    board_now.pitch += (v.pitch - board_now.pitch) * k;
    board_now.dist += (v.dist - board_now.dist) * k;
    board_now.focal += (v.focal - board_now.focal) * k;
    board_now.roll += (v.roll - board_now.roll) * k;
}

static float board_clock; /* 30ths of a second */

static void board_damage_reset(void) {
    for (int i = 0; i < BOARD_FLIERS; i++) {
        board_fliers[i].t = 1000;
    }
    board_damage = 0;
    board_lost = 0;
    board_robot_t = -1;
    board_robot_k = 0;
    board_phase = ROBOT_OFF;
    board_fast = 0;
    board_clock = 0;
    for (int b = 0; b < BODIES; b++) {
        xf_ident(&board_body[b]);
    }
    show_keys_off = show_keys_taken = 0;
    show_case_mat = MAT_CASE;
}

static void board_frame(uint8_t *fb, const struct fx_input *in) {
    show_heat_step(in);
    const bool was_calm = board_quiet > BOARD_CALM;

    /* the pace: up with each key, and down at once when the keys stop */
    board_quiet += in->step;
    board_since += in->step;
    if (in->n_keys) {
        /* how fast, from the gap since the last key: 10 a second (120 wpm) flat out, 2 (20 wpm) not at all */
        const float gap = board_quiet / in->n_keys, speed = clampf(1 - (gap - 3) / 12, 0, 1);
        board_pace += (speed - board_pace) * 0.3f;
        board_quiet = 0;
    } else if (board_quiet > BOARD_CALM) {
        board_pace = clampf(board_pace - 0.06f * in->step, 0, 1);
    }

    /* shortcuts one after another: from the third, a power-up on its key */
    const bool powers = in->combo_mods && (board_count = board_since < BOARD_STREAK ? board_count + 1 : 1) >= BOARD_POWER_FROM;
    if (in->combo_mods) {
        board_since = 0;
    }
    if (powers) {
        board_power = 0;
        board_shown = BOARD_SHOWN;
        static const char mod_glyph[4] = {FX_GLYPH_CTRL, FX_GLYPH_ALT, FX_GLYPH_SHIFT, FX_GLYPH_GUI};
        static const uint8_t mod_bit[4] = {0x11, 0x44, 0x22, 0x88}; /* HID bits, left and right */
        int n = 0;
        for (int i = 0; i < 4; i++) {
            if (in->combo_mods & mod_bit[i]) {
                board_label[n++] = mod_glyph[i];
            }
        }
        snprintf(board_label + n, sizeof(board_label) - n, "%s", in->combo_key);
        if (board_robot_t < 0) { /* (fighting, the fight's camera has it) */
            board_cut(in->n_keys ? in->keys[in->n_keys - 1] : board_aim, true);
            board_shot += BOARD_POWER;
        }
    } else if (in->n_keys && (was_calm || board_shot <= 0) && board_robot_t < 0) {
        board_cut(in->keys[in->n_keys - 1], false);
    }
    board_shot -= in->step;
    board_clock += in->step;

    /* the damage: each shortcut knocks keys off and adds to it */
    if (in->combo_mods && board_robot_t < 0) {
        board_knock(in->n_keys ? in->keys[in->n_keys - 1] : board_aim);
        if (board_pace >= DAMAGE_FAST) { /* (typing normally, the caps fly off and come back) */
            board_damage = clampf(board_damage + (powers ? 0.22f : 0.12f), 0, 1);
        }
    }
    /* typing fast for a while: the halves stand up to fight */
    board_fast = board_pace > FIGHT_FAST ? board_fast + in->step : fmaxf(board_fast - in->step, 0);
    if (board_fast > FIGHT_AFTER && board_phase == ROBOT_OFF) {
        board_robot_begin();
    }
    /* after the end, the glass falling away over the board */
    if (board_phase == ROBOT_END && board_robot_t < 0) {
        board_phase_t += in->step;
        if (board_phase_t > END_DONE) {
            board_robot_off();
        }
    }
    board_damage_step(in->step);
    if (board_robot_t >= 0) {
        board_robot_step(in);
    }
    board_bodies_step();

    /* each shortcut strikes its key with lightning */
    if (in->combo_mods) {
        const int n = board_strikes[0].t < board_strikes[1].t;
        board_strikes[n].t = 0;
        board_strikes[n].key = in->n_keys ? in->keys[in->n_keys - 1] : board_aim;
        board_strikes[n].seed = rnd() | 1;
    }
    /* how fast through space: cruising, warp as the typing speeds up, more as it powers up */
    const float warp = board_power >= 0 && board_power < BOARD_POWER ? BOARD_SURGE
                                                                       : BOARD_CRUISE + (BOARD_WARP - BOARD_CRUISE) * board_pace * board_pace;
    board_speed += (warp - board_speed) * clampf(0.12f * in->step, 0, 1);
    board_flown += board_speed * in->step;

    /* the camera: drifting in its shot, or easing back to the whole board */
    const float s = in->step;
    if (board_robot_t >= 0) {
        /* board_robot_step moved it */
    } else if (board_quiet > BOARD_CALM) {
        board_pan += 0.006f * s;
        struct board_view wide;
        board_wide(&wide);
        const float k = 1 - powf(0.955f, s), slow = powf(0.8f, s);
        for (int c = 0; c < 3; c++) {
            board_now.target[c] += (wide.target[c] - board_now.target[c]) * k;
        }
        board_now.yaw += (wide.yaw - board_now.yaw) * k + board_drift.yaw * s;
        board_now.pitch += (wide.pitch - board_now.pitch) * k;
        board_now.dist += (wide.dist - board_now.dist) * k;
        board_now.focal += (wide.focal - board_now.focal) * k;
        board_now.roll += (wide.roll - board_now.roll) * k;
        board_drift.yaw *= slow;
    } else {
        board_now.yaw += board_drift.yaw * s;
        board_now.pitch = clampf(board_now.pitch + board_drift.pitch * s, 6, 70);
        board_now.dist += board_drift.dist * s;
        board_now.roll += board_drift.roll * s;
    }
    show_camera(board_now.target, board_now.yaw, board_now.pitch, board_now.dist, board_now.focal);
    if (board_now.roll) {
        const float a = board_now.roll * (TWO_PI / 360), c = cosf(a), sn = sinf(a);
        for (int i = 0; i < 3; i++) {
            const float r = cam.r[i], u = cam.u[i];
            cam.r[i] = r * c + u * sn;
            cam.u[i] = u * c - r * sn;
        }
    }

    /* the dongle's screen, while it is big enough on the picture for what
     * it shows to be seen. After the camera, so a cut to it shows it new. */
    const float screen_px = board_robot_k > 0 ? 0 : board_screen_px();
    if (board_damage > BOARD_EXPOSED || board_robot_k > 0) {
        board_face(board_clock);
    } else if (screen_px >= BOARD_THUMB_SEEN) {
        board_thumb(fb, in, board_thumb_level(screen_px));
    }
    stage("SCR");

    memset(canvas, 0, PIXELS);
    show_hot = false;
    show_id = 0;
    show_fringe_y0 = FX_H;
    show_fringe_y1 = -1;
    /* pulled back only: close up the picture is smoothed instead (fx_smooths) */
    show_fringing = !show_close && board_robot_k <= 0;
    /* the dongle, each half (its case and cover, CAS; the keys' shadows, SHD;
     * its keys and knobs, KEY), the legs and the keys knocked off */
    board_draw_bodies(fb, in);
    show_fringing = false;
    /* then space where no solid is, and the stars */
    board_floor(fb);
    stage("FLR");

    board_edges_draw(fb);
    board_glow(fb);
    const float swing = fabsf(board_drift.yaw);
    if (board_quiet <= BOARD_CALM && swing > 0.8f) {
        board_trails(fb, (int)clampf(swing * 3, 2, 8), board_drift.yaw > 0 ? 1 : -1);
    }
    stage("EDG"); /* the edges and glow */
    if (board_power >= 0 && board_power < BOARD_POWER) {
        float at[3], c[3];
        board_key_world(board_aim, at);
        to_cam(at, c);
        const float cx = c[2] > 1 ? FX_W / 2 + cam.focal * c[0] / c[2] : FX_W / 2;
        const float cy = c[2] > 1 ? FX_H / 2 - cam.focal * c[1] / c[2] : FX_H / 2;
        board_power_draw(fb, cx, cy, board_power);
        board_power += s;
        stage("PWR");
    }
    board_arcs(fb);
    board_strike_draw(fb);
    for (int n = 0; n < 2; n++) {
        board_strikes[n].t += s;
    }
    if (board_shown > 0) {
        board_label_draw(fb);
        board_shown -= s;
    }
    if (board_phase == ROBOT_END && board_phase_t >= END_HIT) {
        board_crack_draw(fb, board_phase_t - END_HIT);
    }
}


/* --- the list --------------------------------------------------------------- */

/* How far down the status text sits: in the bottom corners, clear of their
 * rounding. Typist, Status and Debug draw their own. */
#define CORNER_DROP 12

static const struct {
    const char *name;
    void (*start)(uint16_t *palette);
    void (*frame)(uint8_t *fb, const struct fx_input *in);
    /* its colours: a function that fills in the theme's, or else its own for
     * the status text over it (colors.h), the picture's being in `start` */
    void (*colors)(uint16_t *palette);
    const struct text_colors *text;
    struct fx_theme theme; /* how that text is set out, see fx.h: fx_theme adds the colours */
    bool debug;            /* see fx_is_debug */
    bool keys;             /* see fx_shows_keys */
    bool smooth;           /* see fx_smooths */
    uint8_t saver;         /* can be the screensaver: the way into it (FX_TR_*) */
    uint8_t odds;          /* see fx_saver_odds (0 as 1; FX_ODDS_ONLY: no other) */
} effects[] = {
    {"DEBUG", debug_start, debug_frame, debug_colors, NULL, {0}, .debug = true},
    {"STATUS", status_start, status_frame, debug_colors, NULL, {0}, .keys = true},
    {"TYPIST", keys_start, keys_frame, debug_colors, NULL, {0}, .keys = true},
    {"BOARD", board_start, board_frame, board_colors, NULL, {.dots = true, .drop = CORNER_DROP}, .smooth = true},
    {"WARP", warp_start, warp_frame, NULL, &warp_text, {.dots = true, .drop = CORNER_DROP}, .saver = FX_TR_HYPERSPACE},
    {"CODE", code_start, code_frame, NULL, &code_text, {.font = FX_FONT_PIXEL, .dots = true, .drop = CORNER_DROP}, .saver = FX_TR_MELT},
    {"LIFE", life_start, life_frame, NULL, &life_text, {.dots = true, .drop = CORNER_DROP}, .saver = FX_TR_INFECT},
    {"SHOWROOM", showroom_start, showroom_frame, NULL, &showroom_text, {.dots = true, .drop = CORNER_DROP},
     .saver = FX_TR_COLLAPSE, .smooth = true, .odds = FX_ODDS_ONLY /* while its photographic look is worked on */},
};
#define FX_COUNT ((int)(sizeof(effects) / sizeof(effects[0])))

int fx_count(void) { return FX_COUNT; }

const char *fx_name(int fx) { return fx >= 0 && fx < FX_COUNT ? effects[fx].name : ""; }

bool fx_is_debug(int fx) { return fx >= 0 && fx < FX_COUNT && effects[fx].debug; }

bool fx_shows_keys(int fx) { return fx >= 0 && fx < FX_COUNT && effects[fx].keys; }

bool fx_smooths(int fx) { return fx >= 0 && fx < FX_COUNT && effects[fx].smooth && show_close; }

/* The theme's colours for the status text: the symbol when the computer is
 * connected, and when it isn't. */
static struct color theme_accent(void) { return mix(scheme->text, scheme->bright, 205); }
static struct color theme_search(void) { return mix(scheme->label, scheme->text, 170); }

/* The status text over an animation: set out as the table has it, in the
 * animation's own colours or the theme's. */
const struct fx_theme *fx_theme(int fx) {
    static struct fx_theme themed;
    const int which = fx >= 0 && fx < FX_COUNT ? fx : 0;
    const struct text_colors *own = effects[which].text;

    themed = effects[which].theme;
    themed.ink = color565(own ? own->ink : scheme->text);
    themed.dim = color565(own ? own->dim : scheme->label);
    themed.accent = color565(own ? own->accent : theme_accent());
    themed.search = color565(own ? own->search : theme_search());
    themed.low = color565(own ? own->low : scheme->bad);
    /* around it: the theme's background on those in its colours, else black */
    themed.halo = own ? 0 : color565(scheme->bg);
    return &themed;
}

/* The fixed colours, and the theme's if the animation is in them. */
static void fill_colors(int fx, uint16_t *palette) {
    if (effects[fx].colors != NULL) {
        effects[fx].colors(palette);
    }
    palette[FX_BLACK] = color565(fixed_black);
    palette[FX_RED] = color565(fixed_red);
    palette[FX_GREY] = color565(fixed_grey);
    palette[FX_WHITE] = color565(fixed_white);
}

bool fx_recolor(int fx, uint16_t *palette) {
    if (fx < 0 || fx >= FX_COUNT || effects[fx].colors == NULL) {
        return false;
    }
    fill_colors(fx, palette);
    return true;
}

void fx_start(int fx, uint16_t *palette) {
    if (fx < 0 || fx >= FX_COUNT) {
        return;
    }
    memset(canvas, 0, PIXELS);
    memset(palette, 0, 256 * sizeof(palette[0]));
    effects[fx].start(palette);
    fill_colors(fx, palette);
}

void fx_frame(int fx, uint8_t *fb, const struct fx_input *in) {
    n_stages = 0;
    stage_at = fx_clock ? fx_clock() : 0;
    profile_track(in);
    away_clock = fmodf(away_clock + in->step, AWAY_FLASH * 100); /* half_look's flashing */
    if (fx >= 0 && fx < FX_COUNT) {
        effects[fx].frame(fb, in);
    }
}

/* --- a notice over the picture ------------------------------------------------ */

/* Letters twice the size. */
static void big_text(uint8_t *fb, int x, int y, const char *s, uint8_t color) {
    for (; *s; s++, x += 10) {
        const uint8_t *rows = fx_glyph_rows(*s);
        for (int dot = 0; rows != NULL && dot < 35; dot++) {
            if (rows[dot / 5] & (0x10 >> dot % 5)) {
                for (int d = 0; d < 4; d++) {
                    plot(fb, x + dot % 5 * 2 + (d & 1), y + dot / 5 * 2 + (d >> 1), color);
                }
            }
        }
    }
}

void fx_draw_notice(uint8_t *fb, const char *title, const char *detail) {
    const int title_w = 10 * (int)strlen(title) - 2, detail_w = 5 * (int)strlen(detail) - 1;
    const int w = (title_w > detail_w ? title_w : detail_w) + 12, h = *detail ? 35 : 24;
    const int left = (FX_W - w) / 2, top = (FX_H - h) / 2;

    for (int y = top; y < top + h; y++) {
        for (int x = left; x < left + w; x++) {
            const bool edge = y == top || y == top + h - 1 || x == left || x == left + w - 1;
            plot(fb, x, y, edge ? FX_GREY : FX_BLACK);
        }
    }
    big_text(fb, (FX_W - title_w) / 2, top + 5, title, FX_WHITE);
    for (int x = (FX_W - detail_w) / 2; *detail; detail++, x += 5) {
        glyph(fb, x, top + 23, *detail, FX_GREY);
    }
}

void fx_draw_rate(uint8_t *fb, int line, int lines, bool at_top, const char *text) {
    const int w = 5 * (int)strlen(text) + 3, left = 18, top = at_top ? 1 + line * 9 : FX_H - 1 - (lines - line) * 9;
    for (int y = top; y < top + 9; y++) {
        for (int x = left; x < left + w; x++) {
            plot(fb, x, y, FX_BLACK);
        }
    }
    for (int x = left + 2; *text; text++, x += 5) {
        glyph(fb, x, top + 1, *text, FX_WHITE);
    }
}

/* --- the screensaver's transitions: see fx.h ---------------------------------- */

int fx_saver_count(void) {
    int count = 0;
    for (int fx = 0; fx < FX_COUNT; fx++) {
        count += effects[fx].saver != FX_TR_NONE;
    }
    return count;
}

int fx_saver(int n) {
    for (int fx = 0; fx < FX_COUNT; fx++) {
        if (effects[fx].saver != FX_TR_NONE && n-- == 0) {
            return fx;
        }
    }
    return -1;
}

int fx_saver_way_in(int fx) { return fx >= 0 && fx < FX_COUNT ? effects[fx].saver : FX_TR_NONE; }

int fx_saver_odds(int fx) {
    if (fx < 0 || fx >= FX_COUNT) {
        return 0;
    }
    for (int other = 0; other < FX_COUNT; other++) {
        if (other != fx && effects[other].saver != FX_TR_NONE && effects[other].odds == FX_ODDS_ONLY) {
            return 0;
        }
    }
    return effects[fx].odds ? effects[fx].odds : 1;
}

/* How bright an RGB565 colour is, 0..255. */
static int brightness(uint16_t c) {
    return (((c >> 8) & 0xf8) * 2 + ((c >> 3) & 0xfc) * 5 + ((c << 3) & 0xf8)) / 8;
}

/* A colour dimmed to k/256 of itself. */
static uint16_t dimmed(uint16_t c, int k) {
    k = k < 0 ? 0 : k > 256 ? 256 : k;
    return (uint16_t)((((c >> 11) & 31) * k >> 8) << 11 | (((c >> 5) & 63) * k >> 8) << 5 | ((c & 31) * k >> 8));
}

/* The same, `k` 32nds of itself (0..32): coarser, but a few instructions
 * for a pixel (the three channels spread over a word, one multiply). */
static inline uint16_t dim32(uint16_t c, unsigned k) {
    uint32_t w = (c | (uint32_t)c << 16) & 0x07e0f81fu;
    w = (w * k >> 5) & 0x07e0f81fu;
    return (uint16_t)(w | w >> 16);
}

/* The same number every time for the same (x, y): what makes a block or a
 * row glitch together. */
static uint32_t hash(int x, int y) {
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

/* 0..1 */
static float hashf(int x, int y) { return (hash(x, y) & 0xffff) / 65536.0f; }

/* Smooth noise, 0..1: hashf at the whole numbers, eased between them. */
static float smooth_noise(float x, float y) {
    int xi = (int)x, yi = (int)y;
    float fx = x - xi, fy = y - yi;
    fx = fx * fx * (3 - 2 * fx);
    fy = fy * fy * (3 - 2 * fy);
    float a = hashf(xi, yi), b = hashf(xi + 1, yi), c = hashf(xi, yi + 1), d = hashf(xi + 1, yi + 1);
    return a + (b - a) * fx + (c - a) * fy + (a - b - c + d) * fx * fy;
}

static inline uint8_t pixel_at(const uint8_t *picture, int x, int y) {
    x = x < 0 ? 0 : x >= FX_W ? FX_W - 1 : x;
    y = y < 0 ? 0 : y >= FX_H ? FX_H - 1 : y;
    return picture[y * FX_W + x];
}

/* Red from one colour, green from another, blue from a third: a picture
 * whose colours have come apart. */
static inline uint16_t split_colors(uint16_t r, uint16_t g, uint16_t b) {
    return (uint16_t)((r & 0xf800) | (g & 0x07e0) | (b & 0x001f));
}

static float infect_was; /* `t` at the last step */

/* Melting: when each column starts to run, in 255ths of MELT_LAST. A column
 * takes the rest of the time (1 - MELT_LAST) to go, so the last is gone
 * just as the transition ends. */
#define MELT_LAST 0.58f
static uint8_t melt_from[FX_W];

void fx_transition_begin(int kind) {
    infect_was = -1;
    if (kind == FX_TR_MELT) {
        /* neighbours start near together, in runs; spread to use all the time */
        float from[FX_W], lo = 1, hi = 0;
        for (int x = 0; x < FX_W; x++) {
            from[x] = smooth_noise(x / 9.0f, 3) + 0.15f * hashf(x, 9);
            lo = from[x] < lo ? from[x] : lo;
            hi = from[x] > hi ? from[x] : hi;
        }
        for (int x = 0; x < FX_W; x++) {
            melt_from[x] = (uint8_t)(255 * (from[x] - lo) / (hi - lo + 0.001f));
        }
    }
}

float fx_transition_energy(int kind, float t) {
    /* hyperspace takes the stars up to light speed itself; Life just needs
     * to breed at a fair rate */
    return kind == FX_TR_HYPERSPACE ? t * t : kind == FX_TR_INFECT ? 0.3f : -1;
}

/*
 * Into Life. Each cell has a moment, which sweeps across the picture in
 * fronts (cells that came alone would die at once). When it comes, the cell
 * is born if the picture is bright there, and that bit of the picture goes;
 * so does any bit a living cell is on.
 */
static void infect_step(const struct fx_transition *tr) {
    for (int y = 0; y < LIFE_H; y++) {
        for (int x = 0; x < LIFE_W; x++) {
            const int cell = y * LIFE_W + x;
            uint8_t *old = &tr->old[y * 2 * FX_W + x * 2];
            const float at = 0.06f + 0.8f * smooth_noise(x / 11.0f, y / 11.0f) + 0.05f * hashf(x, y);
            bool eaten = canvas[cell] != 0;
            if (infect_was < at && at <= tr->t) {
                if (brightness(tr->old_palette[old[0]]) > 45 && (hash(x + 71, y + 13) & 1)) {
                    canvas[cell] = 251;
                }
                eaten = true;
            }
            if (eaten) {
                old[0] = old[1] = old[FX_W] = old[FX_W + 1] = FX_BLACK;
            }
        }
    }
    infect_was = tr->t;
}

void fx_transition_step(const struct fx_transition *tr) {
    if (tr->kind == FX_TR_INFECT) {
        infect_step(tr);
    } else if (tr->kind == FX_TR_MELT) {
        code_clear(); /* nothing is written until the picture has gone */
    } else if (tr->kind == FX_TR_COLLAPSE) {
        show_intro = tr->t; /* Showroom films its way in itself */
        show_intro_now = true;
    } else if (tr->kind == FX_TR_DETUNE) {
        show_out = tr->t * (FX_SAVER_OUT_MS / 1000.0f); /* and its way out */
        show_out_now = true;
    }
}

/*
 * Into Code. The picture runs down the screen like wax, column by column,
 * each stretching as it goes (the foot of a column falls faster than its
 * head) and swaying a little, with a dark lip at its top edge. Behind it is
 * the empty page.
 */
static void melt_row(const struct fx_transition *tr, int y, uint16_t *out) {
    const float sway = sinf(y * 0.2f + tr->t * 10) * 2.5f, stretch = 0.58f + 0.42f * y / FX_H;
    /* multiplied out, as a division by a constant is still a division */
    const float run = tr->t * (1 / (1 - MELT_LAST)), from = MELT_LAST / 255 / (1 - MELT_LAST), fall = 230 * stretch;
    for (int x = 0; x < FX_W; x++) {
        const float u = clampf(run - melt_from[x] * from, 0, 1);
        const float sy = y - u * u * fall;
        if (sy < 0) {
            out[x] = 0;
            continue;
        }
        if (u <= 0) {
            out[x] = tr->old_palette[tr->old[y * FX_W + x]]; /* not running yet */
            continue;
        }
        const uint16_t c = tr->old_palette[pixel_at(tr->old, x + (int)(sway * u), (int)sy)];
        out[x] = sy < 2 && u > 0 ? dimmed(c, 150) : c;
    }
}

static void infect_row(const struct fx_transition *tr, int y, uint16_t *out) {
    const uint8_t *fb = &tr->fb[y * FX_W], *old = &tr->old[y * FX_W];
    for (int x = 0; x < FX_W; x++) {
        out[x] = fb[x] ? tr->palette[fb[x]] : tr->old_palette[old[x]];
    }
}

/* fx_transition_keep's copy */
struct transition_kept {
    uint8_t fb[PIXELS];
    uint8_t ids[PIXELS]; /* the way into Showroom: the canvas, and the tiles */
    struct wall_tile wall, tiles[TILES];
    uint8_t wall_id, loose_from_id, n_loose;
    float warp_cx, warp_cy; /* the way into Warp */
};

/* The way into Showroom's solids and tiles: kept, or the animation's own. */
static const uint8_t *kept_ids(const void *kept) {
    return kept ? ((const struct transition_kept *)kept)->ids : canvas;
}

static const struct wall_tile *kept_tile(const void *kept, uint8_t id) {
    const struct transition_kept *k = kept;
    const int slot = id - (k ? k->loose_from_id : loose_from_id);
    if (id == (k ? k->wall_id : wall_id)) {
        return k ? &k->wall : &wall_now;
    }
    return slot >= 0 && slot < (k ? k->n_loose : n_loose) ? (k ? &k->tiles[slot] : &loose[slot]) : NULL;
}

/*
 * Into Showroom. The animation draws the wall of tiles (show_wall) in
 * SHOW_PICTURE: on what is left of the wall, and on each loose tile, the
 * picture is found where the pixel's ray meets its face, shaded as it is
 * lit (the wall isn't).
 */
static void collapse_row(const struct fx_transition *tr, int y, uint16_t *out) {
    const uint8_t *fb = &tr->fb[y * FX_W], *ids = &kept_ids(tr->kept)[y * FX_W];
    const uint16_t *const palette = tr->palette;
    for (int x = 0; x < FX_W;) {
        const uint8_t id = ids[x];
        const struct wall_tile *t = kept_tile(tr->kept, id);
        if (fb[x] != SHOW_PICTURE || t == NULL) {
            out[x] = palette[fb[x]];
            x++;
            continue;
        }
        /* along the run of this tile's picture: where on the picture, and
         * the division, step by step */
        float u = t->u[0] + t->u[1] * x + t->u[2] * y, v = t->v[0] + t->v[1] * x + t->v[2] * y,
              d = t->d[0] + t->d[1] * x + t->d[2] * y;
        const int dim = t->shade + 1;
        do {
            if (d >= 0) {
                out[x] = palette[SHOW_PICTURE];
            } else {
                const float k = 1 / d;
                /* floored, as pixel_at clamps what is off the picture */
                const uint16_t c = tr->old_palette[pixel_at(tr->old, (int)(u * k + 1024) - 1024, (int)(v * k + 1024) - 1024)];
                out[x] = dim > 255 ? c : dimmed(c, dim);
            }
            u += t->u[1];
            v += t->v[1];
            d += t->d[1];
            x++;
        } while (x < FX_W && ids[x] == id && fb[x] == SHOW_PICTURE);
    }
}

/* Which of 140 directions (dx, dy) points in, near enough: arctan by a
 * polynomial, as this is asked for every pixel. */
static int direction(float dx, float dy) {
    const float ax = fabsf(dx), ay = fabsf(dy);
    const float a = ax > ay ? ay / (ax + 0.001f) : ax / (ay + 0.001f);
    float angle = a * (0.7854f + 0.273f * (1 - a));
    angle = ay > ax ? 1.5708f - angle : angle;
    angle = dx < 0 ? 3.14159f - angle : angle;
    angle = dy < 0 ? -angle : angle;
    return (int)((angle + 3.1416f) * (140 / TWO_PI));
}

/*
 * Into Warp. The picture is blown up from the vanishing point, each
 * direction at its own rate, so that it streaks; a hole opens in the middle
 * of it and grows until nothing is left; and it dims. The stars are over it
 * from the start.
 */
/* hashf(direction, 5) for each of hyperspace_row's directions, in 65536ths */
static const uint16_t warp_rates[141] = {
    53154, 8546, 34186, 50155, 1766, 46286, 30347, 22080, 53090, 47811, 31085, 10891,
    18176, 28963, 7082, 51312, 2890, 59113, 26195, 1744, 7685, 57749, 986, 17336,
    58244, 44920, 4072, 18031, 10509, 61357, 43042, 15962, 11976, 60863, 35491, 37575,
    16240, 34609, 23901, 24958, 42282, 61103, 42037, 54724, 36752, 23659, 53693, 11547,
    45512, 28117, 25125, 32463, 64552, 14466, 30807, 43698, 43125, 29106, 65245, 22006,
    13982, 3836, 38833, 60064, 52966, 36212, 44299, 54071, 29659, 29603, 11379, 7927,
    10621, 32549, 34958, 26024, 2251, 33751, 48312, 38836, 61535, 28144, 53009, 31898,
    54669, 46556, 21025, 18415, 48532, 8724, 41889, 21694, 39762, 55463, 18444, 17519,
    5504, 29874, 50065, 60151, 64666, 30916, 40792, 55552, 35456, 11989, 62881, 65137,
    4088, 64813, 11999, 1874, 32758, 47105, 38029, 31405, 36242, 21026, 25793, 26280,
    401, 19564, 50915, 43273, 25844, 32412, 11098, 38629, 19715, 40762, 49639, 51193,
    1132, 44663, 19997, 3377, 43603, 57703, 48730, 28792, 60604,
};

static void hyperspace_row(const struct fx_transition *tr, int y, uint16_t *out) {
    const float t = tr->t, zoom = 8.5f * t * t * sqrtf(t), hole = 60 * t * t * t, hole2 = hole * hole;
    const unsigned dim = (unsigned)(32 * (1 - 0.5f * t) + 0.5f);
    const uint8_t *fb = &tr->fb[y * FX_W];
    const struct transition_kept *const kept = tr->kept;
    const float cx = kept ? kept->warp_cx : warp_cx, cy = kept ? kept->warp_cy : warp_cy, dy = y - cy,
                step = TWO_PI / 140;
    /* Each of 140 directions from the vanishing point is blown up at its own
     * rate. Along the row the direction only turns one way, so rather than
     * an arctan a pixel, the row is walked from one direction's edge to the
     * next (where it meets the row: one division each), and each
     * direction's rate (and the division by it) is worked out once. */
    const bool falls = dy > 0; /* the angle falls as x grows (dy > 0), or rises */
    int bin = clamp_int((int)((atan2f(dy, -cx) + 3.14159265f) * (140 / TWO_PI)), 0, 140);
    float edge = (falls ? bin : bin + 1) * step - 3.14159265f, ec = cosf(edge), es = sinf(edge);
    const float turn_c = cosf(step), turn_s = falls ? -sinf(step) : sinf(step);
    float next = es * dy > 1e-6f ? cx + dy * ec / es : 1e9f; /* where the row meets that edge */
    float k = 0, lim = 0;
    bool fresh = true;
    for (int x = 0; x < FX_W; x++) {
        while (x >= next) {
            bin += falls ? -1 : 1;
            const float c = ec * turn_c - es * turn_s;
            es = es * turn_c + ec * turn_s;
            ec = c;
            next = es * dy > 1e-6f ? cx + dy * ec / es : 1e9f;
            fresh = true;
        }
        if (fb[x]) {
            out[x] = tr->palette[fb[x]];
            continue;
        }
        if (fresh) {
            const float s = 1 + zoom * (0.25f + 1.75f / 65536 * warp_rates[bin]);
            k = 1 / s;
            lim = hole2 * s * s;
            fresh = false;
        }
        const float dx = x - cx;
        const int sx = (int)(cx + dx * k), sy = (int)(cy + dy * k);
        if (dx * dx + dy * dy < lim || (unsigned)sx >= FX_W || (unsigned)sy >= FX_H) {
            out[x] = 0;
        } else {
            out[x] = dim32(tr->old_palette[tr->old[sy * FX_W + sx]], dim);
        }
    }
}

/*
 * The way out is an old television switched to another channel: quick and
 * a bit violent. The picture loses its sync and breaks up under static,
 * then the two pictures roll past each other with the black bar between
 * them, the new one overshooting the lock and snapping back, coming in
 * grey and taking its colour a
 * moment later, as a set's colour did. Everything that moves is timed by
 * the clock, not the frame count, so it goes at the same pace however
 * quickly frames come; only the snow is new each frame, as a tube's was
 * each field.
 */

/* Half way between two colours, a channel at a time. */
static inline uint16_t half_way(uint16_t a, uint16_t b) { return (uint16_t)(((a & 0xf7de) >> 1) + ((b & 0xf7de) >> 1)); }

/* A colour with only `sat` 32nds of its colour left. */
static inline uint16_t faded(uint16_t c, unsigned sat) {
    const unsigned l = (((c >> 8) & 0xf8) * 77 + ((c >> 3) & 0xfc) * 150 + ((c << 3) & 0xf8) * 29) >> 11; /* 0..31 */
    return (uint16_t)(dim32(c, sat) + dim32((uint16_t)(l << 11 | l << 6 | l), 32 - sat));
}

/* A row of `source` (RGB565, FX_W) as a bad signal shows it: shifted
 * `shift` sideways, smeared `smear` either side, the colours `split` apart,
 * `sat` 32nds of its colour, and snow `snow` 32nds of it. */
static void analog_row(const uint16_t *source, int y, int shift, int smear, int split, unsigned sat, unsigned snow,
                       uint32_t seed, uint16_t *out) {
    uint32_t r = hash(y, (int)seed) | 1;
    /* each row's snow a little brighter or darker, as it came */
    const unsigned gain = 24 + (r >> 29);
    for (int x = 0; x < FX_W; x++) {
        const int at = x - shift;
        uint16_t c = source[clamp_int(at, 0, FX_W - 1)];
        if (smear) {
            c = half_way(c, half_way(source[clamp_int(at - smear, 0, FX_W - 1)], source[clamp_int(at + smear, 0, FX_W - 1)]));
        }
        if (split) {
            c = split_colors(source[clamp_int(at + split, 0, FX_W - 1)], c, source[clamp_int(at - split, 0, FX_W - 1)]);
        }
        if (sat < 32) {
            c = faded(c, sat);
        }
        if (snow) {
            r ^= r << 13;
            r ^= r >> 17;
            r ^= r << 5;
            const unsigned g = ((r & 31) * gain >> 5) * snow >> 5;
            c = (uint16_t)(dim32(c, 32 - snow) + (g << 11 | g << 6 | g));
        }
        out[x] = c;
    }
}

/* A row of a picture in palette indexes, as colours. */
static void palette_row(const uint8_t *picture, const uint16_t *palette, int y, uint16_t *out) {
    const uint8_t *const row = picture + y * FX_W;
    for (int x = 0; x < FX_W; x++) {
        out[x] = palette[row[x]];
    }
}

/* The black bar between one picture and the next as they roll, rows. */
#define ROLL_BAR 10

/* How far a row is torn sideways with the sync lost, at `amount`: rows
 * slanting in a wave, and bands of them jerked about, changing 25 times a
 * second (`secs`). */
static int torn(int y, float secs, float amount) {
    const int tick = (int)(secs * 25);
    const float jerk = hashf(y / 5, tick) < 0.3f ? (hashf(y / 5, tick + 7) - 0.5f) * 30 : 0;
    return (int)lroundf(amount * (14 * sinf(y * 0.05f + secs * 11) + jerk));
}

/*
 * The way out, first part: the channel changed. A moment after the key the
 * screensaver loses its sync: the rows tear and slant, it jumps up its
 * height with the bar showing, the colour goes, and snow floods in.
 */
static void detune_row(const struct fx_transition *tr, int y, uint16_t *out) {
    const float secs = tr->t * (FX_SAVER_OUT_MS / 1000.0f), from = FX_SAVER_DETUNE_FROM_MS / 1000.0f;
    if (secs <= from) {
        palette_row(tr->fb, tr->palette, y, out);
        return;
    }
    const float e = (secs - from) / (FX_SAVER_OUT_MS / 1000.0f - from);
    /* jumping up, in steps, as the vertical hold goes */
    const int jump = (int)(FX_H * 0.5f * e * e) + (int)((hashf((int)(secs * 25), 5) - 0.5f) * 8 * e);
    const int at = ((y + jump) % (FX_H + ROLL_BAR) + FX_H + ROLL_BAR) % (FX_H + ROLL_BAR);
    uint16_t source[FX_W] = {0};
    if (at < FX_H) {
        palette_row(tr->fb, tr->palette, at, source);
    }
    analog_row(source, y, torn(at, secs, e), e > 0.3f, (int)(3 * e), (unsigned)(32 * (1 - e)),
               (unsigned)(6 + 10 * e), tr->frame, out);
}

/*
 * The way out, last part: the screen that was showing rolls down over the
 * screensaver's last picture, the bar between them, fast and still torn,
 * all under snow. It overshoots the lock, a part of itself showing above
 * the bar, snaps back and shudders as it catches; the snow and tearing die
 * away, and its colour comes in last.
 */
static void tune_row(const struct fx_transition *tr, int y, uint16_t *out) {
    const float t = tr->t, secs = t * (FX_SAVER_TUNE_MS / 1000.0f), period = FX_H + ROLL_BAR;
    /* where the roll is, in pictures: 1 the old one showing, 0 locked, below 0 past it */
    float p;
    if (t < 0.42f) {
        p = 1 - 1.3f * clampf(t / 0.42f, 0, 1);
    } else if (t < 0.6f) {
        const float v = 1 - (t - 0.42f) / 0.18f;
        p = -0.3f * v * v;
    } else {
        p = t < 0.85f ? 0.03f * sinf((t - 0.6f) * 60) * (0.85f - t) / 0.25f : 0;
    }
    const float settle = clampf((t - 0.15f) / 0.65f, 0, 1), left = 1 - settle;
    int strip = (int)lroundf(p * period) + y; /* the new picture, the bar, the old */
    uint16_t source[FX_W] = {0};
    unsigned sat = 0;
    int split = 0;
    if (strip < 0) {
        strip += (int)period; /* past the lock: the new picture's foot, above the bar */
    }
    if (strip < FX_H || (p < 0 && strip >= (int)period)) {
        palette_row(tr->fb, tr->palette, strip % (int)period, source);
        sat = (unsigned)clamp_int((int)((t - 0.6f) / 0.25f * 32), 0, 32);
        split = (int)lroundf(2 * left);
    } else if (strip >= (int)period && strip < FX_H + (int)period) {
        palette_row(tr->old, tr->old_palette, strip - (int)period, source);
    }
    const unsigned snow = (unsigned)(t < 0.05f ? 18 : 14 * left * left);
    analog_row(source, y, torn(strip, secs + 3, left * left), left > 0.5f, split, sat, snow, tr->frame + 7919, out);
}

/* A colour k/256 of the way from `a` to `b`. */
static uint16_t between(uint16_t a, uint16_t b, int k) {
    const int ar = a >> 11, ag = (a >> 5) & 63, ab = a & 31;
    return (uint16_t)((ar + (((b >> 11) - ar) * k >> 8)) << 11 | (ag + ((((b >> 5) & 63) - ag) * k >> 8)) << 5 |
                      (ab + (((b & 31) - ab) * k >> 8)));
}

/*
 * The panel going off, as a television with a tube did: the picture closes
 * up and down on to a line across the middle, whitening as its light is
 * packed in; the line closes to a dot; the dot dies away. It ends black.
 */
static void crt_off_row(const struct fx_transition *tr, int y, uint16_t *out) {
    const float t = tr->t, from_mid = y - FX_H / 2 + 0.5f;
    const int cx = FX_W / 2;

    memset(out, 0, FX_W * sizeof(*out));
    if (t < 0.45f) {
        float k = t / 0.45f;
        k = k * k;
        const float half = FX_H / 2 * (1 - k) > 1 ? FX_H / 2 * (1 - k) : 1;
        if (fabsf(from_mid) > half) {
            return;
        }
        const int from = FX_H / 2 + (int)(from_mid * (FX_H / 2) / half), white = (int)(k * 256);
        for (int x = 0; x < FX_W; x++) {
            out[x] = between(tr->palette[pixel_at(tr->fb, x, from)], 0xffff, white);
        }
    } else if (t < 0.8f) {
        const float k = (t - 0.45f) / 0.35f;
        const int half = 2 + (int)((FX_W / 2 - 2) * (1 - k) * (1 - k));
        /* the line, and its glow a row either side */
        const uint16_t color = fabsf(from_mid) < 1 ? 0xffff : fabsf(from_mid) < 2 ? rgb(70, 80, 90) : 0;
        for (int x = cx - half; color && x < cx + half; x++) {
            out[x] = color;
        }
    } else if (fabsf(from_mid) < 2) {
        const int light = (int)(255 * (1 - (t - 0.8f) / 0.2f) * (fabsf(from_mid) < 1 ? 1.0f : 0.4f));
        out[cx - 1] = out[cx] = rgb(light, light, light);
        out[cx - 2] = out[cx + 1] = rgb(light / 3, light / 3, light / 3);
    }
}

/* The panel coming on: white noise, with the picture coming through it. */
static void static_row(const struct fx_transition *tr, int y, uint16_t *out) {
    float k = clampf((tr->t - 0.08f) / 0.92f, 0.0f, 1.0f);
    k = k * k * (3 - 2 * k);
    const int through = (int)(k * 256);
    /* the noise in rows that now and then come brighter, or torn sideways */
    const uint32_t row = hash(y, (int)tr->frame);
    const int gain = (row & 15) == 0 ? 256 : 150 + (int)((row >> 4) & 63);
    const int shift = ((row >> 10) & 31) == 0 ? (int)((row >> 15) & 15) - 8 : 0;
    uint32_t r = row | 1;
    for (int x = 0; x < FX_W; x++) {
        r ^= r << 13;
        r ^= r >> 17;
        r ^= r << 5;
        const int grey = (int)(r & 255) * gain >> 8;
        const int from = x + shift * (256 - through) / 256;
        out[x] = between(rgb(grey, grey, grey), tr->palette[pixel_at(tr->fb, from, y)], through);
    }
}

size_t fx_transition_keep_bytes(void) { return sizeof(struct transition_kept); }

void fx_transition_keep(struct fx_transition *tr, void *keep) {
    struct transition_kept *k = keep;
    fx_copy(k->fb, tr->fb, PIXELS);
    tr->fb = k->fb;
    if (tr->kind == FX_TR_COLLAPSE) {
        fx_copy(k->ids, canvas, PIXELS);
        k->wall = wall_now;
        memcpy(k->tiles, loose, n_loose * sizeof(k->tiles[0]));
        k->wall_id = wall_id;
        k->loose_from_id = loose_from_id;
        k->n_loose = n_loose;
    }
    k->warp_cx = warp_cx;
    k->warp_cy = warp_cy;
    tr->kept = k;
}

void fx_transition_row(const struct fx_transition *tr, int y, uint16_t *out) {
    switch (tr->kind) {
    case FX_TR_HYPERSPACE:
        hyperspace_row(tr, y, out);
        break;
    case FX_TR_INFECT:
        infect_row(tr, y, out);
        break;
    case FX_TR_MELT:
        melt_row(tr, y, out);
        break;
    case FX_TR_COLLAPSE:
        collapse_row(tr, y, out);
        break;
    case FX_TR_DETUNE:
        detune_row(tr, y, out);
        break;
    case FX_TR_TUNE:
        tune_row(tr, y, out);
        break;
    case FX_TR_CRT_OFF:
        crt_off_row(tr, y, out);
        break;
    case FX_TR_STATIC:
        static_row(tr, y, out);
        break;
    default:
        for (int x = 0; x < FX_W; x++) {
            out[x] = tr->palette[tr->fb[y * FX_W + x]];
        }
    }
}
