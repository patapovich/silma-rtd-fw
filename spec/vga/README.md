# Analog (VGA) input

Status: **the driver (`ip/vga/`) passes in the emulator; nothing of it has run on a board.** The PCB800869 has no VGA
connector, and no image for a board links the driver. Every line that only a board can settle is an `OF-VGA-*` row in
`spec/open_facts.md`. No text of this project says that VGA works before a board has shown a picture.

First scope: RGB with separate H and V sync, the plain VGA cable of a PC. Later, if a board asks for it: composite sync,
sync on green, colour difference signals (YPbPr).

## How sure each part is

| part | what it is worth |
|---|---|
| pins, converter, highest rate | certain |
| register layout | good |
| state after reset of pages 00 and 01 (F0-FF) | certain: this chip has the block at these addresses |
| state after reset of P01.A0-BE, P30.A0-E5, the port P00.5D | certain |
| sync processor, sampling PLL with its self measure, pattern to the scaler | certain, except for real sources |
| values, order and waits | probable: the sister chip has the same block |
| delays inside the chip, levels, colours | a start value, must be measured |

The rows are in `spec/chip/rl6492/regs.tsv` under the prefix `VGA_` (145 registers, 382 fields; `use` = `vga` at those the driver writes or reads).

## Pins

| pin | name | what |
|---|---|---|
| 122, 123 | V sync, H sync | stand 5 V with the chip off; H sync goes through a trigger with set levels |
| 124 | supply of the converter | 3.3 V |
| 125 / 126, 127 / 128, 130 / 131 | blue, green, red, each with its minus pin | stand 3.3 V |
| 129 | sync-on-green input | |
| 132 | ground of the converter | |
| 10, 11 | DDC clock and data of the VGA connector | open drain, stand 5 V with the chip off; channel 0 of the DDC block |

A cable detect line is no pin of the block: a board takes a free port pin for it, or none (then H and V sync say it).

## What a board has to have around the chip

Seen in the circuit of a VGA board with the sister chip; values are of that board.

- Each colour: 75 ohm to ground at the connector, a small series resistor, 47 nF into the plus pin. The capacitor is not
  optional: the clamp sets the black level behind it. The minus pin goes to the ground of the connector by the same
  resistor and 47 nF.
- Sync on green: from green by its own 47 nF with 1 Mohm to ground. Not needed for separate syncs.
- H and V sync: series resistor and a pull-down, so that an open cable is quiet.
- DDC: pull-ups to the 5 V of the cable and a level shifter to the chip's 3.3 V, so that the EDID can be read.
- The converter's supply has its own filter.

## Power and clocks

| what | register | note |
|---|---|---|
| input group supply | P6F.26, the isolation P1D.15 bit 0, P00.F1 bit 6 | the HDMI receiver's group; an image that shows VGA alone needs it on as well. With the group off, registers of the block do not take a write (seen with the factory firmware on P00.E2) |
| bandgap | P00.C6 bit 3 | every Silma image writes it at the panel start (rule `M1A.ADCBG`), before the group has its supply. It is not lost; the input's service writes it again all the same (`edp_adc_bandgap`) once the HDMI receiver's init has run |
| converter | P00.C6 bits 7, 6, 2, 1, 0, then P00.C7 bit 2 = 0 | the power saving bit is 1 after reset. Bit 5 is for sync on green |
| H trigger | P00.F4 bit 7 | off after reset |
| sync processor | P00.47 bit 7 = 0; clock P40.06 = 0x1D, 26.98 MHz | every Silma image sets that clock already |
| frame measure | P40.07 = 0x14, 87.70 MHz | the same |
| sampling PLL | P01.F2 bit 7 and P01.AF bit 0 = 0 | both 1 after reset, so today's images leave the block without power and nothing has to be taken back |

Leaving the input: PLL off, then the converter bits off, bandgap as it was.

## Never-write rules that a VGA image changes

