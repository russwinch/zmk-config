/*
 * Every colour of the dongle's screens (src/screen_fx/fx.c draws them), in
 * one place to change them in. Red, green, blue, each 0..255; the panel
 * shows 5, 6 and 5 bits of them.
 *
 * - the colour themes: Typist, Status, Debug and Board
 * - the screensavers' own colours, which no theme
 *   touches, and those of the status text over them
 * - the four colours every animation has
 *
 * tools/fx_preview.py draws all of it on a computer (--themes for the
 * themes), which is quicker than flashing to see a change.
 */

#pragma once

#include <stdint.h>

struct color {
    uint8_t r, g, b;
};

/* --- the colour themes ------------------------------------------------------ */

/*
 * The Typist, Status, Debug and Board screens are drawn in the colours of
 * the theme that is set (the Config layer's Theme key steps through them).
 *
 * A theme is mostly neutral: the readings white on a dark one (near-black
 * on a light one), the rules and unpressed keys a grey leaning its way, and
 * one or two accents where they mean something (captions, meters, a held
 * modifier or layer), as on a Braun radio. Green, amber and red always mean
 * connected, weak and lost. Accents bright enough to read on a backlit
 * panel: a dark red or blue on black vanishes there, whatever its ratio.
 *
 * To add one, add a line: its name (15 letters at most, in the animations'
 * capitals: it is shown when the theme is turned to, and it is what the
 * dongle saves) and thirteen colours, red, green, blue.
 *
 *   bg      the background: black, a strong colour (Norton's blue), or a
 *           light one
 *
 * tools/fx_preview.py --contrast checks each colour can be read on bg
 * (WCAG contrast ratios).
 *   dim     rules, keys that aren't pressed, the unlit part of a meter
 *   label   captions, and readings that aren't known: the main accent
 *   text    the readings
 *   bright  a key held down, headings, the newest of anything
 *
 *   glow    a key just let go (it fades from this to dim), the level
 *           meters: the second accent
 *   good, warn, bad   connected and strong; getting weak or low; lost or flat
 *   mod     a key holding a modifier down
 *   layer   a key holding a layer on
 *
 *   body    Board's cases and dongle (the extra keys and dials are glow)
 *   cap     Board's keycaps
 */
static const struct scheme {
    const char *name;
    struct color bg, dim, label, text, bright, glow, good, warn, bad, mod, layer, body, cap;
} schemes[] = {
    /* the first is what a dongle has until another is chosen */
    /* white on black, ice blue captions, steel cases */
    {"ICE", {0, 0, 0}, {70, 100, 125}, {110, 200, 255}, {235, 245, 255}, {255, 255, 255}, {90, 225, 255},
     {80, 235, 130}, {255, 195, 50}, {255, 85, 65}, {255, 160, 50}, {190, 150, 255}, {80, 120, 150}, {220, 232, 242}},
    /* Tron: the Grid's cyan, the other side's orange, black cases */
    {"GRID", {0, 0, 0}, {45, 105, 120}, {0, 220, 255}, {235, 250, 255}, {255, 255, 255}, {0, 240, 255},
     {80, 235, 130}, {255, 205, 50}, {255, 85, 65}, {255, 140, 0}, {255, 140, 0}, {45, 52, 60}, {0, 175, 210}},
    /* black and white, greys between */
    {"MONO", {0, 0, 0}, {105, 105, 105}, {180, 180, 180}, {240, 240, 240}, {255, 255, 255}, {255, 255, 255},
     {80, 235, 130}, {255, 195, 50}, {255, 85, 65}, {255, 160, 50}, {120, 190, 255}, {90, 90, 94}, {232, 232, 228}},
    /* the green terminal: green captions and meters, the readings white */
    {"PHOSPHOR", {0, 0, 0}, {45, 115, 65}, {70, 235, 115}, {235, 255, 238}, {255, 255, 255}, {120, 255, 150},
     {190, 255, 70}, {255, 205, 40}, {255, 85, 65}, {255, 170, 40}, {90, 210, 255}, {40, 75, 50}, {160, 235, 175}},
    /* Braun's ET 66 calculator: brown-black, mustard captions, an orange and a green key */
    {"ET66", {0, 0, 0}, {110, 95, 80}, {255, 200, 60}, {245, 240, 232}, {255, 255, 255}, {255, 150, 40},
     {120, 225, 105}, {255, 175, 30}, {255, 80, 60}, {255, 120, 50}, {120, 225, 105}, {40, 36, 32}, {130, 116, 100}},
    /* Norton Commander: the PC's text-mode blue, cyan captions, yellow, a grey case */
    {"NORTON", {0, 0, 170}, {40, 60, 230}, {85, 255, 255}, {255, 255, 255}, {255, 255, 85}, {255, 255, 85},
     {85, 255, 85}, {255, 200, 85}, {255, 125, 115}, {255, 125, 255}, {255, 170, 85}, {170, 170, 170}, {0, 170, 170}},
    /* the 70s kitchen: cream on burnt orange, a teak case */
    {"TANGERINE", {140, 45, 0}, {185, 85, 25}, {255, 225, 140}, {255, 250, 240}, {255, 255, 255}, {255, 210, 80},
     {170, 255, 120}, {255, 240, 0}, {255, 165, 195}, {130, 220, 255}, {255, 240, 0}, {72, 42, 22}, {240, 225, 190}},
    /* the 70s too: cream and mustard on avocado, a teak case */
    {"AVOCADO", {60, 72, 10}, {100, 115, 40}, {255, 215, 90}, {255, 250, 235}, {255, 255, 255}, {255, 175, 45},
     {170, 255, 130}, {255, 230, 60}, {255, 150, 150}, {255, 150, 70}, {140, 215, 255}, {110, 70, 35}, {240, 230, 200}},
    /* light: Braun's white and warm greys, black type, its orange on what moves */
    {"BRAUN", {236, 234, 228}, {190, 186, 178}, {80, 78, 74}, {25, 25, 25}, {0, 0, 0}, {190, 60, 0},
     {0, 110, 40}, {150, 80, 0}, {190, 20, 10}, {190, 60, 0}, {0, 80, 160}, {212, 210, 202}, {62, 62, 60}},
    /* light: black on signal yellow, a black case */
    {"CAUTION", {255, 200, 0}, {205, 150, 0}, {70, 55, 0}, {20, 20, 20}, {0, 0, 0}, {170, 20, 0},
     {0, 100, 0}, {140, 70, 0}, {170, 0, 0}, {0, 60, 170}, {130, 0, 90}, {40, 40, 40}, {255, 215, 40}},
};
#define SCHEMES ((int)(sizeof(schemes) / sizeof(schemes[0])))


