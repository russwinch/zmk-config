/*
 * The animations built for the dongle's Cortex-M4 (with arm-none-eabi-gcc,
 * as the firmware is) and run in an emulator by tools/fx_m4.py, which
 * counts the cycles: frame by frame, and Board's stages. A fixed script of
 * frames (typing speeding up and stopping, as in tools/fx_preview), so two
 * builds can be compared.
 */
#include "fx.c"

/* the emulator keeps the time here, in microseconds at 64 MHz */
#define M4_CLOCK ((volatile uint32_t *)0x50000000u)
static uint32_t m4_clock(void) { return *M4_CLOCK; }

#define M4_FRAMES 1000

/* set by the emulator before m4_run */
struct {
    int32_t fx, frames, board, theme;
    float fps;
    /* a transition instead (FX_TR_*): over the whole of its frames, from a
     * still of `base`; for the way out, `fx` is the screensaver and `base`
     * the screen coming back */
    int32_t kind, base;
    int32_t shortcuts; /* this many, one after another from the third frame (Board: they strike) */
    /* Board: the halves stand up to fight at once, the typing kept at 90 wpm,
     * and from frame `knockout` (if > 0) the left one is knocked out */
    int32_t fight, knockout;
} m4_args = {3, 100, FX_BOARD_URCHIN, 0, 15, FX_TR_NONE, 2, 0, 0, 0};

/* read back by the emulator: each frame's time, and each stage's in it */
uint32_t m4_frame_us[M4_FRAMES];
/* and whether its camera was close (smoothed), and doubling it to the
 * panel took (as the sending thread does: Scale2x close up, blocks wide) */
uint8_t m4_close[M4_FRAMES];
uint32_t m4_double_us[M4_FRAMES];
uint32_t m4_stage_us[M4_FRAMES][STAGES];
const char *m4_stage_name[STAGES];
int32_t m4_n_stages;

static uint8_t m4_fb[PIXELS], m4_canvas[PIXELS];
static uint32_t m4_spare[PIXELS / 4]; /* the second LVGL buffer's spare room (fx_set_spare) */
static uint16_t m4_palette[256];

/* a transition's: the still and its palette, and the time its rows took
 * (with the doubling to the panel, as the dongle does it) */
static uint8_t m4_old[PIXELS];
static uint16_t m4_old_palette[256];
uint32_t m4_rows_us[M4_FRAMES];
static uint16_t m4_line[FX_W];
static uint32_t m4_band[FX_W * 2];

static void m4_rows(const struct fx_transition *tr) {
    for (int y = 0; y < FX_H; y++) {
        fx_transition_row(tr, y, m4_line);
        for (int x = 0; x < FX_W; x++) {
            m4_band[x] = m4_band[FX_W + x] = m4_line[x] | (uint32_t)m4_line[x] << 16;
        }
    }
}

/* The frame doubled to the panel, row by row, as the sending thread does. */
static void m4_double(bool smooth) {
    for (int y = 0; y < FX_H; y++) {
        if (smooth) {
            fx_smooth_rows(m4_fb, y, 0, FX_W - 1, m4_palette, (uint16_t *)m4_band, (uint16_t *)(m4_band + FX_W));
        } else {
            for (int x = 0; x < FX_W; x++) {
                const uint32_t c = m4_palette[m4_fb[y * FX_W + x]];
                m4_band[x] = m4_band[FX_W + x] = c | c << 16;
            }
        }
    }
}

/* A still of `fx` as it would be after a few frames. */
static void m4_still(int fx, uint8_t *to, uint16_t *palette) {
    fx_start(fx, palette);
    for (int f = 0; f < 4; f++) {
        struct fx_input in = {.step = 2, .energy = 0.5f};
        fx_frame(fx, m4_fb, &in);
    }
    memcpy(to, m4_fb, PIXELS);
}