- `M1A.ADCBG` lets P00.C6 and P00.D4 change in four bits only. An image with the driver has a row of its own,
  `spec/chip/rl6492/never_write_vga.tsv`: the converter's bits of P00.C6 open for two functions of `ip/vga/vga_adc.c`, with the
  values all on and all off. The bandgap stays on in every write (bits 4:3 are not theirs), sync on green (bit 5) stays
  off, and P00.D4 keeps the old row. No normal step of the input needs the bandgap off (two factory files leave it on, the input in use or not).
- `R1.ISP.VGA` stays: the programming slave on the VGA DDC channel stays enabled.
- Images without the port keep today's rules, byte for byte.

## Builds

An image has the driver when the file of its board names the port (`hw/boards/<board>.conf`, below). Every goal of
`make` works then, and the port comes from the file: `make` makes `vga_cfg.h` and `vga_edid.h` of the board from it, `make vgaedid` the bytes `spec/board/<board>_vga_edid.hex`.
No board of this repository has the port today.

For any other board the image is **for the emulator only**: `make trial PARTS=-usb-c,+vga` (release) and `make trial DEBUG=1 PARTS=-usb-c,+vga,-dac`. Its port
comes from a test description, `tests/host/boards/vga_emu/vga_cfg.h`. That file is marked as a stand-in: `tools/pack.py` packs such an image as a trial and
refuses the files that a flash tool takes. There `+vga` works for `link`, `gates` and `trial`. No LAB image has it. The DEBUG image leaves out the parts that only the bench uses (condition `extras` of `spec/build/modules.tsv`): the
adjustment needs their room. Every other image links nothing of `ip/vga/` and is byte for byte the one without this directory.

The driver runs in code bank 7, its step tables (`spec/chip/rl6492/seq/tables_vga.tsv`) and the sums of the adjustment in HICODE, the
mode table and the numbers of the PLL in bank 6. Its service is `svc/svc_vga.c`, as `svc/svc_dp.c` is the one of the DP receiver; the input service `svc/svc_input.c` serves both.

`PARTS=+vga` beside the USB-C input is the image with three inputs: HDMI, USB-C and the analog one. It exists as a release image of the layout L1b with the frames of the
functions at shared places (`docs/banking.md` "Frames at shared places", the default of both chips): without them the variables do not
fit, and a DEBUG image has no room for the code. Some modules lie in other banks there (`spec/build/modules.tsv`, condition `dp vga`). Its package is larger than the
staging slot of an update holds, so `tools/pack.py` does not make one yet; the emulator starts it from the linked image. It passes in the emulator only.

## On a board

The file of a board says that it has the port, in two places:

    [inputs]
    vga   = new

    [vga]
    syncs       = separate
    timing list = chip

`make` refuses what the driver cannot do: composite sync, sync on green, and a memory chip that answers for the timings. Such a chip sits at
the same address as the image's own answer, so both would pull the wires; a board with one needs it taken off or an image that stays quiet.
A pin that feels the cable needs no line, because the driver goes by the syncs.

Look at these on a new board before the first image, with its own firmware still in it:

| look at | why |
|---|---|
| 75 ohm, a series part and 47 nF in each colour, the same on the minus pins | without the capacitor there is no black level |
| which colour goes to which pins | the driver takes the order of the pin table above. A board with another order shows wrong colours; the capture stage can swap two of them (P30.A6), the driver does not do that yet |
| H and V sync each at its own pin, with a pull-down | an open cable must be quiet |
| a memory chip with eight legs at the DDC wires of the connector | see above |
| the registers of the block while the factory firmware shows a picture | the best source there is for the levels and the clamp of this board |

A DEBUG image with the port has more registers open to the debug slave than the others: the block can be read, and the levels that only real
cables settle can be changed in a running picture (`spec/chip/rl6492/debug/vga/`; `tools/gen_debug_tables.py --vga`). They are the H trigger, the
clamp, gain and offset, the edges and the line count. The power bits of the converter and the bandgap stay closed.

## Which input is shown

