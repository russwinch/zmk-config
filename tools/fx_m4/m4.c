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
} m4_args = {3, 100, FX_BOARD_URCHIN, 0, 15};

/* read back by the emulator: each frame's time, and each stage's in it */
uint32_t m4_frame_us[M4_FRAMES];
uint32_t m4_stage_us[M4_FRAMES][STAGES];
const char *m4_stage_name[STAGES];
int32_t m4_n_stages;

static uint8_t m4_fb[PIXELS], m4_canvas[PIXELS];
static uint16_t m4_palette[256];

void m4_run(void) {
    fx_set_board(m4_args.board);
    fx_set_canvas(m4_canvas);
    fx_set_scheme(m4_args.theme);
    fx_set_clock(m4_clock);
    fx_start(m4_args.fx, m4_palette);
    float energy = 0, key_debt = 0;
    unsigned seed = 7;
    const int frames = m4_args.frames < M4_FRAMES ? m4_args.frames : M4_FRAMES;
    for (int f = 0; f < frames; f++) {
        const float at = (float)f / frames;
        float wpm = at < 0.2f ? 0 : at < 0.75f ? 90 * (at - 0.2f) / 0.35f : 0;
        wpm = wpm > 90 ? 90 : wpm;
        struct fx_input in = {.step = 30.0f / m4_args.fps};
        key_debt += wpm * 5 / 60 / m4_args.fps;
        while (key_debt >= 1 && in.n_keys < FX_MAX_KEYS) {
            key_debt -= 1;
            seed = seed * 1103515245 + 12345;
            in.keys[in.n_keys++] = (seed >> 16) % 34;
            energy += 0.03f;
        }
        const float target = wpm / 60 > 1 ? 1 : wpm / 60;
        const float rate = (target > energy ? 0.12f : 0.03f) * in.step;
        energy += (target - energy) * (rate > 1 ? 1 : rate);
        in.energy = energy > 1 ? 1 : energy;
        in.wpm = (uint16_t)wpm;

        const uint32_t from = m4_clock();
        fx_frame(m4_args.fx, m4_fb, &in);
        m4_frame_us[f] = m4_clock() - from;
        for (int i = 0; i < n_stages; i++) {
            m4_stage_us[f][i] = stage_us[i];
            m4_stage_name[i] = stage_name[i];
        }
        m4_n_stages = n_stages > m4_n_stages ? n_stages : m4_n_stages;
    }
}