void m4_run(void) {
    fx_set_board(m4_args.board);
    fx_set_canvas(m4_canvas);
    fx_set_spare((uint8_t *)m4_spare);
    fx_set_scheme(m4_args.theme);
    fx_set_clock(m4_clock);
    const int kind = m4_args.kind;
    if (kind == FX_TR_DETUNE) {
        fx_start(m4_args.base, m4_old_palette); /* only the palette is used */
        fx_start(m4_args.fx, m4_palette);
    } else if (kind == FX_TR_TUNE) {
        m4_still(m4_args.fx, m4_old, m4_old_palette);
        fx_start(m4_args.base, m4_palette);
    } else if (kind != FX_TR_NONE) {
        m4_still(m4_args.base, m4_old, m4_old_palette);
        fx_start(m4_args.fx, m4_palette);
    } else {
        fx_start(m4_args.fx, m4_palette);
    }
    if (kind != FX_TR_NONE) {
        fx_transition_begin(kind);
    }
    const int shown_fx = kind == FX_TR_TUNE ? m4_args.base : m4_args.fx;
    float energy = 0, key_debt = 0;
    unsigned seed = 7;
    const int frames = m4_args.frames < M4_FRAMES ? m4_args.frames : M4_FRAMES;
    for (int f = 0; f < frames; f++) {
        const float at = (float)f / frames;
        float wpm = at < 0.2f ? 0 : at < 0.75f ? 90 * (at - 0.2f) / 0.35f : 0;
        wpm = wpm > 90 || m4_args.fight ? 90 : wpm;
        if (m4_args.fight && f == 0) {
            board_fast = FIGHT_AFTER + 1;
            board_pace = 1;
        }
        if (m4_args.fight && m4_args.knockout > 0 && f == m4_args.knockout) {
            board_mech[0].hp = 0.001f; /* the next hit that lands */
        }
        struct fx_input in = {.step = 30.0f / m4_args.fps};
        key_debt += wpm * 5 / 60 / m4_args.fps;
        while (key_debt >= 1 && in.n_keys < FX_MAX_KEYS) {
            key_debt -= 1;
            seed = seed * 1103515245 + 12345;
            in.keys[in.n_keys++] = (seed >> 16) % 34;
            energy += 0.03f;
        }
        if (f >= 2 && f < 2 + 4 * m4_args.shortcuts && (f - 2) % 4 == 0 && in.n_keys < FX_MAX_KEYS) {
            in.combo_mods = 0x08;
            in.combo_key[0] = 'Z';
            in.keys[in.n_keys++] = (uint8_t)(13 + (f - 2) / 4);
        }
        const float target = wpm / 60 > 1 ? 1 : wpm / 60;
        const float rate = (target > energy ? 0.12f : 0.03f) * in.step;
        energy += (target - energy) * (rate > 1 ? 1 : rate);
        in.energy = energy > 1 ? 1 : energy;
        in.wpm = (uint16_t)wpm;

        struct fx_transition tr = {.kind = (uint8_t)kind, .t = frames > 1 ? (float)f / (frames - 1) : 1, .frame = f,
                                   .fb = m4_fb, .old = m4_old, .palette = m4_palette, .old_palette = m4_old_palette};
        const uint32_t from = m4_clock();
        if (kind != FX_TR_NONE) {
            const float driven = fx_transition_energy(kind, tr.t);
            in.energy = driven >= 0 ? driven : in.energy;
            fx_transition_step(&tr);
        }
        fx_frame(shown_fx, m4_fb, &in);
        m4_frame_us[f] = m4_clock() - from;
        if (kind == FX_TR_NONE) {
            const uint32_t double_from = m4_clock();
            m4_double(fx_smooths(shown_fx));
            m4_double_us[f] = m4_clock() - double_from;
            m4_close[f] = fx_smooths(shown_fx);
        }
        if (kind != FX_TR_NONE) {
            const uint32_t rows_from = m4_clock();
            m4_rows(&tr);
            m4_rows_us[f] = m4_clock() - rows_from;
        }
        for (int i = 0; i < n_stages; i++) {
            m4_stage_us[f][i] = stage_us[i];
            m4_stage_name[i] = stage_name[i];
        }
        m4_n_stages = n_stages > m4_n_stages ? n_stages : m4_n_stages;
    }
}