The inputs share the frame measure and the scaler's input, so only one can be measured at a time, and `svc/svc_input.c` says which. The select is `auto` after a start and is not stored; VCP 0x60 (`../ddcci/README.md` "Input")
asks for one input or reads the one in use. So does the menu's row Input: Auto, HDMI, VGA, with three inputs USB-C before VGA. The cards and the page Signal name the
input too (`../osd/README.md` "Rows of the analog input").

| select | what is shown | who measures |
|---|---|---|
| `auto` | the input that is shown stays until its signal is lost, then the other one is shown. A refused analog signal gives way to an HDMI picture | the analog input when the HDMI receiver has had no source for 3 s; at a start HDMI goes first, for 1.5 s. It keeps the measure until its signal is lost or refused |
| HDMI | HDMI alone | the HDMI receiver |
| analog | the analog input alone. A shown digital picture goes black first, 84 ms before the capture input changes | the analog input. The HDMI receiver waits, and measures anew when it gets the measure back. A DP source has no receive path |

With the DP receiver in the image too, `auto` goes by these rules (AUTO, BL-682):

- A DP source trains beside an analog picture: the link needs the receive path and the AUX channel, and the analog input uses neither. Once the link is trained the
  analog picture parks black and gives the capture input up, and the stream is shown when its description is accepted. So a DP source takes
  the place of an analog picture as it does of an HDMI one (`../dp/README.md` "Input select").
- A link that brings no stream for 5 s, a refused description and a lost link give the capture input back, and the analog picture is set up again (about 0.2 s).
  After the first two the DP input is barred as beside an HDMI picture: its next training gets no receive path until its source has been quiet for 5 s.
- While a DP picture is shown the analog input waits; when it goes, a held HDMI timing is shown first, then a waiting HDMI source is measured, then the analog one.
- An HDMI source does not take an analog picture's place: it cannot be measured beside it. It is shown when the analog signal goes, or when it is selected.

An input that may not measure still looks for its source: the analog one finds syncs, locks its PLL to the trial line and
waits, the HDMI receiver waits before its measure. So a select does not keep the panel dark: when the no-signal time is over
with nothing shown and the other input has such a source, the select goes back to `auto` (`../power/power.md` D4). The times
are.

## DDC and EDID

The port has its own DDC channel (channel 0: pins 10 and 11). The hardware answers at 0x50 from 128 bytes of its own RAM,
XDATA E000-E07F (two factory files load that place).
`ip/ddc/ddc_vga.c` copies the table there once, reads it back and lets the channel serve it; until then, and after a copy that
does not read back, the source gets no acknowledge (`../chip/rl6492/seq/ddc_isp_edid.tsv` steps 6, 10, 14). It needs no clock of the image, so it is
served in power saving too (belief, as on HDMI).

The bytes are `edid.hex`, made by `tools/gen_vga_edid.py` (`make vgaedid`) from `edid.tsv` over the board's HDMI
description. EDID 1.3 without an extension: analog, separate syncs, the three sleep states. Every timing is a row of
`modes.tsv`, and `tests/host/test_vga_edid.c` checks that the search finds it and that the mode policy shows it. The preferred
timing is the panel's 2048x1536 at 60 Hz with 197.27 MHz and a blank of 80 clocks. That is the shortest blank of all, and
only a board can say whether clamp and cables take it (OF-VGA-NATIVE); 1920x1200 with 154 MHz is the second one.

That list is for a panel of 2048x1536, and the bytes also name the size of the glass, so the files belong to one pair of board and
panel: the board's own one (`hw/tested.conf`), or that of the first board for `edid.hex` and the test description. An image without
the input can be built for any panel. One with the input stops for a panel that needs other bytes ("no image with an analog input",
or the timing that lies outside the range limits): the list of the HDMI input is fitted to a panel by `tools/edid_fit.py`, this one is not yet.

DDC/CI answers on this channel too, by the way of the images with two hosts (`../ddcci/README.md` "Channel"). The programming
slave stays on in every step (rule `R1.ISP.VGA`).

## Power saving

