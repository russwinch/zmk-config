# Making the dongle's screens quicker and steadier

Notes for whoever works on the animations' speed or look next, mostly Board
(the heaviest) and Showroom. They cover where things stand, how to measure,
what helped, what didn't, and what to try next. Read "Where it stands" and
"Next" first. The user-facing docs are `README.md` here and the repo's own
README.

## Where it stands (build 454, wide shot, Waterfowl dongle)

| | fps | DRAW (ms) | Stages (ms) | SEND (CPU, SPI) | WAIT |
|---|---|---|---|---|---|
| 453 | 19 | 45-47 | SCR 2, DGL 1, CAS 8, SHD 3-4, KEY 18, FLR 8-10, EDG 4 | 37-45 (7-9, 30-36) | 0 |
| 454 | 21-22 | 39-41 | SCR 1, DGL 1-2, CAS 6-7, SHD 3-4, KEY 15-16, FLR 8-9, EDG 4 | 34-38 (3-4, 31-35) | 0 |

- The wide shot is bound by drawing (~40 ms) rather than sending (~35).
  KEY is the biggest stage. Taking DRAW down to ~33 ms would reach the
  link's ceiling (~25-27 fps).
- Close-ups are about even between drawing and sending (432: 17-21 fps,
  WAIT 0-5). They are still smoothed (Scale2x), which costs ~10 ms of CPU
  on the sending thread.
- Steadiness: the user saw the wide shot's edges wobble and the dongle's
  screen pulse. Since 454 both hold still. Flicker in the wide shot went
  from 114-124 to 25-28 px a frame (`--steady`, below). The user doesn't
  notice flicker on the backdrop, or on close-ups even when the camera
  moves fast. Only a slow wide pan shows it.

Older history: builds 374 (5 fps, 140 ms) to 413 (16 fps wide, 10-12
close) to 432 (18 fps wide). Most of the gains came from overlapping
drawing with sending and from drawing less (below).

## Where it stands after the new sender (build 519, Board, Waterfowl)

| | fps | DRAW (ms) | Stages (ms) | SEND (CPU, SPI) | WAIT |
|---|---|---|---|---|---|
| wide | 17-19 | 45-49 | | 32-34 (5-6, 31-33) | 0 |
| close | 15-19 | 47-57 | CAS 7-10, SHD 5-7, KEY 15-19, FLR 6-7, EDG 9-18 | 34-37 (10-12, 34-36) | 0 |

- Sending is hidden behind drawing now (SEND = SPI), so drawing alone sets
  the frame rate. DRAW includes the sending thread's CPU (it runs at a
  higher priority): doubling the frame, Scale2x close up.
- Profiled close up in the emulator (after 521, `tools/fx_m4.py` now
  prints wide and close frames apart, with the doubling; 200 frames of the
  typing script, Waterfowl):

  | | frame | doubling | SCR | DGL | CAS | SHD | KEY | FLR | EDG |
  |---|---|---|---|---|---|---|---|---|---|
  | wide (45 frames) | 24.5 | 2.7 | 0.3 | 0.9 | 3.2 | 2.0 | 7.5 | 5.2 | 5.4 |
  | close (135) | 26.2 | 6.8 | 0.6 | 0.9 | 2.7 | 3.0 | 5.3 | 5.1 | 8.5 |

  (frame + doubling) x 1.45 is about the dongle's DRAW: ~48 ms close.
- No hotspot is left. By line, nothing in the fills, edges, backdrop or
  Scale2x is over ~0.6 ms a frame; the fills (`show_fill`, 7.4 ms in all)
  spread over face set-up, span rounding, the crossings' sort and the
  shadow darkening. Close up, EDG is the edges (6.8; the glow 0.7, the
  streaks 0.9): per group of four pixels, ~45% are backdrop (skipped),
  ~30% inside one face (the fast path), ~25% per pixel at a solid's edge.
- Small ones found, each ~0.5-1 ms on the dongle (~2%, under half a
  frame a second), left for now: the key shadows' darkening by a 256-byte
  table (`FILL_TOP_SHADOW`, needs room in `board_own`), and skipping a
  row's empty ends in the edges.
- The one big lever left close up is Scale2x itself: ~4 ms in the
  emulator over plain doubling, ~6 ms of the dongle's DRAW (~12%, about 2
  fps). Dropping or thinning it changes the look: the user's call.
