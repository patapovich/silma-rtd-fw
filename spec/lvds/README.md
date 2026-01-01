# LVDS output: spec draft

Status: **draft with a driver that no image links; nothing of it has run on a chip.** No board of this project has an LVDS
panel. The driver (`ip/lvds/lvds_tx.c`, `lib/lvds_plan.c`) is compiled for the 8051, tested on a register model
(`tests/host/test_lvds.c`) and run in an emulator. No text of this project says that LVDS works before a panel has shown a
picture. What only a board can settle is an `OF-LVDS-*` row in `spec/open_facts.md`.

Scope: the RL6492 (RTD2556VD), panels of 6 or 8 bits a colour, one or two ports. The RL6432 has the same bit tables but a
second driver group and up to four ports: it needs a driver of its own.

## How sure each part is

| part | what it is worth |
|---|---|
| pads, highest clock, 8 bits, two ports | certain |
| register layout and reset values | good. The PLL and driver registers it shares with the eDP output are used by every image; page 39 beyond its first register was never read here (OF-LVDS-LAYOUT) |
| bit tables, clock channel, mirror | good |
| values, order and waits | probable: factory files write the same, never measured |
| levels on the pairs, delay between clock and data | a start value, must be measured |

The rows are in `spec/chip/rl6492/regs.tsv` under the prefix `LVDS_`; the PLL, the driver supply and the pads stay
under `EDPTX_`, because the two outputs share them. An image has one of the two. Steps: `spec/chip/rl6492/seq/lvds_tx.tsv`.

## Pads

| pins | port | pairs, from the lower pin on, plus first |
|---|---|---|
| 58-67 | A | 3, clock, 2, 1, 0 |
| 48-55 | B | 3, 2, 1, 0 (the four eDP lanes) |

Port B has **no clock pair**. What follows from it:

- A one-port panel hangs on port A.
- A two-port panel gets the one clock pair for both its halves. The source of the driver's rows doubles the drive current then;
  the five factory files for two ports do not (0x5520 = 00), and Silma does not either.
- With two ports the clock has to come out of the clock pads of port A. A setting that puts it on pair 1 or 2 pushes a data
  pair to clock pads, and port B has none: `lvds_plan()` refuses it (LVDS_E_PADS).

Each port carries up to 93 MHz. Two ports: 186 MHz, 1920x1200 at 60 Hz and 1920x1080 at 75 Hz with short blanking fit;
2048x1536 at 60 Hz (209 MHz) does not.

## Bit tables

A pair sends seven bits in one pixel clock of its port. The clock pair sends 1100011, so a pixel begins two bits before the
clock's falling edge. Slots in the order of time:

| pair | table 1, "VESA" | table 2, "JEIDA" |
|---|---|---|
| 0 | G0 R5 R4 R3 R2 R1 R0 | G2 R7 R6 R5 R4 R3 R2 |
| 1 | B1 B0 G5 G4 G3 G2 G1 | B3 B2 G7 G6 G5 G4 G3 |
| 2 | DE VS HS B5 B4 B3 B2 | DE VS HS B7 B6 B5 B4 |
| 3 | spare B7 B6 G7 G6 R7 R6 | spare B1 B0 G1 G0 R1 R0 |

- **A 6-bit panel has no pair 3 and needs table 2**: only there are the high six bits on pairs 0 to 2. With table 1 it would
  show the low six bits of the picture. `lvds_plan()` takes table 2 for it whatever the description says.
- A wrong table on an 8-bit panel is easy to see: colours are right in the dark and wrap round, or steps of four are missing.
- 10 bits a colour need a fifth data pair. This chip has no pads for it.

The spare bit is sent as 0. The colour bits outside the picture are black.

## Which pads carry what

The chip puts the pairs in the order 0, 1, 2, clock, 3 on the pads of the same names. Two settings change that:

| setting | pads 0 | 1 | 2 | clock | 3 |
|---|---|---|---|---|---|
| clock channel 0 | pair 0 | 1 | 2 | clock | 3 |
| clock channel 1 | 0 | clock | 1 | 2 | 3 |
| clock channel 2 | 0 | 1 | clock | 2 | 3 |
| mirror | the order of its channel from the other end, plus and minus turned |||||