The panel saves as without the input, and the HDMI receiver then sleeps with the input group (`../power/power.md` P9, P9b, P10).
Before the group goes off the PLL, the converter and the sync processor go off, in this order. Every 500 ms the group comes up
for the receiver's look of 60 ms; the sync processor starts with it and needs 10 ms to see edges of H sync. With edges the
receiver stays awake and the search goes on; the panel wakes when there is a picture or a refusal to show.

| the source sends | what happens |
|---|---|
| nothing, or V sync alone | asleep; a look every 500 ms |
| H sync alone | no signal. The search tries it once with both signs, then the receiver sleeps again. It is awake for up to 2.5 s of every 3 s, the panel stays dark |
| H and V sync | awake; in the emulator the picture is there 0.5 to 1 s after the syncs |

The processor idles between its passes while no syncs are there.

## From nothing to a picture

| step | what |
|---|---|
| 1 | sync processor on, H trigger on, edge detectors on. H is there when an edge comes in each of 5 looks of 300 us |
| 2 | stable measure on; stable within 12 ms. Period and high time of H in clocks of 26.98 MHz |
| 3 | V edge within 90 ms, then the detection of the sync type: SEPARATE goes on, H alone is no signal, anything else is refused with its reason. The detection goes on running: the change flags need it. Without a V edge the other H sign is tried, then the detection decides |
| 4 | converter on (table "Power and clocks"), clamp pulse behind H sync, gain and offset at their reset value |
| 5 | sampling PLL with a trial line of 210 MHz / line rate clocks, then the capture stage: frame measure from the analog source (code 0x0B in P30.00). Its V syncs are counted with the stage's own flag (P30.E4 bit 4): the main capture's flag P00.03 needs a window |
| 6 | mode from line rate, lines, polarity, V width and H width |
| 7 | sampling PLL with the mode's clocks in a line, syncs made positive (P30.A1; its H bit is the inverse of the level that P00.4F bit 6 reads), window and delays of the capture stage, then the edge that takes V |
| 8 | scaler input from the analog stage: P31.00 bits 7:4 = 2 (set together with the measure of step 5) |
| 9 | clock, phase and place: the ones that are kept for this mode, at once with step 7; a mode that is not known is adjusted ("Automatic adjustment") |

While it runs, any of P00.4E bits 7, 6, 5, 3 means that the signal changed or went.

The noise reduction of page 33 (9 bits of the converter to 8) is not set: that page has no layout in the register database
(OF-VGA-NR).

### Clamp (for the long porch)

The clamp pulse is counted from the trailing edge of H sync, in pairs of clocks. With a back porch of 19 pairs or more it runs
from 4 to 16; with 9 to 18 pairs it is 6 long and ends 2 before the picture; with 3 to 8 it runs from 1 to the last pair but
one. It has to end before the picture, or the picture itself sets the black level. If the unit is single clocks
(OF-VGA-CLAMP), the same numbers end earlier.

### Sampling clock

`lib/vga_clk.c` computes the numbers.

- VCO = 14.318 MHz x (M + K / 16) / N; sampling clock = VCO / 2 from 100 MHz up, VCO / 4 below. A digital phase loop
  takes the rest, up to 0.35 %.
- Its two codes depend on a delay that the chip measures itself (P01.A4 / A5): start the measure, wait for its end, compute.
- A new count of clocks in a line can act without a new lock (P01.AA = 0x70): 100 of 100 small moves, the phase error back at
  3 units or less in the second look. Without `force` (0x60) the lock is gone for a while.
- Phase: P01.B4, doubled when the clock is VCO / 4, then a write of P01.B3 with its own value takes it over. The edge that
  latches H sync (P30.A2 bits 4:3) must follow the phase, or the picture jumps by a pixel (OF-VGA-EDGE).
- Lock is P01.B8 bit 0. The bit keeps its old answer while the PLL is off and up to 0.6 ms behind the next start,
  so the driver does not look at it before 2 ms. A driver of ours reports a lock that does not come; it
  does not go on without one. A lock takes 11 to 18 ms.

## Automatic adjustment

