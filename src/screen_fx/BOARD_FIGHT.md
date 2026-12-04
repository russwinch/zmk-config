# Board's fight: the brief

The art direction for Board's damage, mechs and monster (the feature
branch `claude/board-transform`). How it works is in CLAUDE.md (Board's
notes) and the comments in `fx.c`; speed is in PERFORMANCE.md.

## What happens

- Space: stars streaking past, hyperspace as you type faster, a ringed
  planet far off. Every shortcut strikes its key with lightning.
- Damage builds with strikes, only while typing fast (80+ wpm; slower,
  the caps blown off come back) and heals over 5 min otherwise: caps
  blown off (arcs back to their switches), then lost to space, bare chrome stems with a red core, the
  cases chrome; the dongle's screen turns into a face.
- About a minute of fast typing (45+ wpm): the halves stand up as mechs
  (keys for a chest, chrome head, red visor, ribbed limbs) and fight.
  Typing on a half throws its mech's punches, a shortcut a heavy one.
  Enough health for about half a minute at 90 wpm, so there is action
  whenever you look up.
- Slow right down (under ~20 wpm) for 20 s and they fold back. Fight on
  to a knockout: the loser blown apart, the dongle grabs the winner and throws it at the camera or
  lunges to bite, the glass cracks and falls away over the board as it
  was, healed.

## Style (keep to it)

- Mecha horror: Terminator endoskeleton chrome, Giger biomechanical
  spines, Akira; staged like the boss fights in Final Fantasy VII and
  Resident Evil.
- Damage is physical, not cyber: caps blown off, bare switches, chrome
  showing through, sparks, arcs, debris. No glitch or digital effects.
- The dongle is the monster and must be scary: its screen a face, red
  eyes, chattering teeth; huge, on spider legs, watching.
- The halves are the fighters.
- Darker in the fight, Resident Evil: every face a tone or so darker
  (`BOARD_GLOOM`), the red (eyes, visors, the spines' cores) and lightning
  the brightest things; space dim, a third of the stars, no planet. Fixed
  camera angles held ~6 s, as in a survival horror game: high in a
  corner, low on the floor with the mechs towering, under the dongle's
  face, from behind it high and to one side (the dongle at the
  edge, not across the picture); a cut to a hit only on a heavy one (or 1 in
  10). Only during the fight: the themes and plain Board stay as they
  are, and a light theme's space stays light (the mechs still darken).
- Bold, matching colours within the theme; red is danger.

## What the panel takes

- Flat tones and ink lines. No dithering (it read as glitches), no
  gradients (they band), no fog (faces snapped between tones).
- Bright accents against dark, so things read at 140x120 doubled.
- Ink lines vanish against black space: give dark parts a rim (the chrome
  has one in the dim accent).
- Content can change to suit the hardware, as long as it keeps to the
  style.

## Speed

- Aim: 15 fps or more on the dongle during the fight, plain Board as it
  is (about 20). A POC may drop to 10.
- Emulator (Forager): Board 28 ms, strikes ~36, the fight ~34 (worst
  43; it was 47, worst 57, at build 548); the dongle is about 1.45x, so
  ~20 fps in the fight, ~16 at worst. What is left and what to try next:
  PERFORMANCE.md, Board's fight.
- The fight's edges have no fringe (the steps smoothed in wide shots):
  harder edges suit it, and it saved ~6 ms.
- RAM is tight (the Waterfowl least): new state in int16 or worked out
  from a seed each frame, not big static arrays.
