# The dongle's screens

Each build's release has a still of every screen (`screen-<n>_<name>.png`,
once per board for Debug, Status, Typist, Board and Showroom);
`tools/fx_preview.py` draws them on a computer ([`tools/README.md`](../../tools/README.md)).

## Controls (Config layer)

| Key | Does |
| --- | --- |
| Y / U | previous / next screen |
| I / O | previous / next colour theme |
| P | backlight: low, medium, high |

The screen, theme and brightness are remembered once left for 30 seconds. Until a
screen has been chosen, the dongle starts on Debug, which shows what works
without needing the keyboard to.

## Screens

| # | Screen | What it is |
| --- | --- | --- |
| 1 | Debug | a page of readings for chasing faults: [below](#debug) |
| 2 | Status | the board's keys, batteries, signal and connections at a glance: [below](#status) |
| 3 | Typist | your typing speed, and the board as it is, its keys lighting as you type: [below](#typist) |
| 4 | Board | the board in 3D in the theme's colours (cases, keycaps, dials), inked (each face a flat tone by how lit it is, with thin ink lines), flying through space: stars stream past, stretching into hyperspace the faster you type. Filmed like a fight scene: as you type the camera cuts from key to key, closer and quicker the faster you go, and the moment you stop it slows and pulls back. Three shortcuts (a key with Ctrl, Alt or Cmd) or more one after another power it up, like a 90s game on an old set: a flash, a ring of light swelling out from the key and the picture swaying, then the shortcut and its count. Every shortcut strikes its key with lightning, blowing keycaps off (they tumble, arcs crackling back to their switches, and drop back) and and while you type fast (about 80 wpm or more) damaging the board: hit it enough and caps are lost to space, the switches under them chrome with a red core, the cases turn to chrome and the dongle's screen becomes a face, eyes and teeth. Type fast (about 45 wpm or more) for a minute and it stands up to fight: each half becomes a mech (its keys its chest, a chrome head with a red visor), the dongle looms huge behind them on four spider legs, its face turning to whoever was hit. Typing on a half throws its mech's punches (a shortcut a heavy one); each hit strikes the other's keys with lightning and knocks caps off. At 90 wpm a fight lasts about half a minute. Slow right down (under about 20 wpm) for 20 seconds and they fold back into the board. Keep going to a knockout and the loser is blown apart, the dongle grabs the winner and either throws it at you or lunges to bite, the screen's glass cracks, and it falls away over the board as it was, healed. The damage heals slowly, over about 5 minutes, while you type slower. The dongle on the desk shows the board flat from above, its keys lighting as you type, and now and then the camera cuts to it. Turning a dial or roller turns it there and lights it up |

After 15 minutes without a key, or when the lock key is let go, a
screensaver takes over: **Warp** (stars to light speed), **Code** (an alien
script written down the page), **Life** (Conway's Game of Life) or
**Showroom** (the keyboard in 3D, in each board's own colours: white keys
on a dark grey case for the Urchin and Forager, on silver aluminium with
dark grey dials for the Corne, and the Waterfowl white with cream keys and
dials and silver rollers; the controllers under clear glass covers;
lit like a studio photograph and filmed like a car advert: the screen
breaks into tiles that tumble away with the board behind, then it cuts
between shots of the board on a desk, the dongle's screen showing static
that swells and sinks, its name and parts captioned in the letterbox). Typing reacts in each (in Showroom the keys go down);
the first key starts the way back to your screen. You see the typing in
the screensaver for a few seconds (in Showroom the camera stays on the
board a moment, rises to look over all of it, then drops down into the
dongle's screen and on in between its scanlines), then it switches like an old television changing
channel: the picture tears and jumps under static, your screen rolls down
over it, overshoots, snaps back into place, and takes its colour a moment
later. For now Showroom is the only
one that comes up.

After an hour idle the panel goes off like an old television, and a key
brings it back.

The animations show the batteries and the output along the bottom. A half's
level is amber at 15% or under, red and flashing slowly at 10%, fast at 5%.
A bolt means the half is on USB power; while charging, the Typist, Status and
Debug screens show the dongle's estimate of its level (ZMK's own reads near
100 from the charger).

A half that isn't connected flashes red and grey on every screen that draws the board but
Showroom, unless it said why as it went: grey when it went to sleep,
flashing green while the Keyboard Writer app (or a bootloader key) updates
it, and Typist, Status and Debug say `SLEEP` or `UPDATE`. Neither counts as
a drop.

The typing speed is counted as a typing test does: characters less
backspaces, five to a word, over the last 10 seconds.

## Colour themes

Typist, Status, Debug and Board take the theme's colours; the name shows
for a moment when it changes. The readings stay white (near-black on a
light theme), with one or two accents for captions, meters and held keys;
Board's cases and keycaps take the theme too. Every theme keeps green, amber
and red for good, weak and lost.

| Theme | Looks |
| --- | --- |
| ICE (the default) | white on black, ice-blue captions, steel cases |
| GRID | Tron: cyan, with orange for held keys, black cases |
| MONO | black, greys and white |
| PHOSPHOR | green captions and meters, white readings |
| ET66 | Braun's calculator: mustard captions, orange meters, brown keys |
| NORTON | the PC's text-mode blue, cyan and yellow, a grey case |
| TANGERINE | cream on burnt orange, a teak case |
| AVOCADO | cream and mustard on avocado green, a teak case |
| BRAUN | light: black on warm white, orange on what moves |
| CAUTION | light: black on signal yellow, a black case |

They are one line each in `colors.h`.

## Typist

| Part | Shows |
| --- | --- |
| lights along the top | the typing speed, a light per 8 wpm: green, red, then violet from 88 |
| under them | the typing speed, big |
| the board | drawn as it is, as in the README: keys white while held and glowing after, orange holding a modifier, violet holding a layer; all of a half flashing red and grey while it isn't connected (grey asleep, flashing green updating). Encoders are knobs that turn with them, the Waterfowl's rollers rolling sideways |
| bottom left, bottom right | each half's battery, its signal's bars (green, amber, red) beside it; `SLEEP` or `UPDATE` instead while it is away |
| bottom middle | the waves and the profile number (green when connected, white when paired, dim when free) or `USB` (green: listening, amber: computer asleep); after you switch profile, the new one flashes here for 3 s, even over USB |

## Status

Laid out like a racing car's steering wheel display.

| Part | Shows |
| --- | --- |
| signals along the top | each link's dBm (`--` in red when down, a half's `SLEEP` in grey or `UPDATE` in green when it said why); in the middle the waves and the profile number (coloured as on Typist) and the computer's dBm, or over USB `USB` (green when ready, amber when the computer sleeps); after you switch profile, the new one flashes there for 3 s |
| connection strips | under each Bluetooth link (none for the computer over USB), its last 40 minutes, a minute a step, each the minute's average signal in the same colours as the number: a dim line while all was well, and only trouble in colour, taller the worse: a short amber line for a weak signal, a taller red one for a red signal, a full-height red one where the link was down; a gap where the keyboard was idle (the halves may have been asleep) or a half was asleep or updating |
| the keys | as they are on the board, lit as on Typist |
| between the halves | only if something has gone wrong, one a line, worst at the top: `HANG` or `CRSH` (the dongle restarted), `CH` charging state failed, `XT` a half's crystal stuck on, `UE` USB reports not taken, `DR` the computer's link dropped, the dongle's temperature from 60 °C |
| over each battery | `DR` and how often that half's link has dropped, if it has |
| batteries | each half's level, volts and average draw in mW (`<` and the most it is likely to be, while still unsure), and a bar, which fills step by step while that half charges; between the bars a bolt while either half is on USB power |

## Debug

Whether each part of the keyboard works, and what has gone wrong. The typing
speed is on Typist, the battery levels on Typist and Status.

| Line | Shows |
| --- | --- |
| `CORNE 1:12:51 ACT 40ms` | the keyboard's name; the dongle's time up (`1h12`, no seconds, when a long name needs the room); `ACT`ive, `IDLE` or `SLEEP`; how long this screen takes to draw a frame |
| `RESET SOFT 02  19fps` | why it last restarted (`POR`, `PIN`, `SOFT`; red `WDOG`, `LOCK`, `BRWN`; all the reasons in hex), or a red `HANG`/`CRASH` with its code and address; the frame rate of the other screens over the last 10 minutes, a column each 20 s (30 fps full height): green at 24 or more, amber under 15, red under 8, nothing where Debug or nothing was showing; and the last 20 s's (the chart only when the restart's reason leaves room) |
| `L149 D149 R149` | a column each for the left half, the dongle and the right half, red when its link is down (the dongle's is to the computer): rows below. Over each, the build it runs (`DEV` not from CI; a half's `--` not known yet or firmware from before it), a half's amber when it isn't the dongle's |
| waves, `USB` | the Bluetooth profile in use, as over the animations (green: connected, white: paired, dim: free; flashing for 3 s after you switch); USB `--`, `PWR` or `HID` |
| `MEM 62% UE3 BNC 18ms` | LVGL memory used; only if there are any, `UE` and the USB reports the computer didn't take; the quickest any key has come back down, amber under 30 ms: maybe a bouncing switch (only when it fits before the key map). In turn with that, 2 s each, the most of each of the dongle's own threads' stacks used yet: `DSP` drawing, `SND` sending, `WIR` the panel's wire, `RDG` the readings, `MV` and `TMP` the dongle's supply and temperature; amber from 75%, red from 90% |
| `L3 NAV ⌃⌥⇧⌘` | the top layer and its name; the modifiers, lit while held |
| last line | the last key, keycode or encoder event, with the ms since the one before |
| key map | every key, lit while held; all of a half red while it isn't connected (grey asleep, flashing green updating). A key that doesn't light isn't reaching the dongle |

| Row | Shows |
| --- | --- |
| `dBm` | signal: green above -85 (all is well), amber to -90 (packets start going missing: move the dongle closer), red below (the link is about to drop). `E` and a code when the radio wouldn't say; `USB` while typing over it; a half's `SLEEP` or `UPDATE` while it is away |
| chart under `dBm` | the signal's last 30 minutes, a column a minute (its average, coloured as the number would be): weak minutes solid amber or red, a full red column where the link was down, full over USB, nothing while idle |
| `DROPS` | times the link was lost since the dongle started (not a half going to sleep or being updated), then why the last: `08` went silent, `13` the other end closed it, `16` the dongle did, `3E` never got going |
| `%` | the battery's level: amber at 15 or under, red at 10; the dongle's estimate while charging (ZMK's reads high), a bolt while on USB power |
| `V` | the battery's volts, to the millivolt (dim while charging: the charger's); the dongle's own 3.3 V supply |
| chart under `V` | the last 30 minutes of them, a column a minute, scaled to fit (at least 60 mV top to bottom) |
| `mW` | each half's average draw (`<` and the most it is likely to be, while still unsure) |
| `CHG` | the dongle's charging-state subscription: `OK`; amber `WT`, `Q`, `R`, `S` on the way; `NF` the half's firmware lacks it; red `E`+code or `TO`; red `XT` the half's 32 MHz crystal is stuck on (about 1 mW: reset the half). For the dongle, its temperature |

The draw (mW) is coloured by how long a full battery would last: green four
weeks or more, plain a week or more, amber under a week, red under two days.
It is worked out from the voltage falling, which takes a while: first it is
an upper limit (`<4.0`, no more than 4 mW), which a half drawing far too
much never gets low; after a few hours, a figure.

## Power probe

With the `power-probe` snippet (README, "Measuring the halves' battery
drain") the dongle reads each half's figures once a minute and shows them
at the top of every screen but Debug and Keys:

| Line | Shows |
| --- | --- |
| `CPU% RAD% HFX%` then `~MW` | the share of time each half's CPU is busy, its radio on and its 32 MHz crystal running, and an estimate of its draw in mW. `L`, `R`: since the half started; `l`, `r`: the last minute |
| `L 7.5MS L 30 DC11H V1` | the link's connection interval and peripheral latency (events the half may skip); the regulators: `DC` then REG1 and REG0, `1` on DC-DC, `H` powered through VDDH; `V1` VCC on |
| `LP0000 LK0 -- 12S 00` | the half's peripherals left on (hex bits: UARTE0, UARTE1, SPIM/TWIM0-3, SAADC, USBD, PWM0-3, QSPI, I2S, PDM, COMP); `LK` pins whose pull fights their level, and the first (port.pin); seconds since the read; the last read's error |

Each half's own nice!view shows the same for that half, with graphs of the
last hour.
