# Tools

## flash.py

Flashes a keyboard's devices in order (dongle, left, right): it waits for each
bootloader drive and copies the right file, so you only double-tap reset.
Python 3.9+, nothing else.

```sh
python3 tools/flash.py --list                      # keyboards and their devices
python3 tools/flash.py waterfowl-dongle            # newest ~/Downloads/firmware*.zip
python3 tools/flash.py waterfowl --firmware path/to/firmware.zip
python3 tools/flash.py waterfowl-dongle --download # latest main build (needs gh)
python3 tools/flash.py waterfowl-dongle --reset    # settings_reset first on each device
python3 tools/flash.py waterfowl-dongle --only dongle
```

With `--reset` each device is done twice, so double-tap reset again when it
asks. `--dry-run` shows the plan. It won't copy onto a board of the wrong type.

## fx_preview.py

Draws the dongle's screens on a computer (needs gcc, git and Pillow), into
`fx_preview_out/`:

```sh
tools/fx_preview.py                   # every screen as a GIF, and a contact sheet
tools/fx_preview.py --stills          # a PNG of each screen, 4x, the board's on each board (as on each release)
tools/fx_preview.py --board waterfowl # on another board's keys (or corne)
tools/fx_preview.py --saver typist  # each screensaver coming over Typist
tools/fx_preview.py --power keys      # the panel going off and on
tools/fx_preview.py --themes          # every colour theme
tools/fx_preview.py --contrast        # each theme's contrast ratios, low ones flagged
tools/fx_preview.py --steady          # how much Board's slow wide shot flickers (--plain: unsmoothed)
```

## fx_m4.py

Estimates the dongle's frame times without flashing: builds the screens for
its Cortex-M4 and runs them in an emulator, counting the chip's cycles
(needs `arm-none-eabi-gcc` with newlib, and `pip install unicorn capstone`).
Prints the average frame in ms, and Board's stages. The dongle takes about
1.45 times as long; use it to compare builds, then check on the dongle.

```sh
tools/fx_m4.py                          # Board on the Urchin, 100 frames
tools/fx_m4.py --fx 7 --board waterfowl # Showroom on another board
tools/fx_m4.py --compare origin/main    # main's code first, then yours
tools/fx_m4.py --fx 7 --transition collapse --from 0  # the way into Showroom, over Typist
tools/fx_m4.py --board forager --fight --frames 200 --from 50  # Board's fight (feature branch)
```

`--fight` starts Board's fight at once (typing kept at 90 wpm); add
`--knockout <frame>` for the end. `-D NAME=VALUE` builds with a define, to
time the code with a part left out.

With `--transition` it times a screensaver's way in (from `--base`, Typist
by default, into `--fx`), its way out (`detune`, `tune`) or the panel going
off and on (`crt_off`, `static`) over the whole run, and prints the
transition's own rows apart from the animation's frame.

## half_status_preview.py

Draws the halves' nice!view screen for a few made-up states, into
`half_status_preview_out/half_status.png` (needs gcc, git and Pillow).
`--probe` draws the power probe's page instead (`HALF_POWER_PROBE`), left
and right, into `half_status_preview_out/probe.png`.

## boards.py

Draws each keyboard to scale, from the measurements it keeps of its makers'
CAD files, into `docs/boards/` for the README (no packages needed).
`--header` also writes `src/screen_fx/boards.h`, the same shapes for the
dongle's Typist and Status screens.