/* --- the animations with colours of their own ------------------------------ */

/*
 * Each is a run of colours along the palette: `at` is the palette entry
 * (0..251, ascending) that is exactly this colour, and the entries between
 * two of them shade from one to the other. What the entries mean is the
 * animation's business, so change the colours and leave the `at`s.
 */
struct stop {
    uint8_t at, r, g, b;
};

/* Warp: four colours of 63 brightness levels each, from black: the stars, then three for the comets */
static const struct stop warp_stops[] = {
    {0, 0, 0, 0},   {22, 30, 50, 140},   {50, 170, 200, 255},  {62, 255, 255, 255}, /* stars */
    {63, 0, 0, 0},  {85, 0, 80, 110},    {113, 40, 240, 230},  {125, 220, 255, 255},
    {126, 0, 0, 0}, {148, 130, 45, 0},   {176, 255, 180, 30},  {188, 255, 250, 210},
    {189, 0, 0, 0}, {211, 110, 0, 120},  {239, 255, 70, 220},  {251, 255, 225, 255},
};

/* Code: the same, for the kinds of word in the program */
static const struct stop code_stops[] = {
    {0, 0, 0, 0},   {20, 0, 70, 25},   {50, 40, 255, 100},  {62, 220, 255, 225}, /* green */
    {63, 0, 0, 0},  {83, 0, 60, 80},   {113, 60, 230, 255}, {125, 225, 255, 255},
    {126, 0, 0, 0}, {146, 90, 50, 0},  {176, 255, 190, 40}, {188, 255, 250, 215},
    {189, 0, 0, 0}, {209, 40, 70, 60}, {239, 110, 170, 145}, {251, 200, 235, 220}, /* comments */
};

#define LIFE_TRAIL 50
#define LIFE_OLD 60

/* Life: the glow a dead cell leaves (up to LIFE_TRAIL), then a live one by its age, old (LIFE_OLD) to newborn */
static const struct stop life_stops[] = {
    {0, 0, 0, 0},         {LIFE_TRAIL, 70, 0, 110}, {LIFE_OLD, 0, 60, 170},
    {130, 0, 190, 110},   {200, 210, 235, 0},       {251, 255, 255, 240}
};

/*
 * The battery levels and the output, drawn over each of those: `ink` the
 * levels and the Bluetooth profile's number, `dim` that number when the
 * computer isn't connected, `accent` the wireless symbol when it is and
 * `search` when it isn't (it pulses), `low` a battery that is nearly flat.
 * Over Board they are the theme's text, label and bad.
 */
struct text_colors {
    struct color ink, dim, accent, search, low;
};

static const struct text_colors warp_text = {
    {255, 255, 255}, {160, 160, 160}, {40, 240, 230}, {208, 208, 208}, {255, 70, 50}};