The mirror is for a connector whose pairs run the other way. With channel 0 it brings the clock out on pads 1; with channel 1
it stays on the clock pads. The description names the pads that carry the clock, and `lvds_plan()` finds the channel.

## Description of a board and its panel

Whatever file describes them (an eDP board: `spec/panel/`), the driver needs these. `struct lvds_cfg` holds them.

| what | values | whose fact |
|---|---|---|
| ports | 1, 2 | panel |
| bits of a colour | 6, 8 | panel |
| bit order | VESA, JEIDA | panel; some panels have a pin that chooses |
| ports swapped | yes, no | board (or panel: which half is the first pixel) |
| pairs mirrored | yes, no | board |
| plus and minus turned | yes, no; for all pairs | board |
| clock pads | clock, 1, 2 (two ports: clock only) | board |
| signs of H and V sync | high, low | panel; most use data enable alone |
| common-mode voltage | code of EDPTX_VCM: 0x00 = 0.95 V, 0x0A = 1.20 V, 0x1F = highest | panel |
| drive | code of EDPTX_DRIVE | panel and cable |
| waits T1 to T5 | ms | panel |

Drive codes without a termination in the chip, by the names of the source, which are currents in mA:

| 1.5 | 2.0 | 2.5 | 3.0 | 3.5 |
|---|---|---|---|---|
| 0x30 | 0x48 | 0x50 | 0x58 | 0x60 |

Start with 0x58. The source scales the code by a byte of the chip's own trim memory where that is not 0; the driver does not
(OF-LVDS-LEVEL). It leaves out what no panel has asked for: termination in the chip, pre-emphasis, spread spectrum, single
pairs turned.

## Clock

The PLL of the eDP output runs in its LVDS mode: reference = the display clock, feedback divider 7, so its output is the bit
rate of a pair = 7 x pixel clock / ports (OF-LVDS-REF: how the divider for two ports gets in). Two bands follow from the rate
(the source compares the rate x 16/15; the factory files show the rows above 370 MHz only):

| rate x 16/15 | clock of a port | divider behind the VCO |
|---|---|---|
| up to 187.5 MHz | up to 25.1 MHz | 16 |
| up to 375 MHz | up to 50.2 MHz | 8 |
| above | up to 93 MHz | 4 |

| rate x 16/15 | clock of a port | band of the phase interpolators |
|---|---|---|
| below 250 MHz | below 33.5 MHz | 0 |
| below 400 MHz | below 53.6 MHz | 1 |
| below 600 MHz | below 80.4 MHz | 2 |
| above | up to 93 MHz | 3 |

Below 25 MHz a port the interpolators are out of their range (175 MHz is the lowest rate named): refused.

## Order

Up: pads supplied and high-impedance; set-up with the clock pair at a constant level; PLL set for the display clock; panel
supply on; T1; drivers on; T2; PLL on; 2 ms; clock pair on; T3; backlight.

Down: backlight off; T4; PLL off and clock pair at a constant level; drivers off; T5; panel supply off; pads off.

A new pixel clock: PLL off before the display PLL changes, set-up of the PLL, PLL on, 2 ms, clock pair on. The panel's
datasheet says how long it may be without a clock; a dark backlight over it is the safe way.

## What is left when a board comes

1. Rules: `M1A.EDPPINS` allows the pins 58 to 67 only as eDP lanes and from one function, and `M1A.DISPTYPE` names 1 as the
   ready check alone. Both need a line for an LVDS image.
2. The panel service (`svc/svc_panel.c`) calls eDP verbs, with link training and AUX. An LVDS panel has neither, and no
   "link lost" event either: the service needs the order above as a second way.
3. The display plan has to know the port limit of 93 MHz, and an even H total and width with two ports.
4. 6-bit panels: the dither has to go down to 6 bits, else steps of four show.
5. The brightness, EDID and OSD sides do not change.

First tests on such a board, before the panel is plugged in: read page 39 (OF-LVDS-LAYOUT), then the pair CRC and the
clock on a 100 ohm load.
