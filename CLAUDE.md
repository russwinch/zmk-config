# CLAUDE.md

## Git workflow: trunk-based

- Work and push on the branch; each push builds a prerelease to try.
- When it works and the user is happy, rebase onto `main` if needed and
  push the branch to `main` (`git push origin <branch>:main`). No pull
  request, and don't ask about one. Don't force-push `main`.

## Commits

Each build's release, which Keyboard Writer lists, is titled with its newest
commit's subject, so write that line for the person picking a build:

- Say what changes on the keyboard or dongle, area first: "Board: dials and
  rollers turn", "Keymap: Esc on the left thumb", "Waterfowl: rollers scroll
  faster". Under about 70 characters; no file or function names, no "fix
  stuff", "updates", "WIP".
- The body: why, what to look out for, and anything the flasher must know
  (which devices, a settings reset).
- One change a commit (a fix apart from a feature), so a build that breaks
  can be found by stepping back through them.
- No merge commits: their "Merge branch ..." subject says nothing. When a
  push is refused because a workflow ("Draw keymap", "Draw screens")
  committed in the meantime, `git pull --rebase origin <branch>` and push
  again: that only replays your own unpushed commits on top of the
  workflow's; never merge, never force-push.
- Cloud sessions work on a branch with a made-up name (`claude/<words>`). The
  release title leaves such a name out, so the subject has to say it all.

## Repo notes

- The keymap lives in `config/keymap.dtsi`; each `config/<shield>.keymap` only
  maps the 34 core keys onto that board. See README.md.
- Settings go in the widest file they are true for: `config/default.conf`
  (every build), `config/prospector_adapter.conf` (every dongle),
  `config/nice_view.conf` (every nice!view half), and only then
  `config/<keyboard>.conf`. Don't repeat a setting per board.
- The firmware only really gets checked by CI, so check the build run after
  pushing keymap changes.
- `keymap-drawer/keymap.svg` is redrawn and committed by the "Draw keymap"
  workflow; pull before pushing after a keymap change.