An analog source does not say how many clocks its lines have, where the picture starts or at which moment a pixel stands
still. The mode table gives a start; the measuring block of the capture stage (`ip/vga/vga_meter.c`) sees what is
right. It looks at the sampled picture wherever the window is and answers one question at a time: the edges of what is lit,
the sharpness (the sum of all steps between two neighbours above a limit) at one phase a frame, the brightest or darkest
value of each colour. The sweep looks at green alone: one phase a frame; with all three colours a phase takes three
frames. The order below is our own, tried in the emulator only.

| step | what |
|---|---|
| look | A mode that is not kept is looked at 1 s after it is shown, then every second, up to 120 times, until its picture is as wide as its lines. A mode that is kept is never touched by itself |
| edges | Two looks in a row have to agree within 4 clocks and 1 line, else the picture moves; 5 tries. Nothing lit: the end, all values stay |
| clock right? | 16 phases. Right at once when the picture has exactly its width and the worst phase is less than 3/4 as sharp as the best: with a wrong clock every phase is right somewhere in a line and all are about equally sharp |
| clock | New clocks = clocks x width / seen width, up to 4 rounds. Then the clocks around it, in steps of 2 as far as the edges can be wrong by a pixel or two. The one with the largest contrast between its phases wins, but the one of the width stays unless another is better by 1/8. Only for a picture that fills 19/20 of its lines |
| phase | 32 phases, every second one. The longest run within 1/8 of the best one, its middle (the 64 phases are a circle). Hardly any detail (a sum below the number of lines): the phase stays |
| place | Edges again. A side that is lit outside the window moves it; a picture inside the window leaves it |

A new clock acts without a new lock (P01.AA); the phase and its H edge are set again after it, and the display clock follows
by the new timing. V sync is delayed by up to 16 lines (P30 delay of the stage), so that the picture can move both ways
without a new window; it moves by a line a frame.

Every wait has an end. A sweep whose look came too late to know which phase its sum is of begins again.

**Colour** (`IN_VGA_COLOUR`) runs only when it is asked for, as it needs a white in the picture. The offsets go up by 16, the
darkest and the brightest value of the porch between clamp and picture are read and their middle becomes black; then the gain
starts at its least and goes up until the brightest value of each colour is 254; twice, then 2 codes more gain. A picture
whose brightest value is below 60, or a white that no gain brings there, leaves the levels as they were.

Results in the emulator, model with a known clock, phase and place: the exact picture (input CRC) from 1024x768 with the
clocks of a line off by -8 to +20, V off by -9 to +2 lines, H by up to 3.4 pixels, 640x480 to 1920x1080; dark: nothing changes.

## What is kept

`lib/vga_store.c`: clocks of a line, H start, V start and phase of the last 8 modes, and the six levels. A mode is known by
what is measured of it: line rate within 200 Hz, lines and sync signs. It goes to the settings log in slots of its own
(`spec/settings/README.md` "Analog input slots") with the usual delay, so it is there after a power cycle. A picture that filled
only a part of its lines is adjusted but not kept. A factory reset forgets all of it.

## By hand

DDC/CI (`spec/ddcci/vcp.tsv`, image `vga`): 0x0E clock, 0x3E phase, 0x20 and 0x30 place, 0x1E starts the adjustment, 0x1F
the levels. Clock and place are 0 to 100 with 50 for the table's value, a step is one clock or one line; a larger H moves the
picture to the right, a larger V up. A value set by hand is kept as an adjusted one, and the mode is not adjusted by itself
any more. While an adjustment runs, a value by hand is not taken. The menu page Source has the same six while an analog picture
stands (`../osd/README.md` "Rows of the analog input").

## Limits

| limit | value | source |
|---|---|---|
| sampling clock | 210 MHz |  |
| clocks in a line | 4096 by the counter; 3200 until tried | layout |
| line rate the EDID names | 30 kHz and more | the PC modes of the first scope |
| lowest line rate | 13.2 kHz with the period bits of the first two bytes; 3.3 kHz with the two bits of P00.52 | 26.98 MHz / 2047, / 8191 |
| lowest sampling clock | not known, about 9 MHz by the PLL formula | OF-VGA-LOWCLK |
| bits a colour | 8 |  |
| what the panel shows | the mode policy's limits as for any input: at most 65 Hz at full height | from `hw/panels/lp097qx1.conf` (101.2 kHz / 1545 lines) |