- Bigger than that needs drawing less: front to back with each row's
  covered spans (Next, 1), the most work of anything here.

## Showroom's photographic look (after 454)

Showroom left the inked look for a lit, photographic one (`show_photo`;
Board unchanged pixel for pixel). Emulator, 200 frames, Urchin: main 31.6
ms, without the desk's reflection 28.0, with the new shading 32.9.
Waterfowl: 30.3, 26.5, 32.7 (before the speed-ups below).

- On the dongle (build 460, Urchin, filmed): 13-16 fps, DRAW 44-48 ms
  (CAS 8-9, SHD 2-3, KEY 23-24), SEND 9-20 (CPU 1-5, SPI 8-15), WAIT 0:
  drawing-bound, about 1.45x the emulator as for Board. Smooth, but it
  read soft: the keycaps blew out to flat white on the panel, and without
  outlines the board's edge melted into the backdrop. After 462 it is
  exposed a stop lower (`PHOTO_EXPOSURE`), and edges are a stop darker
  against a solid behind, a stop and a half against the backdrop (+0.4
  ms in the emulator).
- Each face is lit at three corners and graded across the picture, dithered
  between tones (`photo_face`, `FILL_GRADED`). The pixels are cheap: ~1 ms,
  four to a word.
- The light was the cost: three `norm3`s a corner are 9 `vdiv`s and 3
  `vsqrt`s (~3 ms a frame). `quick_rsqrt` and `quick_log2` (bit tricks, no
  divide) took it to ~1.6 ms. `show_face` no longer normalises its view
  vector for photo faces, which never use it.
- The desk's reflection (~3.6 ms) is gone, to spend on the board. Add it
  back if there is time to spare.
- The backdrop is now the biggest single cost (~5.8 ms, `show_backdrop`): a
  float per half-row column and a byte per pixel on every row, though it
  never changes with the camera. Worth making cheaper before adding more.
- Flicker (`--steady`'s measure, idle at 19 fps, 60 frames into each shot,
  Urchin, before against after): hero 36 to 30 px a frame, low 62 to 98,
  above 77 to 46, close 88 to 89, pulling back 233 to 270. The dither is
  fixed to the screen, so tones crossing it as the camera moves add a
  little.
- Snapping (a face jumping to another shade for a frame): counting 4x4
  blocks that jump against the frames either side, Showroom snapped about
  a third as often as the inked look (0.2-1.4 blocks a frame by shot,
  against 0.5-3.9). Graded faces fade from shade to shade, so what is
  left is edges. Board's own check is in What helped.
- The panel shows it lighter than `tools/fx_preview.py` does: the
  backdrop's navy came out mid-blue and near-white keycaps clipped to
  flat white. Judge exposure and contrast on the dongle, not the preview.
  The user's videos are about 360x480, too coarse to judge pixels; they
  show exposure, edges and the readings.
- On Showroom the frame-rate readings show `CAS`, `SHD` and `KEY` (no
  `FLR`/`EDG`: Showroom's backdrop and edges aren't staged). KEY is most
  of DRAW, as on Board.