- `docs/screens/*.png` (the README's screen stills) are redrawn and committed
  by the "Draw screens" workflow; pull before pushing after a screen change.
- Keep the README's tables (boards, layers, timings, encoders) in step with
  the keymap.
- Docs are for people: README.md (boards, keymap, flashing, the dongle),
  `src/screen_fx/README.md` (the dongle's screens), `tools/README.md`. Keep
  them short: what a user sees and does, not how it works or which file does
  it. Implementation notes worth keeping go below, or in code comments.
- The dongle's Debug screen (`debug_frame` in `src/screen_fx/fx.c`) is for
  seeing what works, what doesn't, and how the boards compare. When changing
  it:
  - keep like with like: in the link rows, the readings (dBm, %, mV), then the
    link's troubles (drops, reason, charging-state reads), then the counts;
  - give as much precision as the reading really has (mV, not volts to two
    places; hundredths of a mW) and show its unit, in the column header if
    there is no room beside the value;
  - prefer live readings to fixed facts, and say why one is missing (`--`
    not known, an amber or red code for why) rather than leaving it blank;
  - a reading that can stick or fail must only blank itself: anything that
    waits on hardware or a half goes on a thread of its own, never in the
    frame;
  - render it with `tools/fx_preview.py` and look before pushing, and keep
    the Debug tables in `src/screen_fx/README.md` in step.
- When bumping ZMK (`config/west.yml`, and the same commit in
  `.github/workflows/build.yml`'s `uses:`), go through what leans on ZMK's,
  Zephyr's or LVGL's insides. CMake warns once Zephyr isn't 4.1.
  - The workarounds (Kconfig, "Workarounds"), each on by default with the
    upstream issue in its help: `CRYSTAL_OFF_AT_START`, `REG0_LDO`,
    `ENCODER_REST_PULLS_OFF`. Build with each `=n` in `config/default.conf`
    and see if the trouble is back (`XT` on the dongle's Debug screen,
    `DC11H` or a `LEAK` on the power page: the `power-probe` snippet);
    drop the ones upstream has fixed.
  - The dongle's Bluetooth controller settings in
    `config/prospector_adapter.conf` (zero-latency IRQs, the assert
    overhead), against a controller crash: see if it still needs them, and
    that Kconfig still takes them (it once said "assigned n but got y").
  - `&temp` disabled in `config/prospector_adapter.overlay` (Zephyr's driver
    hung after a flash; the dongle reads the register itself), and the
    `zephyr,sram` / crash-spot RAM there against the bootloader's RAM map.
  - Link-time wraps (CMakeLists.txt): `sys_reboot` (`half_goodbye.c`), ZMK's
    two USB HID send functions (`dongle_usb_count.c`), `zmk_wpm_get_state`
    and `raise_zmk_wpm_state_changed` (`dongle_wpm.c`); on the shared dongle
    `zmk_split_transport_central_peripheral_event_handler` (still called
    from `split/bluetooth/central.c`, its event still by value?) and
    `zmk_ble_put_peripheral_addr` (still where ZMK and the Prospector module
    take a half's slot?) (`shared_dongle.c`). Each calls its
    `__real_` so a rename fails the link; check they still mean the same.
    No `CONFIG_LTO`: it bypasses `--wrap`.
  - ZMK's VDDH driver's private data, read on the halves
    (`half_charging.c`, Implementation notes): compare the struct.
  - The halves' Battery Level Status CCC taken as the value's handle + 1
    (`dongle_half_info.c`): still Zephyr's `bas.c` attribute order?
  - `zmk_ble_put_peripheral_addr` used to find a link's half
    (`dongle_half_info.c`, `dongle_screen_fx.c`): it stores an address it
    doesn't know, so it relies on ZMK's central having stored it first.
  - LVGL's private display struct (`lv_display_private.h`, `buf_1`/`buf_2`
    in `dongle_screen_fx.c`), and the fonts taken from the Prospector
    module (`status_overlay.c`); the forager and prospector modules' pins in
    `config/west.yml`.
  - The Forager's dongle/Bluetooth switch (zmk-dual-mode, zmk-multi-dongle;
    forks pinned in `config/west.yml`): multi-dongle declares ZMK's private
    `zmk_split_transport_peripheral_bt_report_event` (`split/bluetooth/service.c`)
    and uses the split transport API; dual-mode's left-half images must still
    fit (396 and 352 KiB; the build fails if not). Pull upstream fixes into
    the forks before bumping. Our fork makes `settings_reset` then the
    packed file a full reset of the left half (a mode page holding another
    firmware counts as a first install): keep that if upstream changes it.
  - The power probe only: `z_nrf_clock_control_get_onoff()` and its `refs`
    (`half_power_probe.c`). Build with the snippet to check it still links.
- `tools/flash.py`'s `TARGETS` mirrors `build.yaml`: when a build is added,
  renamed or gets an `artifact-name`, update both (and `--dry-run` it). The
  Keyboard Writer app (russwinch/keyboard-writer) has its own copy in
  `targets.json`; its ZMK module is pinned in `config/west.yml`.

## Flashing

The user flashes with their Keyboard Writer app (russwinch/keyboard-writer,
see README, Flashing): it lists this repo's releases, one per build, and
flashes the devices in order. So when firmware is ready to try, don't spell
out `flash.py` commands. Say which release to pick in the app (`build-<run
number>`, and that it is a prerelease if it is a branch build), which devices
need it (a keymap or dongle-screen change only needs the central: the dongle,
or the left half without one) and whether a settings reset is needed.

### Settings-reset tags

From now on, when a commit needs a settings reset, tag it so the app turns its
reset on by itself (README, Flashing): a plain tag (not `git tag -a`, which
the app ignores) named `settings-reset/<why>`, `<why>` a few words joined by
hyphens that the app shows ("dongle-central", "more-bt-profiles"):

    git tag settings-reset/<why> <commit> && git push origin settings-reset/<why>

- A reset is needed when what a device keeps in flash no longer fits the new
  firmware: its split role changes (central to peripheral or back, e.g.
  moving to or from the dongle), a half or device is added to or removed from
  the split, a peripheral's identity or the BLE pairing/bonding settings
  change (`CONFIG_ZMK_SPLIT_BLE_*`, `CONFIG_BT_MAX_PAIRED`,
  `CONFIG_BT_MAX_CONN`, `CONFIG_ZMK_BLE_*` profiles), or the halves no longer
  pair. A keymap, behaviour or screen change does not.
- Tag the commit that makes the change, once it is pushed; every later build
  contains it. Only rebasing changes it: if the tagged commit gets rebased
  before reaching `main`, move the tag to the new one (`git tag -f`, then
  `git push -f origin settings-reset/<why>`).
- Pushing a tag builds nothing (`build.yml` only builds branches).
- Still say in the flashing summary that a reset is needed, and that the app
  will have switched it on.

### With `tools/flash.py`

Only when the user asks for it, and only possible when Claude runs on the
user's own computer: a cloud session can't see USB drives.

1. Agree the keyboard (`--list`) and whether to `--reset`. A reset clears all
   Bluetooth pairings, including the computer's, so only add it when asked or
   when pairing is broken (halves not connecting, wrong order on the dongle).
2. Make sure the firmware is current: `--download` takes the latest successful
   `main` build (needs `gh`); after pushing, wait for that build first. Or use
   `--firmware <zip or folder>`.
3. Run with `--dry-run` and check the plan.
4. Run it for real in the background. It never reads input: it prints a
   `>>>` line naming the next device, then waits up to `--timeout` seconds
   for its bootloader drive. Relay each `>>>` instruction to the user
   ("double-tap reset on the LEFT half") and report errors as printed.
5. Never pass `--force` (copies onto a board of the wrong type) unless the
   user has confirmed which device is plugged in.
6. After a `--reset` on a `-dongle` keyboard, remind them: dongle stays powered,
   and re-pair the computer (forget the keyboard there first).

## Implementation notes

- The dongle asks the halves for their charging state (`src/dongle_half_info.c`,
  sent by `src/half_charging.c` through the battery service's Battery Level
  Status) one request at a time, only after ZMK has finished setting the link
  up: ZMK can't wait for a free request while it subscribes to a half's keys,
  and when it couldn't, the half connected and showed its battery but typed
  nothing. The same goes for anything else the dongle sends a half: its
  nice!view status (`src/dongle_half_status.c`, a write through ZMK's split
  link) waits for `dongle_half_info_set_up` (a right half that typed nothing
  after flashing until the dongle restarted, build 574). Reading the halves'
  temperature or transmit power never worked, so don't add those back.
- Battery volts come from each half in tenths of a millivolt: ZMK's own
  reading, sent when it changes, each minute for 5 minutes after start-up
  or USB power changing, then at most every 5 (`src/half_charging.c`):
  sending every minute all the time (builds 360-491) went with both halves
  drawing 6-10 mW instead of about a percent a day. On a
  nice!nano it is worked out again from the ADC value ZMK's VDDH driver
  keeps (1.46 mV steps; ZMK rounds to 5), reading the driver's private
  data, checked against ZMK's millivolts; recheck the struct when bumping
  ZMK. Nothing is averaged on the half: the dongle's line fit does it. Don't
  read the ADC on the halves: their own 14-bit burst readings (builds
  343-355) drained both halves many times faster, even at one a minute.
  The draw
  (`src/dongle_half_drain.c`) fits a line through the charge left since
  unplugging, times the voltage now, and the charging estimate adds `CONFIG_HALF_CHARGE_MA`
  over `CONFIG_HALF_BATTERY_MAH` (per keyboard `.conf`) to the last level
  before plugging in.
- The shared dongle (`src/shared_dongle.c`, `CONFIG_SHARED_DONGLE`, on the
  Forager's dongle through `config/forager_dongle.conf`): ZMK's peripheral
  slot is the half for good, and `dongle_half_info.c` keeps everything per
  slot. Each half says its board and side (and whether its board has the
  dual-mode switch) in bytes 2-3 of its build value (`half_build.c`), saved
  per slot as `sdongle/ids`. The screens ask by half of the board in use
  (`shared_dongle_slot`/`_half`); anything that keeps per-half history must
  start again when the slot behind a half changes (`dongle_half_drain.c`).
  Typing never waits on identity: before it is known, keys pass through as
  they are. The dual-mode fork only gets two weak hooks
  (`dual_mode/handoff.h`), defined here; keep the fork's changes to that.
  `dongle_half_status.c` (the nice!view relay) still assumes slots 0 and 1:
  fix it with the Waterfowl's and the Aurora's tables.
- The 32 MHz crystal: started with USB power (after flashing), the
  bootloader hands over with it running, Zephyr's clock driver never sees it
  start and keeps it on for good (~0.25 mA, a half's whole budget again).
  `src/crystal.c` stops it before the driver starts (a workaround, see
  "When bumping ZMK"), and checks once a
  minute that the driver isn't stuck "starting"; if it is, the half sets
  Battery Level Status's charging fault "other" and the dongle's Debug
  screen shows `XT`. For more, the `power-probe` snippet
  (`snippets/power-probe`, `snippet: power-probe` on a keyboard's builds in
  `build.yaml`) turns on `CONFIG_HALF_POWER_PROBE`: each half's nice!view
  becomes a power page and the dongle shows both at the top of its screens.
  Diagnostics like it sit in Kconfig's "Diagnostics" menu; turn them on with
  a snippet or a build's `cmake-args`, not in the shared `.conf` files.
- `src/dongle_screen_fx.c` parks LVGL and writes frames straight to the panel
  (through its MIPI DBI bus, not `display_write`: a wire thread sends one half
  of the band buffer while the sending thread doubles the other);
  the animations' memory is one of LVGL's draw buffers, so only one animation
  runs at a time and a transition's other picture is the last frame. A whole
  frame takes about 35 ms over SPI at 32 MHz (`config/prospector_adapter.overlay`;
  the nRF52840 only has 8, 16 or 32). `CONFIG_DONGLE_SCREEN_FX_FRAME_RATE` (off normally) shows
  the frame rate and each frame's draw and send ms over the animations.
- The screensaver's transitions are worked out on the sending thread from a
  copy of the frame (`fx_transition_keep`) kept in LVGL's second drawing
  buffer (`keep`), while the next frame is drawn; their row functions in
  `fx.c` read only `tr` and its `kept` copy, never the animation's live
  state (that is being drawn meanwhile). See PERFORMANCE.md.
- Crashes: the reason and program counter survive the restart in a register
  and the first KB of RAM (`config/prospector_adapter.overlay` keeps it out of
  Zephyr's). Each release has the dongles'
  `.elf`s in `dongle-elf.tar.gz`: `addr2line -ife <dongle>.elf 0x<address>`.
- A half closes its link itself before sleeping or restarting into its
  bootloader (`src/half_goodbye.c`, `sys_reboot` wrapped at link time), with a
  Bluetooth reason the dongle reads as asleep or updating
  (`fx_status.half_away`): not counted as a drop. How a half that isn't
  connected looks is one rule in `fx.c`, `half_look`, for every screen that
  draws the board but Showroom (the screensaver, when the halves sleep): flashing red
  and grey dropped, grey asleep, flashing green updating. Any other loss, a crash
  included, is a drop as before.
- Encoder knobs: `encoder_keys` and `ENCODER_TURN_SIGN` in
  `src/dongle_screen_fx.c`, in the order of the dongle overlay's `&sensors`.
  Every screen gets the turns (`fx_input.turned`), and to the animations a
  turn is also a press of the knob's key position.
- The animations place keys on a 10x4 grid (the Waterfowl); Debug uses the
  matrix transform; Typist, Status and Showroom draw each board as it is from
  `src/screen_fx/boards.h`, written by `tools/boards.py --header` (with the
  README's pictures) and picked per dongle shield in `src/dongle_screen_fx.c`.
- Showroom builds the board in 3D from `boards.h` and draws it back to
  front with no depth buffer (the canvas holds which solid each pixel is,
  for the outlines); its way in finds the old picture on each falling tile
  ray by ray (`collapse_row`). Its colours are each board's own
  (`showroom_looks` in colors.h, by material, over `showroom_materials`),
  not `tools/boards.py`'s: no amber for boards.h's `FX_PART_EXTRA`. The
  photo look has a keycaps' run and a body's (`photo_run`). The controllers' covers are clear
  glass (`FILL_GLASS`), with the controller and screen drawn under them
  first (`show_under_glass`).
  Its look is photographic (`show_photo`, Showroom only): a lamp up front
  left (`photo_light`), each face lit at three corners and graded across,
  dithered (`photo_face`, `FILL_GRADED`), in runs of tones a quarter stop
  apart (`photo_palette`, after the captions, where Board keeps its own),
  and edges a few tones darker in place of ink (`photo_edges`).
- Showroom films the screensaver's way out itself too: the dongle fills in
  `fx_transition` from the first key (`stage_transition`), so
  `fx_transition_step` gives it `show_out`, and it flies up to an overview
  and down into the dongle's screen (`SHOW_OUT_*`) before the rows break
  up from `FX_SAVER_DETUNE_FROM_MS`. The screen's scanlines are its own
  (`static_lines`), so they widen as it closes in, darker once they are
  bands (`static_dark`).
- Board reuses Showroom's solids, camera and palette layout (coloured
  in `board_colors`, all from the theme: cases and dongle its `body`,
  caps its `cap`, extra keys and dials its `glow`; its own entries after
  Showroom's), and
  swaps the backdrop, ink and glint for its own (`BOARD_INK` and after).
  Its look is inked: each material's five bands are tones, darkest first,
  and a face is flat in the one nearest how lit it is (`show_toned`: key
  light, fill, back light, a highlight). Its tone must not depend on
  where the camera is, or faces snap to the next tone as it moves: the
  highlight is from a fixed eye, and there is no fog (by distance, it made
  faces snap while typing, the dongle's most); ink lines
  round each solid and where its faces meet. It draws the
  solids, then the backdrop where none is, then the shadows on it
  (`show_desk_shadows`, moving `SHOW_BG` tones to `SHOW_SHADOWED`). Dithering the faces
  between tones (build 407) looked like glitches on the panel. A single
  shortcut does nothing of its own; from the third in a row
  (`BOARD_POWER_FROM`) the picture powers up (`board_power_draw`): a flash a
  tone up, a ring from the key pushing the picture aside and rows swaying,
  timed by `in->step`; "a tone up" is board_own's `lighter` table (~4 ms a
  frame while it plays). It replaced an ink-and-screentone impact frame on
  every shortcut (up to build 494); a torn, broken-signal one was dropped before that, as it read as
  tearing with the camera moving. The key glow and streaks stay plain. The dongle's screen in the scene shows the board flat
  from above at 56x48 (`board_thumb`, `show_thumb`; the cases redrawn only
  when a half's look changes, the keys each frame), only while it covers
  `BOARD_THUMB_SEEN` pixels, and is mapped on ray by ray (`FILL_PICTURE`).
  While the screen is small on the picture the map is drawn at half or a
  quarter size (`board_thumb_level`, at most about two of its pixels to one
  of the picture's): any finer and it flickered as the camera moved.
- Board's wide shots soften the ink line's steps with a fringe: a pixel
  just outside a solid that the solid's edge comes within a quarter pixel
  of is half way to ink, found from the geometry while filling and marked
  in the canvas's top bit (ids stay under 128; `FX_FRINGE`). See
  `src/screen_fx/PERFORMANCE.md`, Board's fringe.
- Board and Showroom are smoothed (Scale2x) only while the camera is close
  (`SHOW_SMOOTH_ZOOM` in `fx.c`, set by `show_camera`, read through
  `fx_smooths`); pulled back they are doubled in plain blocks, as on a slow
  wide pan smoothing made the outlines wobble.
  It was a second 3D render up to build 420: ~30 ms one frame in four, and
  only noise at the size it shows. The backdrop is space (`board_floor`,
  after the solids, only where none is, four pixels a word; no desk
  shadows): stars streaking past along -y (`board_stars`), each worked out
  from its number and `board_flown` so none are kept, in a box round the
  camera so they turn with it but never come nearer; faster as you type
  (`board_speed`), hyperspace flat out and powering up. It replaced a
  dithered swirl (a dead channel, up to build 541) that showed banding on
  the panel; static and slipping bands (build 412) looked like a faulty
  screen, and scanlines and a rolling bar (412-413) were dropped too.
  The damage and the robot (brief and style: `src/screen_fx/BOARD_FIGHT.md`; `board_fliers`, `board_damage`,
  `board_robot_*`, feature branch): each moving part is drawn as it is
  from a camera moved into its own space (`board_body_enter`: the camera
  and lights through the inverse of a `board_xf`, scale included), so
  culling, shading and ink work unchanged; parts are sorted far to near by
  their middles (no depth buffer). Knocked-off keys leave a bare switch
  (`show_keys_off`), lost or taken ones a chrome stem and red core
  (`show_keys_taken`); on Board `MAT_METAL` is that chrome and `MAT_DIAL`
  the red (Showroom's rollers and dials otherwise). The face is drawn into
  `show_thumb` (`board_face`). The fight (`board_mech`, `mech_root`,
  `mech_chest`): each half a mech's chest, its limbs two-bone IK
  (`bone_limb`) into `board_bones` (int16, rebuilt each frame), the
  dongle scaled up behind on spines (`board_bone` with ribs). Its camera
  has fixed shots held `FIGHT_HOLD` (`FIGHT_*`): high in a corner, low on
  the floor, under the dongle's face, from behind it high and to one side, a cut to the hit.
  It is darker while they stand (`show_dim`, in tones: all but the red
  down, the red up; dim stars, no planet), with no fringe and no key
  shadows (`show_upright`). Phases (`board_phase`, `ROBOT_*`): up after
  `FIGHT_AFTER` of fast typing (`board_fast`), down after
  `FIGHT_GIVE_UP` slow; a knockout (`hp`, `FIGHT_HIT_HP`) runs the end
  (`END_*`, `board_end_step`): `board_carry` moves a whole mech, the
  dongle's front legs' IK reaches for the winner, the glass cracks
  (`board_crack_draw`) and stays falling after the board is reset. Build
  the preview with `-DFIGHT_AFTER=240.0f` (8 s, not a minute) and
  `-DFIGHT_HIT_HP=0.15f` to reach the fight and a knockout quickly.
  Emulator (Forager): Board 28 ms, during strikes ~36 (`tools/fx_m4.py
  --shortcuts 5 --frames 160 --from 70`), the fight ~34 (worst 43;
  `--fight --frames 200 --from 50`, `--knockout 60` for the end): see
  PERFORMANCE.md, Board's fight.
  Every shortcut strikes its key (`board_strikes`, two at a time):
  lightning from the sky above it, a flash a tone up, and keycap bits
  flying off, all in 3D from a seed, so nothing per bit is kept. Shortcuts
  reach it as `fx_input`'s `combo_mods`/`combo_key`, filled in
  `src/dongle_screen_fx.c` (`shortcut`).
- Making the screens quicker or steadier: `src/screen_fx/PERFORMANCE.md`
  (where it stands, how to measure, what helped, what didn't, what's next).
  Read it before optimising, and update it after each round.
- RAM: a dongle has a few hundred bytes to a few KB to spare (the
  Waterfowl least, ~2.2 KB after build 537: its encoders and scrolling take
  ~5 KB). Check `_end` in
  the release's `.elf`s (RAM ends at 0x20040000) after adding anything
  static. The C heap is a fixed 4 KB (`config/prospector_adapter.conf`), so
  running out fails the build; big per-animation state goes in `fx_own`.
  Builds 376-382 didn't start (black, no backlight) when the heap had been
  left 36 bytes; `CONFIG_INIT_STACKS` was suspected first and isn't to blame.
- Themes: one line each in `src/screen_fx/colors.h`. The readings stay
  neutral (white, or near-black on a light theme): the small text didn't
  read in a terminal palette's own colours.
  Colour goes in one or two accents, captions (`label`) and meters (`glow`),
  and Board's `body` and `cap`; strong, bright ones (dark red or blue
  vanished on the panel), Braun- and 70s-style pairings, no pastels. Check
  `tools/fx_preview.py --contrast` and the `--themes` sheet.
