# Making the dongle's screens quicker

Notes for the next round of speeding up the dongle's animations (mostly
Board, the heaviest). They cover what was measured, what helped, what didn't
and what is left. They were gathered from builds 374 to 401 (November 2026).
The user-facing docs are `README.md` here and the repo's own README.

## Measure on the dongle

- Turn on `CONFIG_DONGLE_SCREEN_FX_FRAME_RATE=y` in
  `config/prospector_adapter.conf`; it is off normally. Each number is
  averaged over a second and changes once a second, at the bottom left,
  in place of the status text, which is off while it is on:
  - `FPS DRAW WAIT`: frames a second, ms drawing a frame, and ms it then
    waited for the frame before it to finish sending.
  - Board's stages, in ms (`stage()` in `fx.c`, `fx_stage_text`): `SCR` (the
    dongle's own screen in the scene), `DGL` (the dongle), `CAS` (the
    halves' cases and covers), `SHD` (key shadows), `KEY` (keys, dials,
    rollers), `FLR` (floor), `EDG` (edges and glow). A stage named twice
    (once for each half) is added up.
  - `SEND CPU SPI`: the last frame's sending in all, its CPU part, and its
    wait on SPI.
- The PC doesn't predict the dongle. Speed in `tools/fx_preview` or
  callgrind ranked changes wrongly more than once (see the fixed-point
  floor below). Push a build, flash the dongle, and read the numbers.
- Check that a change leaves the picture as it was. Render
  `tools/fx_preview.py --stills` before and after, and compare the PNGs
  pixel for pixel. Most changes here were pixel-for-pixel the same.

## Measure steadiness