- Still blurry on the panel after 462. Up close, every face was dithered
  across a whole tone: a fine checkerboard over each face that ran into
  the next, and a keycap's top and front only a tone or two apart. After
  that (emulator, Urchin, 150 frames: 32.3 to 34.3 ms):
  - the dither spans half a tone (`photo_dither`), so a pixel takes its
    nearest tone flat but across the middle of a step. No cost.
  - creases (`photo_edges`, `PHOTO_CREASE`): where a grey pixel is 3+
    tones lighter than a neighbour of the same solid, beside or below, it
    goes a stop lighter, a lit line on a keycap's top edge. 2 tones
    sparkled on the case's gradients. Checking above too cost +1.3 ms for
    a faint line on the case front, so it doesn't: that needs the row's
    tones before the pass, since an edge pixel above is darkened already.
    Words inside one solid skip when no tone in them jumps 3
    (`photo_jump`, a byte at a time in a word). Remembering each word's
    jumps for the next word and row was slower (36.9).
  - The sparkles are gone (the user's call; they cost nothing measurable).
- Close-ups were then fine but the wide shot still read blurry: a key
  there is ~6-8 px, and darkening each solid's own edge a stop gave it a
  ring of the case's grey. Now a solid's pixels next to one in front are
  two stops darker (the gap's shadow, outside each key) and its own edge
  is left clean, but for a stop against the backdrop. No cost. Pressed
  keys no longer glow blue in Showroom (the user: out of place).
- The dongle's screen shows static (`FILL_STATIC`, `static_step`): random
  greys from the grey run under a level that drifts at random (dark to
  mid grey, every other scanline darker), with a
  dark stutter now and then. 0.5 ms quicker than the lit glass it
  replaced. The scanlines run across the dongle's screen, level with
  its edges (`static_half_lines`, from each span's two ends): as the
  picture's rows they seemed to turn against it as the camera moved.
  4-64 of them, halved until each is 2.5 px; +0.2 ms. The user wants it cheap for now; light from it on the board
  (a point light in `photo_light`, a term per face corner) was left for
  later.
- On the dongle the screensaver is always Showroom for now
  (`FX_ODDS_ONLY`); put its odds back when its look is settled.
- White dots along the covers' and cases' edges, looking down (fixed
  after 487): a wall seen nearly edge on is a sliver whose three sampled
  corners nearly line up on the picture, so the grade through them ran
  to ±2 tones a pixel and offsets in the hundreds, and the pixels the
  sliver caught came out white. A face's tones are now kept between its
  corners' (`photo_lo`, `photo_hi`; the dither stays within them). 0.1-0.3%
  of pixels change; no cost.
- Speed after 487 (emulator, Waterfowl, 100 frames from 10: the hero
  shot), 32.5 to 22.9 ms, expected ~15 to ~20+ fps on the dongle:
  - The backdrop is worked out once into spare room in LVGL's second
    buffer, after the transitions' copy (`fx_set_spare`, set in
    `borrow_memory`; ~30 KB is free there) and copied where no solid is:
    32.5 to 27.0, pixel for pixel. Building only the words that show,
    each frame, was slower (most of the wide shot is backdrop).
  - Switch stems only where they show 1.5 px high or more
    (`SHOW_STEM_PX`, by the key's depth): 27.0 to 22.9. From afar the
    cap hides all but a sub-pixel sliver; at most 0.3% of pixels change.
  - Every board, 100 frames from 10, before (build 488) and after the
    round (with the glass covers, own colours and Choc keys since, no
    slower): Waterfowl 32.0 to 23.1 ms, Corne 29.9 to 20.8, Urchin 33.7
    to 24.4, Forager 35.5 to 26.8.
  - Left, roughly even: the fills (~9 ms), face set-up and lighting
    (`show_face`, `photo_light`, `to_cam`, ~6), `photo_edges` (~2-3).
    Small, pixel for pixel: skip `FILL_GRADED`'s clamp on spans whose
    two ends are within the face's range (~0.7 ms); transform each
    box's eight corners once rather than per face.

Next for Showroom's look, most wanted first (each one at a time, measured
in the emulator against main and checked on the dongle):

1. Crispness, if it still reads soft: none of the dither on small faces,
   more tone between a keycap's top and front (the lamp's height or the
   light from above), and corners of the picture a little darker. Still
   soft wide: keys there are ~8 px and the crease line is most of a
   key's front.
2. Soft shadows: the key shadows on the case drawn two or three times
   with the light nudged, and a dark ring right under the case and each
   key (contact shadow). ~+1 ms.
3. Glass only where there is glass: a sheen or reflection on the halves'
   screens and the dongle's screen.
4. Rounded keycaps (bevelled corners, 8 sides): takes the low-poly look
   off, but adds faces to KEY, already the biggest stage. Weigh after
   the backdrop is cheaper.
5. Done after 487: the backdrop is worked out once (below).

## Board's fringe (after 466)

The user saw the wide shot's edges wobble on the dongle, the dongle's case
and the keys most: at 140x120, doubled in plain blocks, an edge nearly
level or upright moves a whole pixel (two on the panel) at a time, and the
step slides along it as the camera pans. Now a pixel just outside a solid
whose middle is within a quarter pixel of its edge is drawn half way to
ink: three steps instead of two, so the steps lead in.

- Found from the geometry, not the picture: `show_span` marks the pixels
  out to where each edge passes a quarter pixel away (`fringe_reach`, no
  further than the edge's own ends), `show_fringe_cap` the row past a
  face's top and bottom points. The mark is the canvas's top bit
  (`FX_FRINGE`: Board has at most ~55 solids); a solid drawn over it later
  takes it away with its own number. `board_floor` draws marked backdrop
  in the backdrop's tone half way to ink (`BOARD_FRINGE`, palette entries
  Board never used), `board_edges_draw` a marked solid's pixel two or one
  tones nearer the ink (`board_fringe_of`) unless it is an edge or crease
  itself (the marks are taken off a row ahead, so the ids compare as
  before).
- Only pulled back (`!show_close`): close up the picture is smoothed.
- Cost (emulator, Waterfowl): the idle wide shot 22.6 to 26.3 ms (CAS +0.6,
  KEY +1.6, FLR +0.4, EDG +1.0); the typing script 24.9 to 26.2. On the
  dongle expect DRAW ~40 to ~45 ms in the wide shot, ~21 to ~19 fps. To
  time the idle wide shot, set `wpm = 0` in `tools/fx_m4/m4.c` for the run
  and use `--frames 120 --from 60`.
- Flicker (`--steady`'s measure, idle wide shot, 19 fps, plain): Waterfowl
  28 to 30 px a frame, Urchin 25 to 29, Forager 28 to 31, Corne 26 to 30;
  pixels changing a frame ~2500 to ~2750 (the edges now move in smaller
  steps). A first try had 50: a face seen side on is a sliver whose edges
  are nearly level, and their fringe reached across other keys for a
  frame. It is now limited to each edge's own ends.
- Showroom is unchanged, pixel for pixel.

## The screensaver's transitions (build 487)

The ways in and out ran well below the animations (the way into Showroom
at about 5 fps). Three reasons, all fixed:

- **Sent on the display queue, nothing overlapped.** A transition frame
  was drawn, then its rows worked out, doubled and sent, each waiting for
  the last; and the display queue waited for the sending thread before
  every screensaver frame, even with no transition showing. Now a
  transition's frame is copied (`fx_transition_keep`: the frame, and for
  the way into Showroom its canvas and tile maps, ~37 KB) into LVGL's
  *other* drawing buffer (`keep` in `src/dongle_screen_fx.c`; the
  Prospector has two of 67 KB, both idle while LVGL is parked), and the
  sending thread works the rows out from the copy while the next frame is
  drawn. Without a second buffer it falls back to the old way. The
  screensaver itself no longer waits either: only its stage changes do.
- **Rows costly per pixel.** Into Showroom, each tile's pixel was a whole
  ray-plane intersection (a cross product, four divisions, two `floorf`
  calls); now a per-tile map (`tile_map`) leaves one division a pixel. Into
  Warp, an arctangent and two divisions a pixel became a walk along the row
  from one streak direction's edge to the next. The way out's blocks roll
  their dice once a block, not once a pixel. `dim32` dims in 32 steps with
  one multiply.
- **Showroom's wall.** The standing wall was 80 quads, now one per run of
  tiles along a row; tiles fallen out of the picture aren't set up.

Emulator (`tools/fx_m4.py --transition`, Urchin, from Typist, 24 frames
over the whole run), frame + rows in ms:

| | before | after |
|---|---|---|
| into Showroom | 44 + 36 (worst 121 together) | 37 + 13 (worst 59) |
| into Warp | 2 + 35 | 2 + 21 |
| into Code | 0 + 17 | 0 + 11 |
| into Life | 13 + 4 | same |
| glitch / cut | + 14 / + 18 | + 8 / + 8 |
| static / CRT off | + 12 / + 3 | same |

The way out became a television changing channel (detune, then tune:
tearing, snow, the two pictures rolling past each other), timed by the
clock rather than the frame count: + 19 / + 28 rows, Showroom / Typist. Still under the ~35 ms a frame
takes to send, so the frame rate holds.

On the dongle the rows now run on the sending thread, so a frame takes
about the drawing or the rows plus SPI (~34 ms, every pixel is sent),
whichever is longer, rather than all three. To measure there, the frame
rate readings (`CONFIG_DONGLE_SCREEN_FX_FRAME_RATE`) show SEND including the
rows' CPU. Next, if wanted: the rows and SPI are still one after the other
on the sending thread; working out a band while the last is on the wire
needs a second band buffer (~9 KB, only in the second LVGL buffer) and
async SPI.

## Board's fight (feature branch `claude/board-transform`, after 548)

The halves standing as mechs and the dongle over them on spider legs
(brief: BOARD_FIGHT.md). Measure it with `tools/fx_m4.py --board forager
--fight --frames 200 --from 50` (the fight at once, typing kept at 90 wpm;
`--knockout 60` for the end too). In the fight the stage labels mix: the
bones and heads are drawn between the halves, far to near, and land in
whichever stage is marked next, so find costs by leaving parts out
(`-D` with an `#ifndef` round them) or with `--profile`.

Where the time went at 548 (Forager, emulator, the fight 46.8 ms, worst
57.1; on the dongle ~68 ms, ~15 fps), found by leaving each part out:

| part | ms |
|---|---|
| the bones (24: mech limbs, the dongle's ribbed legs) | 15.6 (ribbed 9.7, plain 5.7) |
| the halves upright (case, cover, keys) | 12.9 (keys 6.0) |
| the edge fringe (wide shots) | 5.7 |
| the huge dongle | 3.3 |
| the keys' shadows | 0.9 |
| the heads | 0.8 |

The bones were mostly rows, not pixels: with every bone 2 units thick
they still took 10.5 of the 14.5 ms. Each face of a block costs a set-up
and a span on every row it crosses, and a long bone's faces cross many
rows.

Done, one after another (fight ms):

1. **Bones and heads off the picture skipped** (`show_ball_off`, split
   from `show_part_off`) and **no key shadows while upright**
   (`show_upright`): 46.8 to 44.5.
2. **Blocks square to their axes** (`board_block`): which faces show from
   the camera's position along each axis, the normal known, each corner
   taken to the camera once: 44.5 to 43.6.
3. **No fringe while they stand** (`show_fringing` off for `board_robot_k
   > 0`): 43.6 to 37.9. The fight moves too much for the edges' steps to
   be seen, and harder edges suit its look.
4. **The ribbed bones' core a flat strip** turned to the camera, in its
   brightest red, rather than a block: 37.9 to 36.9.
5. **Darker** (BOARD_FIGHT.md's look): a third of the stars and no planet
   while fighting, and the new fixed camera angles: 36.9 to 33.6.

Now (Forager): the fight 33.6 ms (worst 43.0; on the dongle ~49 ms, ~20
fps, worst ~16); the knockout run 35.4 to 28.1 (worst 58.5 to 45.8);
Waterfowl's fight 36.7 to 31.8. Plain Board as it was (27.7 against 27.8).
What is left: the halves 11.1 (keys 6.4), the bones 9.2 (ribbed 5.3, plain
3.9), the dongle 2.4, FLR ~3.5, EDG ~5.

Next for the fight (most likely gain first):

1. **The halves' keys as one block each** while upright and far (a key is
   a cap and its sides, and on a far mech they are a few pixels): up to
   ~4 ms. Or leave out the keys facing away, under the chest.
2. **Fewer vertebrae on far legs**: 4 a bone now; 2 on a leg under ~40
   px long. It pops as the camera eases, so switch only on a cut.
3. **The plain limbs as one block** (no joint block) when thin on the
   picture: ~1.5 ms.
4. **The case's sides** (`show_extrude`, one face per outline segment):
   upright, most of them are slivers; skip those under a pixel wide.
5. **Rows, not faces**: a block's three faces share their edges; filling
   its outline once and splitting each row's span by face would halve the
   rows. Most work; it would help Showroom and the keys too.

## Measure

- **On the dongle** (the only real answer): set
  `CONFIG_DONGLE_SCREEN_FX_FRAME_RATE=y` in
  `config/prospector_adapter.conf` (off normally). The readings replace the
  status text at the bottom left. Each is averaged over a second.
  - `FPS DRAW WAIT`: frames a second, ms drawing a frame, and ms then spent
    waiting for the last frame to finish sending.
  - Board's stages in ms (`stage()` in `fx.c`): `SCR` the dongle's screen
    in the scene, `DGL` the dongle, `CAS` the cases, `SHD` the key shadows,
    `KEY` the keys and knobs, `FLR` the backdrop and desk shadows, `EDG` the
    outlines, glow and streaks, `PWR` the power-up (only while it plays).
  - `SEND CPU SPI`: sending the last frame in all, the sending thread's
    CPU part (all but waiting for the wire), and the wire busy (after 515:
    the two overlap, so SEND is about the longer of them).
  - At the top (after 537): `B537 RAM n LVGL n%`, the build, the RAM
    never used (fixed when built) and LVGL's pool in use; then `D S W R M
    T`, each thread's stack at its deepest yet, percent (drawing, sending,
    wire, readings, supply, temperature).
  - The user films the screen. Read the numbers from the video.
- **`tools/fx_m4.py`**: the real M4 code in an emulator, counting cycles.
  `--compare <ref>` runs older code first, and `--profile lines` shows where
  the time goes. For Board and Showroom it prints the wide and close frames
  apart too, with `doubling`: the sending thread's doubling of the frame
  (Scale2x close up), which the dongle's DRAW includes.
  - Dongle DRAW is about 1.45x the emulator's frame. The sending thread's
    CPU lands in the first stages (CAS, KEY), and flash waits and
    interrupts make up the rest.
  - Use it to rank two versions, then confirm on the dongle. It got float
    against fixed point wrong once (see "Didn't help").
  - It needs `arm-none-eabi-gcc`, newlib, `unicorn` and `capstone`. A cloud
    session can `apt-get install gcc-arm-none-eabi libnewlib-arm-none-eabi`.
- **`tools/fx_preview.py --steady [--board ...] [--plain]`**: flicker in
  Board's idle wide shot at 19 fps. It counts the panel's pixels that
  change and change back within three frames, which smooth movement doesn't
  do, and writes a GIF. `--plain` turns smoothing off. To see where the
  flicker is, count it per pixel and colour the picture by the count.
- **Same picture?** Compare `--stills` PNGs, or hash the preview's raw
  output for Board and Showroom on each board (`FX_PREVIEW_BOARD`), before
  and after. Most speed-ups here were pixel for pixel the same.
- Speed on the PC (the preview, callgrind) does not predict the dongle.
  Callgrind ranks pixel loops fairly well and float maths badly.

## The hardware and its limits

- nRF52840: a Cortex-M4F at 64 MHz with a single-precision FPU.
  - There are no rounding instructions, so use `ceil_int`/`floor_int`, not
    `ceilf`/`floorf`.
  - Divides are slow (`sdiv` 7 cycles, `vdiv` 14). Plain float `+ - *` is
    cheaper than fixed point that carries several values along a row.
  - picolibc's `memset`/`memcpy` go a byte at a time; use `fx_fill`/`fx_copy`.
- The panel is reached over SPI at 32 MHz (SPIM3, the only fast one, with a
  single data line). A full 280x240 frame takes ~34 ms on the wire, so a
  full-screen change caps at ~27 fps. Only the columns of each 8-row band
  that changed are sent.
- Frames are drawn at 140x120 and doubled to the panel. Board and Showroom
  use Scale2x (`fx_smooth_rows`) while the camera is close, and plain 2x2
  blocks when pulled back (`SHOW_SMOOTH_ZOOM` in `fx.c`, through
  `fx_smooths`). A frame that switches between the two is sent whole.
- RAM spare after the readings threads' stacks were trimmed (after 524; 4
  B on the Waterfowl at 521): Waterfowl ~2.2 KB, Corne ~5.1, Urchin and
  Forager ~7.0. The Waterfowl's rollers and knobs take most of the
  difference: the input thread and its queues ~1.6 KB, ZMK's queue of
  presses waiting to be sent (`CONFIG_ZMK_BEHAVIORS_QUEUE_SIZE`, 64: 1.5
  KB; 32 freed 768 B in builds 534-537, put back to the default), the
  encoders ~1 KB.
  After adding anything static, check `_end` in
  the release's `dongle-elf.tar.gz` (RAM ends at 0x20040000). Per-animation
  state goes in `fx_own` (`OWN_FITS`). The C heap is a fixed 4 KB, so
  running out fails the link.
- Stack: 6 KB on the display thread, 1 KB on the sending thread, 1 KB on
  the wire's (after 515). The Debug screen shows each one's deepest use
  (after 521). Build 524 on the Waterfowl, two and a half minutes in,
  Board shown: drawing 70%, sending 41%, wire 41%, the readings 11% of 3
  KB, the dongle's supply and temperature 25% of 1 KB each; the last three
  went to 1.5 KB, 768 and 768 B for ~2 KB of RAM back. Board's deepest
  calls take ~2.3 KB. `-O2` inlines more, so recheck after big changes.
- One animation at a time, in memory borrowed from an LVGL draw buffer. A
  transition's other picture is the last frame.

## What helped (biggest first)

- **Faces snapping to another tone** (after 460, no cost): Board's faces
  are flat in one of five tones, so anything in a face's tone that depends
  on the camera makes it jump a tone as the camera turns. Logging every
  face's tone for Board's idle wide shot (600 frames, Urchin), 63 faces
  changed tone, 6 of them suddenly (the light from behind switching on),
  the rest crossing over as the fog and highlight changed. Now none do:
  the light from behind fades in by the face's own turn, and the highlight
  is from a fixed eye up in front. Fog was first kept for closer shots
  (build 466), but while typing the camera cuts in and moves, and the
  dongle snapped most (its big faces fogged by their own first corners):
  logged while typing, 552 of 555 tone changes were the fog. It is gone
  (after 466); 0 changes idle or typing. Close-ups lost a little depth
  (far keys and the dongle a touch lighter). Showroom's photographic faces are graded and dithered, so
  they fade rather than snap; its glowing keys and the way in's tiles
  (`show_band`) no longer use the camera either. To check: print each
  face's tone and its terms from `show_face` in the preview, and match
  faces by solid number and normal (two parts swapping in the drawing
  order look like a jump; leave those out).

- **Sending on its own thread while the next frame is drawn** (`send_loop`).
  Anything touching `shown`, the palette or the panel waits for it
  (`wait_sent`).
- **Drawing less**: the backdrop only where no solid is, parts off the
  picture skipped before any maths, back faces skipped, and the glow and
  streaks only over rows that need them. This made Board about twice as
  quick.
- **Faces filled down their two sides** (`show_fill_monotone`): the set-up
  per face and per row was most of KEY, not the pixels.
- **The backdrop in perspective every 8 px**, straight lines between, and
  four pixels to a word.
- **Board's backdrop every 16 px, not 8** (after 508): idle wide shot
  (emulator, 120 frames from 60) Waterfowl 25.6 to 24.7 ms, Urchin 27.7 to
  26.9. FLR is the swirl (~3.2 ms now, ~4.1 before) and the desk shadows
  (~1.6): timed apart with a `stage()` after `board_floor`. The swirl lost
  a few of its thinnest bright ridges. The steps across a cell are kept in
  16ths, and worked out once a cell, not once a word (no change on its
  own). What is left is per pixel, ~12 cycles each.
- **The dongle's screen as a flat map** (`board_thumb`), not a second 3D
  render. It is drawn at half or quarter size while small on the picture
  (`board_thumb_level`), which is steadier and cheaper (SCR 2 to 1).
- **Scale2x only close up**: in the wide shot it made ~75% of the flicker
  and cost ~5 ms of CPU a frame (453 to 454: 19 to 21-22 fps).
- Scale2x itself works four pixels at a time and skips groups it doesn't
  change. Each pixel is sent as one 32-bit word into both panel rows.
- `-O2` for `fx.c` and `dongle_screen_fx.c`. 1 ms between frames instead
  of 5. Board leaves out the switch stems.
- Edges skip four pixels at a time over flat runs. The hot-key lookups run
  only when something glows (`show_hot`).

## Didn't help, or broke something

- **Fixed-point backdrop** (395): twice as slow on the dongle, though
  quicker on the PC.
- **SIMD edges** (`usub8`/`sel`, 433): no quicker. Building the masks cost
  what the compares saved.
- **Level of detail** (keys under 12 px drawn with fewer faces): saved ~6%,
  but the wide shot looked flat.
- **The 3D dongle's screen a quarter of its rows a frame**: each quarter
  cost half the whole, because set-up dominates.
- **Keeping the swirl's grid between frames**: the camera nearly always
  moves, so it was reused on 4% of frames.
- **Face tones that change with the camera** (rim light switching on at
  once, fog by one corner's depth): suspected of the wobble, but flicker
  was nearly all Scale2x's. Fixed later for the snapping, not the flicker
  (What helped).
- **The quarter-size screen map with keys as quads**: the keys vanished,
  each being ~1 px with a 0.6 px inset. They are now drawn as dots.
- **Each key's corners turned to the camera once** (after 506), not once
  for each face they are on: idle wide shot (emulator, 120 frames from 60)
  Waterfowl 25.6 to 25.9 ms, Urchin 27.7 to 28.1, all in KEY. From afar
  only a side or two of a key faces the camera, so turning all eight up
  front costs more than it saves.
- **Showroom's spare memory for Board** (after 506): nothing found to keep
  there. Board's backdrop changes every frame (time, the camera's turn and
  roll), and the edges a fill crosses are already sorted by top in every
  fill, shadows included (the desk shadows' own work is ~0.1 ms).
- **Code from RAM** (builds 532-534, Forager dongle): Board's edge pass
  (`board_edges_draw`, 1 KB; it took ~3 KB of RAM with the memory
  protection's rounding, more than the Waterfowl had) ran from RAM rather
  than flash. Filmed against 530 on the same dongle, ~13 s each: EDG ~9
  against ~9.5 ms, 21 against 20 fps; no gain. A small loop run over and
  over is what the flash's instruction cache keeps fast already; the big
  code (fills ~9 KB, the rest of the frame ~9 KB) won't fit in RAM.
- **Running out of RAM silently** (376-382: black screen, the heap down to
  36 B). `CONFIG_INIT_STACKS` was blamed first but wasn't the cause. The
  sending thread didn't fit the Waterfowl until the display thread's stack
  went from 8 KB to 6.5 KB.

## Next (most likely gain first)

Speed, wide shot (drawing-bound; aim for DRAW ~33 ms):

1. **KEY (15-16 ms)**. Run `tools/fx_m4.py --profile lines` on the wide
   shot first.
   - Less overdraw would help most: on a close-up a pixel is filled 2-4
     times (case, shadows, keys). Drawing front to back with a per-row list
     of covered spans would fill only the gaps. It is the most work. Static
     RAM has no room for a depth buffer, but LVGL's second buffer has a
     frame's worth free while Board runs (`fx_set_spare`, ~30 KB).
2. **CAS (6-7) + SHD (3-4)**. The fills already sort their edges by top
   (see Didn't help: the spare memory). What is left is each face's
   set-up and each row's spans (`show_span`'s rounding, the crossings'
   insertion sort); profile the wide shot by lines before trying.
3. **FLR (8-9 at 454, about 1.3 less after 508)**: up to build 541 the
   swirl (~12 cycles a pixel) and the desk shadows (~1.6 ms). Since, space
   is a flat fill a word at a time and ~420 stars (two hashes and a
   projection each, then a short line), with no desk shadows: should be
   well under; measure it next round.
4. **EDG (4 wide, 6-14 close)**: a wider fast path (groups inside one solid
   in two tones go per pixel now), and the streaks a word at a time.

Speed, close-ups (about even between drawing and sending):

5. **Double a band while the last is on the wire**: done after 515, to
   measure on the dongle. The bands go straight to the panel's MIPI DBI
   bus from a wire thread, in the two halves of `band` (4 frame rows
   each), so the sending thread doubles one while the other is on the
   wire; expected ~21 to ~23 fps close up, and transitions smoother.
6. **12-bit colour** (RGB444, COLMOD 0x03): a quarter less on the wire, a
   ceiling of ~36 fps instead of ~27. It means writing RAMWR ourselves and
   using a 12-bit palette. Render the themes at 4 bits a channel first:
   dark ones may band.
   - Rendered (`FX_PREVIEW_444=1 tools/fx_preview.py --stills` or
     `--themes`): Showroom's dark vignette breaks into rings with a green
     tinge and its white keys turn pink; Board's backdrop shifts tone (Nord
     goes grey, light themes lilac). Not without a 12-bit palette designed
     for it (dithering between its levels), and it only pays where sending
     is slower than drawing.
7. **Fewer windows**: done with 5: bands one under the other with the
   same columns share one CASET/RASET/RAMWR (a whole frame, one).

Steadiness (ask the user what they still see before starting):

8. **The switch between smoothed and plain**: as the camera eases back to
   the wide shot the picture changes look once (zoom 0.175-0.185; Board's
   wide shots are 0.14-0.17, close-ups 0.19 and up). If it shows, try
   switching on a cut or when the camera stops moving.
9. Done after 460: see "Faces snapping to another tone" in What helped.
10. **Showroom**: pulled back it is now unsmoothed too (its shots run 0.10
    to 0.41 zoom). Check how that looks, and extend `--steady` to it
    (`steady()` in `tools/fx_preview.py` only runs Board).
11. What is left of the wide shot's flicker is mostly the dithered
    backdrop. The edges' steps are softened by the fringe (below); if they
    still wobble, the next step is the inner side of the ink line (a
    boundary pixel the edge only just covers, half ink), which needs a
    second mark bit (ids are under 64).