Of the 87 timings of the VESA list 65 are inside 210 MHz, and the policy of the LP097QX1 shows 29 of those. 70, 72, 75 and
85 Hz are refused by the panel's side, not by this input. The native 2048x1536 at 60 Hz fits with a short blank
(197.3 MHz at 2128 x 1545, 209.3 MHz at 2208 x 1580), close to the limit.

## Which mode is it

The input has no pixel clock and no packets: clocks in a line and the picture's start come from a table of timings, found by
what can be measured. Timings of the VESA list that the panel shows and that share line rate and lines:

| pair | told apart by |
|---|---|
| 1280x768 (79.5 MHz) and 1366x768 (85.5 MHz) | polarity, V width |
| 1400x1050 and 1680x1050 | V width 4 or 6 lines |
| 1280x960 and 1600x900, both 60.0 kHz and 1000 lines | H width only, 1.04 or 0.74 us: 28 or 20 clocks of the measure |
| 640x350 and 640x400 / 720x400 at 70 Hz | polarity (the panel refuses the 70 Hz) |
| 640x400 and 720x400 at 70 Hz | nothing; 720x400, the text mode, is taken |
| 640x400 and 720x400 at 85 Hz | one line of 445 or 446; the panel refuses both |

The table is `spec/vga/modes.tsv` (`make vgamodes` writes `lib/vga_rows.h`), the search `lib/vga_mode.c`. Its column `standard`
says where a timing comes from; the one row without a standard was measured. A row is a candidate
within 1.0 kHz, 1.0 Hz and 2 lines (two factory files take a row up to 1.0 to 1.3 kHz away, and have no such
limit for the lines: theirs stays the same mode with 14 lines more, ours asks the formulas then); the candidate with the nearest polarity and sync widths wins.

A timing in no row is not guessed at full size: the generalized formulas (CVT, GTF) give clocks in a line from line rate,
lines and polarity, and the adjustment checks the width. CVT names the aspect by its V width; GTF does not, there the
usual width of that height is taken. What does not fit is refused with its measured values.

## Interface

A kind of input as in `ip/in/in.h`, `in_vga_<verb>()`, so that the services stay as they are:

| verb | here |
|---|---|
| `in_vga_power_up()` | sync processor and trigger; the converter stays off until a signal is there |
| `in_vga_power_down()`, `in_vga_away()` | everything off before the input group; no syncs, so it may go |
| `in_vga_lock_step()` | one pass, never waits: steps 1-8 as states |
| `in_vga_status()` | NONE: no H; CLOCK: H, no mode yet; LOCKED: PLL locked; VIDEO: mode known |
| `in_vga_error()` | sync type not supported, no stable H, no V, no lock, no mode, above 210 MHz |
| `in_vga_meas_src()` | 0x0B |
| `in_vga_policy_in()`, `in_vga_timing()`, `in_vga_refused()`, `in_vga_gen()` | from the mode table and the measure |
| `in_vga_info()`, `in_vga_fmt()`, `in_vga_deep()` | RGB, full range, 8 bits, false |

The blocks behind it: `vga_sync.c` (sync processor), `vga_pll.c` (sampling clock and phase), `vga_adc.c` (converter and clamp),
`vga_cap.c` (capture stage), `vga_seq.c` (plays the step tables). Without registers, each with a host test: `lib/vga_mode.c`,
the search in the mode table, `lib/vga_clk.c`, the numbers of the sampling PLL, `lib/vga_adj.c`, the sums of the adjustment,
and `lib/vga_store.c`, what is kept. The adjustment is `vga_auto.c` with the measuring block `vga_meter.c`; the services ask it
by `in_vga_auto()`, `in_vga_get()` and `in_vga_put()`. A board switches the input on by its `vga_cfg.h`; an image without the driver links none of it.