Speed isn't all: a quicker picture can wobble. `tools/fx_preview.py
--steady [--board ...]` runs Board left alone at 19 fps (as the dongle
draws its wide shot) and counts, on the panel's pixels, those that change
and change back within three frames: flicker, as slow smooth movement
doesn't do that. `--plain` doubles without smoothing, to compare. It
writes a GIF too. At 19 fps on the Urchin, Forager and Waterfowl it was
114-124 px a frame before the steadier wide shots, 25-28 after. Check it
after a change to the edges, the smoothing or the dongle's screen. To see
where it flickers, count it per pixel over the frames and colour the
picture by it. The wide shot is what shows it: the user saw nothing on the
backdrop, or on close-ups even when the camera moves fast.

## Estimating without flashing

Flashing is the slow part of each round. Two ways to get nearer the
dongle's numbers on the PC, best first:

- **`tools/fx_m4.py`: the real Cortex-M4 code in an emulator.** It builds
  `fx.c` with `arm-none-eabi-gcc` and the firmware's flags (13.2 here, the
  firmware's SDK has 12.2: it inlines a little more), runs a typing script
  in Unicorn and counts cycles block by block with the M4's costs (1 for
  most, 2 for a load or 1 after another, 1+N for LDM/STM/PUSH/POP, 7 for
  `sdiv`, 14 for `vdiv`/`vsqrt`, 3 for `vmla`, +2 for a taken branch).
  `--compare <ref>...` runs older `fx.c`s first. About 9 s for 30 frames.
  - Checked against the dongle: SIMD edges (433) no quicker, as measured
    (EDG 9.2 against 9.3). The fixed-point floor (f1a6fe8's parent against
    f1a6fe8) only came out 2% slower, where the dongle was twice as slow:
    the old code's stages were laid out differently, so look again before
    trusting it on a float against fixed-point question.
  - Calibration, Urchin's wide shot (frames 0-80 of its script) against
    build 432: emulator CAS 3.0, KEY 9.5, FLR 5.1, EDG 4.3, ~26 ms in all;
    dongle CAS 8-9, KEY 18-19, FLR 7, EDG 4, DRAW 46-49. The sending
    thread's CPU (~9 ms) preempts the first stages after a frame is
    handed over, so it lands in CAS and KEY; the rest is about 1.3x
    (flash wait states, Bluetooth interrupts, the cache). Roughly: dongle
    DRAW = 1.45 x the emulator's frame.
  - It misses flash wait states and the cache, the sending thread and
    interrupts. Use it to rank two builds and size the gain, then measure.
  - Showroom, build 435's speed-up (06de7a3 against fac7c50, 200 frames):
    Urchin 39.7 to 36.5 ms, Waterfowl 38.1 to 34.3, Corne 36.4 to 32.9,
    about 8-10% (the
    backdrop's divide per pixel is gone).
  - Showroom's backdrop was still over a third of its frame (11.7 ms of
    32.6 in the emulator): a float divide per column on every row, and
    float maths per pixel. Now the divides are once a frame, each row's
    tones once a row in integers, and they go in four pixels a word where
    no solid is. Same picture; 200 frames: Urchin 33.3 to 27.8 ms,
    Waterfowl 31.4 to 26.3, Corne 29.9 to 24.7.
  - Showroom's effects after that (emulator, 200 frames): the glass
    desk's reflection ~3 ms (each column's lowest solid found a word at
    a time, then up to 32 rows below it at ~30 cycles a pixel, most of
    the cost), the sparkles and the wider sheen next to nothing. Urchin
    27.8 to 31.5 ms with them, still under the 33.3 before the backdrop.
    If it needs to be quicker: fewer rows (it fades over 32), or only
    under the keycaps.
  - The other screens (emulator, 60 frames, Urchin): Warp 2.5 ms, Life
    3.8, Code 0.3, Typist 0.2. Sending sets their frame rate, so none of
    this round's drawing changes are worth taking to them.
  - Not worth it: `%` to wrap round a face's points in the fills (0.1 ms
    of 26: the compiler had it cheap already).
- **Callgrind per stage, calibrated.** Quicker to set up (the preview
  already builds): instructions per stage per frame on x86, times a
  factor per stage from one dongle measurement. It ranks pixel loops well
  (the floor changes here), and float against fixed point badly (see the
  fixed-point floor below), and counts a float divide as one.

## The hardware

- nRF52840: one Cortex-M4F at 64 MHz with a single-precision FPU. It has
  **no rounding instructions**, so `ceilf`/`floorf` are library calls; use
  `ceil_int`/`floor_int` in `fx.c`. Integer division is slow and float
  division only a little better. Plain float `+ - *` is cheap, cheaper than
  fixed point that carries several values along a row.
- The panel's SPI tops out at 32 MHz (the nRF52840 offers 8, 16 or 32;
  `config/prospector_adapter.overlay`). A whole 280x240 frame takes 33.6 ms
  on the wire, and about 35-37 ms with the driver around it. That caps a
  full-screen change at about 27 fps. Only the columns of each 8-row band
  that changed are sent (`show_frame`). The panel is on SPIM3, the only
  nRF52840 SPI that reaches 32 MHz (the others stop at 8); QSPI's pins are
  the XIAO's flash and the panel has one data line, so there is no faster
  link without new hardware. The ST7789 can't scale, so every one of the
  280x240 pixels crosses the wire whatever size the frame was drawn at.
- Frames are drawn at 140x120 and doubled to the panel's 280x240. Board
  and Showroom are doubled with Scale2x (`fx_smooth_rows`, `fx_smooths`)
  while the camera is close, and as 2x2 blocks while it is pulled back
  (`SHOW_SMOOTH_ZOOM`), as everything else is. Drawing at full size would be four
  times the work.
- The toolchain's picolibc is built for size: `memset`/`memcpy` go a byte
  at a time. Use `fx_fill`/`fx_copy` (`fx.h`, a word at a time) for rows
  and frames.

## Board's frame time, build by build

| Build | fps | Drawing | Sending | Notes |
|---|---|---|---|---|
| 374 | 5 | ~140 ms | 55 ms after it | before any of this |
| 384 | 7 | 80 ms (SCR 15, solids 30, FLR 28, EDG 8) | 50 ms after it (CPU 13, SPI 37) | wide shot |
| 399 | 12-13 | 68-73 ms (SCR 5, DGL 2, CAS 8, SHD 4, KEY 16-20, FLR 17-27, EDG 5-14) | 40 ms (CPU 5, SPI 35) while the next frame is drawn | ~7 ms more between frames |
| 412 | 10-14 | 64-94 ms (SCR 6-10, DGL 1-2, CAS 9-11, SHD 3-7, KEY 16-23, FLR 20-28, EDG 5-19) | 49-54 ms (CPU 14-17, SPI 34-37), WAIT 0 | inked look, desk shadows, the swirling floor drawn under everything |
| 413 | 16 wide, 10-12 close | 54 ms wide (SCR 7, DGL 2, CAS 9, SHD 4, KEY 17, FLR 9, EDG 5); 73-90 ms close (SCR 8, DGL 2-12, CAS 10-14, SHD 6-9, KEY 23-27, FLR 11-13, EDG 15-20) | 34-53 ms (CPU 10-16, SPI 24-37), WAIT 0 | the floor drawn after the solids |
| 418 | 14-17, close-ups too | 47-62 ms (SCR 7-9, DGL 1-3 but 14-15 on the dongle's close-ups, CAS 2-9, SHD 2-5, KEY 0-21, FLR 7-9, EDG 6-16) | 43-48 ms (CPU 11-13, SPI 30-35), WAIT 0-3 | the round after 413; EDG now the biggest stage on most shots |
| 427 | - | close-ups: WAIT up to 6 ms (only this read so far) | - | the round after 420 but SIMD (a branch build; on main as 432); drawing now beats sending on close-ups |
| 432 | 18 wide, 17-21 low and on the dongle's screen | 35-52 ms (SCR 1-3, DGL 1-6, CAS 1-9, SHD 2-5, KEY 2-19, FLR 7-9, EDG 4 wide, 6-9 low, 8-14 on the dongle's screen) | 36-44 ms (CPU 8-9, SPI 28-35), WAIT 0-5 | the round after 420 (= main's 435 but the shortcut change); drawing and sending now about even; KEY the biggest stage on wide shots |
| 433 | 16-24 | 33-54 ms (EDG 4 wide, 9-17 low, 10-12 on the dongle's screen) | 36-47 ms (CPU 7-10, SPI 29-37), WAIT 0-1 | 432 with the SIMD edges: no quicker, dropped |

`SEND`'s CPU part grew from 5 ms to ~15 with Scale2x (since 399). It runs on
the sending thread while the next frame is drawn, but it is CPU the drawing
doesn't get: with WAIT at 0 the frame rate is set by drawing plus that.
Close-ups are the slowest: big faces, the case filled under the keys, and
outlines everywhere. Up to build 420 the dongle's own screen (SCR) was ~30 ms
in one frame of four, shown averaged; it is a flat map since.

Counting instructions in the preview ranks where the work is well enough,
as long as a change does less work rather than the same work differently
(the fixed-point floor below): build `tools/fx_preview` with
`-O2 -g -fno-inline`, run Board (`3 300 15`) under
`valgrind --tool=callgrind`, and read `callgrind_annotate --inclusive=yes`.
At 413 Board's frames took 538M instructions in all: the solids 243M (keys
135M, cases 59M), Scale2x 134M, edges 78M, floor 69M, desk shadows 52M,
glow 43M, the dongle's screen 36M. To check a change leaves every pixel as
it was, hash the preview's raw output for Board and Showroom on each board
(`FX_PREVIEW_BOARD`), 300 frames each, before and after.

## What helped (biggest first)

- **Sending on its own thread while the next frame is drawn** (`send_loop`,
  `wait_sent`, from the copy in `shown`). SPI is mostly waiting, so drawing
  and sending now overlap instead of adding up. Anything that touches
  `shown`, the palette, the status text, `band` or the panel waits for it
  first. The screensaver transitions read `shown`.
- **Drawing less often or less of it.** The floor is drawn after the solids,
  and only where no solid is. A row's rays are worked out once. The glow
  only looks around keys that glow, using a lookup table. A fill sets each
  span at once and works out each edge's slope once. Together these made
  Board about twice as quick (commit a539fb4).
- **Faces filled down their two sides** (`show_fill_monotone`, after 435).
  Profiling KEY in `tools/fx_m4.py --profile lines` showed the fills'
  pixels were the least of it (~20k a frame, ~1.2 ms in the emulator):
  ~170 faces a frame of ~10 rows each, and each face's set-up (clip,
  project, sort its edges by top) and each row's bookkeeping (which edges
  it crosses, sorting the crossings) took the rest. A face no row crosses
  more than twice (every convex one: keys, sides) now walks its two sides
  from the top, each row's crossings worked out as before, so the same
  pixels. Emulator, 200 frames: Board 28.6 to 25.9 ms on the Urchin
  (KEY 8.5 to 6.8, SHD and CAS a little), 27.9 to 25.5 on the Waterfowl,
  Showroom 35.5 to 32.5. Measure on the dongle.
- **The floor in perspective every 8 pixels** and in straight lines between,
  as old games did. Spans the horizon crosses stay per pixel. About twice
  as quick as the 28 ms it took at build 384.
- **The dongle's own screen as a flat map** (`board_thumb`, after build
  420). It was a second 3D render of the whole board, 56x48, every fourth
  frame: ~30 ms in that frame (SCR 7-9 ms averaged), ~500K instructions
  in the preview, and at the ~290 pixels it covers in the wide shot (about
  20x14 of the 140x120 picture) it read as noise. Now it is the board
  flat from above in Board's tones; the cases, covers and the rest are
  drawn only when a half's look changes, and each frame only the keys
  are recoloured over the last picture: ~45K instructions, every frame,
  so no hitch. It isn't drawn while it covers under `BOARD_THUMB_SEEN`
  (100) pixels: off the frame, facing away or tiny, ~10% of frames. In the
  preview (300 frames) it went from 37-46M instructions to 12-13M, and
  Board from 451-480M to 427-449M. Showroom is unchanged pixel for pixel.
- **`-O2` for `fx.c` and `dongle_screen_fx.c`** (`CMakeLists.txt`; ZMK
  builds `-Os`). Every stage fell a little, and flash had room.
- **`fx_fill`/`fx_copy`** instead of picolibc's byte-at-a-time ones.
- **Sending each pixel as one 32-bit word** (the colour twice) into both
  panel rows at once. Sending's CPU part went from 13 ms to 5.
- **Edges: skip four pixels at a time** over empty floor and over solids'
  insides (four in a row with one solid, one colour, and the same as their
  neighbours can't hold an edge). A colour's material is looked up, not
  worked out, and there are no bounds checks in the inner loop.
- **Solids: no `ceilf`/`floorf` calls**, and a turned part's sine and cosine
  are worked out once per part, not per corner.
- **Board leaves out the switch stems** under the caps, which only showed a
  few pixels on close-ups (Showroom keeps them).
- **1 ms between frames instead of 5.** Work already waiting on the display
  queue runs first anyway.

- **The round after 413** (every pixel the same; Board 538M to 443M
  instructions in the preview, Scale2x 134M to 124M; measure on the dongle):
  - Scale2x: four pixels at a time where the rows above and below are the
    same (a flat face), one palette lookup when the four are one colour,
    and a pixel's two quarters on a row stored as one word.
  - A face's rows only look at the edges that span them (sorted by their
    tops) instead of every edge, and a face wholly off the picture's sides
    returns at once. Fills 235M to 159M.
  - A part (key, dial, roller) wholly off the picture is skipped before
    anything is worked out for it (a ball round it against the picture's
    sides). It still takes its solid numbers, so the edges come out the same.
  - The shadow of a half's foot was never seen (the case is over it), so
    only the keycaps' reach is shaded on the desk, and that skips four
    pixels under solids at a time. Desk shadows 52M to 18M.
  - The glow only looks at rows next to a glowing key's (a bit per row from
    the edges pass), not the whole box round all of them. 43M to 33M.
  - A shadow on the case finds the tone without a `%` per pixel.

- **The round after 418** (measure on the dongle):
  - Scale2x tests four pixels at once (word tricks) for whether it changes
    any of them, and only works out those it does: most of the dithered
    floor's groups change none. 124M to 96M in the preview, every pixel the
    same.
  - The picture on the dongle's screen, in the scene (`show_picture_row`),
    does its division every 8 pixels and steps in 16.16 between, as the floor
    does, instead of a `vdiv` and two clamps a pixel. Aimed at DGL's 14-15 ms
    on the dongle's close-ups. A few pixels of that small picture land one
    over.

- **The round after 420** (every pixel the same but the dongle's screen;
  Board 443M to ~400M instructions in the preview, Urchin; measure on the
  dongle):
  - The dongle's screen as a flat map (above).
  - Edges: the glowing-key lookups only in a frame where something is in a
    glowing key's colours (`show_hot`, set by `show_face` and the dongle's
    map), and the row's ends handled apart so the middle needs no clamps.
    82M to 66M (with the glow's change).
  - The glow in one sweep, the second ring a row behind the first, each
    only over the columns next to the glowing pixels on its row and the
    rows beside it (`hot_first`/`hot_last` in `board_own`, kept by the
    edges). 31M to 8M.
  - The streaks skip rows with no solid. 17M to 15M while swinging.
  - The edges' slow path four pixels at once with `usub8`/`sel`
    (`board_edges_four`; plain-C word tricks in the preview): more
    instructions on the PC (66M to 91M), an M4 guess of somewhat fewer
    cycles (no branches; the per-pixel path takes several taken branches a
    pixel). Released on its own to measure (build 433, the branch
    `claude/serene-fermat-i9115h`; 432 is the same without it): compare
    EDG in ms on wide shots, where WAIT is 0. If it doesn't fall, drop it;
    if it does, put the commit on main.

- **Steadier wide shots, no slower** (after build 435; emulator, 200
  frames, Board 25.9 to 25.2 ms on the Urchin, 25.5 to 24.9 on the
  Waterfowl): the dongle's screen's map is drawn at half or a quarter size
  while the screen is small on the picture (`board_thumb_level`), which
  also takes SCR from 0.9 to 0.5 ms. Measured as pixels that change and
  change back over three frames (19 fps, idle wide shot, the preview): on
  the screen down by a quarter to two fifths.
  And Scale2x only while the camera is close: on a slow wide pan it made
  ~75% of the flicker (outlines whose steps changed shape every frame),
  where on close-ups it adds ~1%. The wide shot's flicker went from
  114-124 to 25-28 panel pixels a frame, and plain doubling is less CPU
  on the sending thread than Scale2x; a frame that changes between the
  two is sent whole.
  Not yet read on the dongle: in the wide shot `SEND`'s CPU part should
  fall (Scale2x was ~10 ms of it) and DRAW's SCR a little; add the row to
  the table above once it is.

## What didn't, and what broke

- **Steadier wide shots, the first tries** (after 435):
  - The tones a face picks change with the camera (the rim light switches
    on at once, the fog goes by one corner's depth), and were suspected
    first. They pop now and then as the camera turns, but flicker (a pixel
    that changes and changes back) was nearly all Scale2x's, so they were
    left as they are.
  - The dongle's screen's map at a quarter size with the keys as quads
    lost them: each key is about a pixel across and its 0.6 px inset left
    nothing. Quarter size draws a dot a key; half size insets 0.2 px.

- **The edges four pixels at a time with the M4's SIMD** (`usub8`/`sel`,
  build 433 against 432, not released): EDG was the same on wide shots
  (4 ms) and no lower elsewhere (9-17 against 6-9 low over the keys,
  10-12 against 8-14 on the dongle's screen). Building each word's
  neighbours and masks costs what the four compares saved; most groups
  were already on the fast path or need per-pixel work anyway. It was
  also slower on the PC (+25M instructions in 300 frames).

- **Keeping the swirl's grid for the next frame** (after 420, not
  released): reusing it while the camera had turned under half a pixel
  only happened on 13 of 300 frames, and ~70 even at 2 px, as the camera
  is nearly always moving. Under 1% of Board for a lag in the backdrop; and
  `fx_own` has no room for it at full precision.

- **The dongle's screen a quarter of its rows a frame** (to even out SCR's
  ~30 ms every fourth frame; tried after build 418, not released). A band
  of rows, with parts and faces outside it skipped (`show_part_off` and
  `show_fill` given a row window), came out pixel for pixel the same, but
  each band cost about half the whole picture, not a quarter: most of it is
  setting up each part and the halves' case outlines, whatever the rows.
  Four bands were twice the work in all, so the average frame would have
  been slower to make the worst one quicker. Skipping faces off the
  picture before lighting them (`show_face`) didn't help either (1% more).
  Evening it out needs the thumbnail's picture and canvas kept between
  frames (2 x 2.7 KB), which there is no RAM for; or it needs to be cheaper
  as a whole (keys as their top face at that size). It was made cheaper
  as a whole instead: a flat map (What helped).

- **Fixed-point floor (build 395)**: twice as slow on the dongle (FLR 35-50
  ms against ~22), though quicker on the PC. Stepping six values along each
  row costs the M4 more than the float sums did. It was undone in the next
  build.
- **`CONFIG_INIT_STACKS`** (for a free-stack reading) coincided with builds
  378-379 starting black with no backlight. It was dropped, but the real
  cause was RAM (next point). Measure stack depth from the `.elf` instead:
  each function's `push`/`sub sp`.
- **RAM ran out silently (builds 376-382: black screen)**. The C heap,
  which Bluetooth's crypto uses, was whatever RAM was left, and had shrunk
  to 36 bytes. It is now a fixed 4 KB
  (`CONFIG_COMMON_LIBC_MALLOC_ARENA_SIZE`), so running out fails the link
  instead. Big per-animation state shares one block (`fx_own`, `OWN_FITS`).
- **The sending thread didn't fit the Waterfowl dongle** (builds 389-391
  failed to link). The display thread's stack went from 8 KB to 6.5 KB
  (`CONFIG_ZMK_DISPLAY_DEDICATED_THREAD_STACK_SIZE`) to make room for
  `SEND_STACK`'s 1 KB. Board's deepest calls take ~2.3 KB.

## Limits to keep in mind

- RAM: the Waterfowl dongle had 292 bytes to spare at build 399; the others
  have a few KB. After adding anything static, check `_end` in the
  release's `.elf`s (`dongle-elf.tar.gz`; RAM ends at 0x20040000). Prefer
  `static` buffers inside a function to stack ones (the display thread's
  stack is small), and per-animation state in `fx_own`.
- Stack: 6.5 KB on the display thread and 1 KB on the sending thread.
  `-O2` inlines more, so recheck the deepest call chain after big changes.
- Only one animation runs at a time, and its memory is borrowed from one of
  LVGL's draw buffers. A transition's other picture is the last frame.

## Ideas not done yet

Clear ones as of build 418, most likely gain first. At 432 KEY is the
biggest stage on wide shots (18-19 ms), and sending sets close-ups'
frame rate by only a few ms (see "Double a band" at the end):

- **`EDG` (12-16 ms on most shots at 418, the biggest stage)**: the
  round after 420 did the hot lookups, the row ends, the glow and the
  streaks (SIMD didn't pay); at 432 it is 4 ms wide, 6-14 close.
  See "The edges" below for what is left.
- **`KEY` (16-27 ms; 18-19 wide at 432)**: level of detail (below) didn't
  pay. Profile it with `tools/fx_m4.py` first.

### The edges (after 418)

In the preview (600 frames, Urchin) the EDG stage is about 274k
instructions a frame for the edges (`board_edges_draw`), 83k for the glow
(`board_glow`, only while keys glow) and 59k for the trails (`board_trails`,
only while the camera swings fast). In the edges, a quarter of the pixels
take the pixel-by-pixel path and three quarters of the time; its four
neighbour compares are the costliest line. Ways in, the look unchanged:

- Done after 420: the hot bookkeeping only when something glows, the streaks' rows, the glow in one pass.
- **A wider fast path.** Groups inside one solid but in two tones (a face
  meets another of the same solid) fall to the slow path; testing only the
  pixels next to the tone change would keep the rest fast.
- **The trails** a word at a time where there is no edge colour.
- Drawing outlines while filling (span ends) would be quicker still, but
  "an edge is next to a solid drawn before it" can't be known then without
  changing the look, so it is left.

### Older ones (builds 399-413)

At build 399 each was judged to be worth under 1 fps on its own.

- `FLR` (20-28 ms at build 412, the floor and the desk shadows on it):
  build 412's swirling floor was drawn over the whole picture before the
  solids, a pixel at a time (~17 instructions a pixel). Build 413 draws it
  after the solids, only where none is, four pixels to a word (an integer
  step and a dither each, ~6 a pixel), and skips a word the solids cover
  whole; the shadows go on after. On the PC (callgrind, 200 frames) the
  floor fell 42% and the shadows 21%; measure it on the dongle. The swirl
  itself is ~300 points a frame with a parabola sine (no library calls),
  which is cheap. Most of what is left in the shadows is finding each
  row's crossings over every edge of the halves' outlines, twice each.
  Faces are flat fills as before, in tones (`show_toned`).
- `EDG`: only over the rows and columns the solids reach.
- Game-style techniques, parked for now (most likely gain first). On this
  chip the time goes on filling pixels, not on working out shapes.
  - Less overdraw. Board draws back to front, so on a close-up a pixel is
    filled two to four times (case, then shadows, then keys; `CAS` + `SHD`
    + `KEY` is ~28 ms). Drawing front to back with a per-row list of
    covered spans would fill only the gaps. This is the biggest gain and
    the most work, and there is no RAM for a depth buffer.
  - Level of detail by size on screen: tried after build 420, not kept.
    Board's keys are 10-12 px across (pitch) in the wide shot and never
    under ~8 px on the main picture; only the old 3D dongle's screen had
    smaller ones (4-5 px). Drawing keys under 12 px as their top and the
    side nearest the camera, with no shadow, saved ~6% of Board's
    instructions, but the wide shot lost the keys' dark sides and looked
    flatter. A box shows at most two sides and its top anyway (back faces
    are skipped cheaply), so only one face a key can go.
  - A cheaper backdrop than the grid floor (17-27 ms): worked out once per
    row, sparse points (stars), or glyphs. The styles pass may do this
    anyway.
  - Already in: back faces skipped (`show_face`), parts off the picture
    skipped, the floor in perspective every 8 px, the dongle's screen as a
    flat map, edges skipping flat runs.
- The SPI wait (~35 ms) is the floor for a full-screen change. Past that,
  only sending less helps: smaller changed areas, or fewer bands sent when
  the camera moves slowly. Ways to get nearer it, or under it:
  - **Double a band while the last one is on the wire.** `send_bands`
    doubles a band (Scale2x, CPU 11-13 ms a frame at 418) and then waits
    for its `display_write` (SPI 30-35 ms), one after the other: 43-48 ms
    a frame. Two half-height band buffers in `band`'s RAM, one filled
    while the other is sent by DMA (an async SPI write, or `display_write`
    from a second thread), would make it the longer of the two, ~35 ms.
    Sized at 432-435: it only removes WAIT, which is 0 on wide shots
    (drawing is the longer) and 0-5 ms on close-ups, so ~21 to ~23 fps
    there, not the ~28 once hoped. Not done yet, because of RAM:
    - A second thread that only writes needs ~0.6 KB of stack plus its
      `k_thread`. The deepest sending chain measured from 435's `.elf` is
      ~660 B (`send_loop` 136, `display_write` down to
      `spi_nrfx_transceive` ~330, the kernel ~200) plus a 104 B exception
      frame with the FPU, so `SEND_STACK` (1 KB) can't shrink by much.
    - Free RAM at 435 (`_end`; RAM ends at 0x20040000): Waterfowl 292 B,
      Corne ~3.2 KB, Urchin and Forager ~5.4 KB. It fits all but the
      Waterfowl, unless something there is freed.
    - Without a thread: CASET/RASET/RAMWR through `mipi_dbi_command_write`,
      then the band's pixels by async SPI (`CONFIG_SPI_ASYNC`,
      `spi_transceive_cb`) with DC set by hand, doubling the next band
      meanwhile. No stack, but it goes round the display driver.
  - **12-bit colour.** The ST7789 takes RGB444 (COLMOD 0x03): two pixels
    in three bytes, a quarter less on the wire (a full frame ~25 ms, a
    ceiling of ~36 fps instead of ~27). Zephyr's driver only does 16 and
    24 bits, so it means setting the window and writing RAMWR through
    `mipi_dbi_command_write` ourselves, and a 12-bit palette. Render the
    themes and Board's tones at 4 bits a channel in `tools/fx_preview.py`
    first: the dark ones may band.
  - **Fewer windows.** Each band's write sets the panel's window (CASET,
    RASET, RAMWR) and toggles DC and CS: ~2-3 ms a frame in all. One
    window per changed rectangle instead of per 8-row band would save
    some of it. Small.