static const struct text_colors code_text = {
    {220, 255, 225}, {110, 170, 145}, {60, 230, 255}, {150, 180, 165}, {255, 70, 50}};
static const struct text_colors life_text = {
    {255, 255, 255}, {160, 160, 160}, {60, 235, 130}, {208, 208, 208}, {255, 70, 50}};
static const struct text_colors showroom_text = {
    {255, 255, 255}, {160, 160, 160}, {255, 150, 60}, {208, 208, 208}, {255, 70, 50}};

/*
 * Showroom: the board in 3D, in the colours of the README's pictures
 * (tools/boards.py). The backdrop runs from its edges to where the
 * spotlight falls, and darker where something's shadow is on it. Each
 * material is in five bands: turned from the light, half lit, lit, caught
 * by the light from behind, and a glint sweeping over it. A key just
 * pressed glows, from its own colour to `showroom_glow`.
 */
static const struct color showroom_backdrop[2] = {{3, 4, 9}, {44, 50, 70}};
static const struct color showroom_shadow[2] = {{1, 2, 4}, {16, 18, 28}};
static const struct color showroom_materials[][5] = {
    {{30, 33, 40}, {50, 55, 63}, {72, 79, 90}, {120, 150, 190}, {190, 202, 220}},      /* the case: #3d434c */
    {{22, 25, 30}, {40, 44, 51}, {58, 64, 73}, {100, 128, 165}, {170, 182, 200}},      /* the cover: #30353c */
    {{100, 106, 120}, {160, 166, 178}, {205, 211, 220}, {190, 214, 245}, {255, 255, 255}}, /* keycaps: #c4cad3 */
    {{118, 76, 22}, {190, 130, 44}, {232, 170, 70}, {255, 214, 150}, {255, 245, 222}}, /* the extra keys, dials, rollers: #e3a33c */
    {{78, 94, 86}, {128, 148, 136}, {164, 186, 171}, {190, 214, 200}, {232, 242, 236}}, /* the halves' screens: #9fb4a6 */
    {{14, 15, 18}, {28, 30, 35}, {44, 47, 54}, {80, 100, 130}, {140, 150, 170}},      /* switches, rollers' ribs */
    {{12, 14, 17}, {24, 27, 31}, {36, 40, 46}, {70, 90, 120}, {130, 150, 180}},       /* screen edges: #1d2126 */
    {{20, 19, 23}, {40, 38, 44}, {64, 61, 70}, {110, 140, 190}, {180, 188, 205}},      /* the dongle, and the tiles' backs */
    {{118, 76, 22}, {190, 130, 44}, {232, 170, 70}, {255, 214, 150}, {255, 245, 222}}, /* rollers: as the extra keys */
    {{118, 76, 22}, {190, 130, 44}, {232, 170, 70}, {255, 214, 150}, {255, 245, 222}}, /* dials: as the extra keys */
};
/* Showroom's photographic look (show_photo) takes each material's lit
 * colour above, but each board's own where it has one here, by material:
 * 0 the case, 2 keycaps (and the extra keys), 8 rollers, 9 dials; {0}
 * keeps the one above, and rollers and dials without one are as the keys.
 * `case_shine`: the case's highlight, if not the usual (squarings of the
 * cosine, strength; see photo_gloss in fx.c). */
static const struct {
    struct color mat[10];
    uint8_t case_squarings;
    float case_shine;
    bool choc; /* low profile keys: flatter */
} showroom_looks[FX_BOARDS] = {
    [FX_BOARD_WATERFOWL] = {{[0] = {236, 236, 232}, [2] = {226, 214, 184}, [8] = {200, 204, 210}}},
    /* silver aluminium, dark grey dials */
    [FX_BOARD_CORNE] = {{[0] = {196, 200, 206}, [2] = {238, 238, 234}, [9] = {74, 76, 80}}, 4, 1.4f},
    [FX_BOARD_URCHIN] = {{[0] = {60, 62, 66}, [2] = {238, 238, 234}}, .choc = true},
    [FX_BOARD_FORAGER] = {{[0] = {60, 62, 66}, [2] = {238, 238, 234}}, .choc = true},
};
static const struct color showroom_glow = {110, 230, 255};
static const struct color showroom_ink = {2, 3, 6};
static const struct color showroom_caption = {235, 238, 245};

/* --- on every animation ------------------------------------------------------ */

/* A flat battery and a lost link (where the theme has no `bad` of its own),
 * and the box a theme's name shows in. */
static const struct color fixed_black = {0, 0, 0};
static const struct color fixed_red = {255, 60, 40};
static const struct color fixed_grey = {150, 150, 150};
static const struct color fixed_white = {255, 255, 255};
