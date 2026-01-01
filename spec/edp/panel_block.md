<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# The panel's data in the image: one block (`design:panel-block`)

Every value of the panel that the code uses lies in one block of data inside the image. The code reads it in place. It is
`struct panel_profile` of `lib/panel.h`, made by `tools/gen_panel.py` from the panel's file. Before the first use the image checks it
(`svc/svc_panel_data.c`). A block that is not good leaves the device dark, and the update works.

## Where

| | |
|---|---|
| address | 0x6F00 (`PANEL_BLOCK_AT`), the last 256 bytes of the common area. Every code bank has a copy of the common area, so code of any bank reads the block without a bank switch |
| size | 188 bytes, layout number 1 |
| in the flash | the same place of each code bank, part of the image: written, checked and replaced together with the code |

The linker places no code there: the relocatable code ends at 0x6EFF (`Makefile` `CODE_END`, `budget.toml` `main_end`,
`tools/linkcheck.py`).

## What is in it

| part | content | from |
|---|---|---|
| head, 4 bytes | 'S' 'P', layout number, size of the whole block in bytes | the generator |
| limits | the tiers verified and nominal, the typical clock, the shortest totals (`design:panel-limits`) | `spec/video/panel_limits.tsv` |
| power sequence, timing, link | waits in ms, totals, lanes, lane speed, colour depth | `spec/edp/panel_profile.tsv` |
| register values | the values the formulas give for this panel and chip | the same, and `spec/chip/<chip>/panel_profile.tsv` |
| ids | up to 4, for `panel_id.md` | the panel's file, line `ids` |
| sum | CRC-16/CCITT-FALSE over all bytes before it | the generator |

Numbers of two and four bytes are stored low byte first, as the compiler lays them out. `make ACCEPT_ID=` puts one more id into the
last place and changes the sum.

**What is not in it, and stays code:** pins and their safe levels, the order of the power sequence, register addresses and the
indexes of the display format (`ip/scaler/dport_idx.h`), places in the flash, and the bounds below. No block can change them. It
holds no voltage either: nothing on these boards sets one.

## The check at start

Once per start, on the RUN clock, after the transmitter is off and its pins are set and before any value of the block is used. The
panel's supply and backlight are off then.

| code | refused when |
|---|---|
| 1 | the first two bytes are not 'S' 'P' (also an erased or zeroed place) |
| 2 | another layout number |
| 3 | another size |
| 4 | the sum does not fit |
| 5 | supply off to supply on under 500 ms, picture to backlight or backlight off to picture off under 50 ms, or any wait above 5 s |
| 6 | lanes not 1, 2 or 4; lane speed not 1.62 or 2.7 Gb/s; not 6, 8 or 10 bits per colour |
| 7 | a picture that does not lie inside its totals, or a total above 8191 |
| 8 | the free-running display clock under 25 MHz or above what the chip gives (`CHIP_DCLK_MAX_KHZ`, `hw/chips/`) |
| 9 | limits the mode policy cannot count with: a clock window or a range of totals the wrong way round, a shortest total inside the picture, a multiple of 0 |

The bounds are a. The 500 ms are the shortest time a data sheet of the panels in `hw/panels/` names for the panel's logic to
discharge. The 50 ms keep the light away from a panel without a picture. A right sum does not make a value safe, so codes 5 to 9 look at
the values too. `tools/gen_panel.py` makes the same checks: a panel file with such a value gives no image.

No check finds wrong register values under right numbers. Only the generator makes them, and
`tests/host/test_panel_profile.c` derives them a second time.

## A block that is refused

| part | what it does |
|---|---|
| panel | supply and backlight stay off for the whole run. State FAULT, error 0x2E E_PANEL_DATA. No command and no wake leaves it |
| LED | the fault blink, as in safe mode |
| inputs | the computer sees the monitor (hot plug, EDID), so that the cable can be used. No input gets a display plan |
| cable | works as always: DDC/CI, the reads over the debug slave, the update |
| record | the panel id record (`panel_id.md`, XDATA D8D0) says 0x10 + the code. `./silma status` says it in words |
| update | an image that an update brought is not confirmed (`spec/update/boot.md` UP.B.CONF), so the loader goes back to the last good one after its tries |

There is no built-in panel to fall back to: a guess about hardware is worse than a dark screen.

Tests: `tests/host/test_panel_block.c` (each code, every single flipped bit, the bounds; both boards).
