# The first image for a new board

`make first BOARD=<board>` builds the smallest image that runs on a board nobody has measured yet. It answers two
questions: does our start-up code run on this chip, and can a host read the chip through the HDMI cable. It shows no
picture.

## What it does

| part | first image |
|---|---|
| start-up | the reset entry of every image (kernel/crt0.s), crystal clock, 1 ms tick |
| watchdog | on, with the crash record, the boot counter and safe mode of every image |
| EDID | 256 bytes at 0x50: spec/edid_m0.hex with product code 25F1 and the name "Silma first" (tools/first_edid.py) |
| debug slave | 0x35, protocol v1 of spec/debug_slave.md, read only: spec/first/debug_peek_allow.tsv; no poke table |
| programming slave | 0x4A as the reset leaves it: the way back |

It has no event kernel, no services, no panel, no receiver, no key port and no flash code. On a board whose pins are not
known it writes no pin. Where the hot plug pin of the HDMI input is known, the image drives it once, just before its main loop: the EDID
is served by then, so the source sees a display when there is one to read (gpio_hotplug_show() of the chip's board_pins.h; on the
PCB800869 it does nothing). The code fetch keeps the read mode of the reset (FF6C is not written), which is enough at the
crystal clock. What it may write at all is the table spec/first/writes.tsv, and for the pins of its board
build/board/<board>/first_writes.tsv, made from the file of the board; tools/gates/gate_first.py compares every write
of the linked image with it, and `make first` stops before the packer when one is missing.

`make first LEARN=1` is the learner: a first image that is told the pins of a board by a computer (spec/learn/README.md).

The modules are the ones of the other images, compiled with `SILMA_FIRST`; only loader/first_main.c, loader/first_ddc.c
and loader/first_int1.c are its own. So a board that starts the first image has proven the start-up code, the tick, the
watchdog and the debug slave of the full image.

## The DDC channel is not known

An RL6432 has DDC0 to DDC3, and which of them the HDMI connector uses is a fact of the board. An image on the wrong
channel is mute. The first image therefore

- serves the EDID on all four channels,
- moves the one debug slave round them, 5 ms on each: a round takes 20 ms,
- stays on a channel for 30 s after the last command of a host there. Commands are counted, not interrupts: an interrupt
  line that fires on its own is not a host (next section).

The slave does not move while a command is under way, nor in the pass after a host called its address: a command that began
before the move would be served after it, and the slave would stay on the wrong channel.

A host that wants to talk repeats a read command until the right answer comes, with a pause that is not a whole part of the
round. An acknowledge is no answer: on the RTD2556T board 0x35 acknowledges while the slave is on another channel, the command
is lost and a read gives an older reply. So the host reads two bytes that differ, one after the other, for
instance D840 = 46 and D841 = 31. After the first command that is served the slave stays where it is. The channel is then read
from the block below.

The channel select code 0 is not part of the round: with it the slave stays on the channel before
(spec/debug_slave_park.md, P10), and the firmware would hold the clock line of another one.

On the RL6492 the slave stays on DDC1, as in every image.

## The interrupt line

On the first RTD2556T board INT1 fired about 25 000 times a second from the start, before any host had talked to 0x35 and
with only the two sources of the debug slave enabled. The slave still answered, but the handler took most
of the core. Two causes fit, and reading registers does not tell them apart:

- the line itself: FFB8 and FFB9 read 88 there and 80 on the RL6492 board, so both interrupt lines had seen an event. The
  chip has INT0 and INT1 as pin functions, low active;
- a flag that reaches the line although its enable is off: the clock activity and EDID read flags of DDC1 were up (FFE5 = 05).

The image therefore looks itself at the start, with the slave parked and its interrupts off. When INT1 is quiet it touches
nothing more. In level mode the core's flag IE1 follows the line, so each step switches one source and reads IE1
(loader/first_int1.c). Then it takes the first way that makes the line quiet:

| way | what | when |
|---|---|---|
| 0 | nothing | INT1 was quiet |
| 1 | the event flag of the line cleared | that was enough |
| 2 | the line switched off (FFB9 = 00) | quiet then, and a DDC interrupt made on purpose still reached the core |
| 3 | the EDID flags of every channel cleared in every pass | quiet after the first clear |
| 4 | INT1 off; the main loop reads the slave's flags and lets INT1 in for an event of the slave | no step helped, or more than 64 interrupts came in one pass later |

The test interrupt in way 2 is there because a line that is off may take the slave's interrupts with it, and a slave without
its interrupt answers nothing. With way 4 the slave is mute while the main loop hangs; the programming slave 0x4A still
answers. What the look saw is in the block below.

On the RTD2556T board the image found the line itself: INT1 stays asserted with the DDC class routed away,
after the event flag is cleared and after the EDID flags are cleared, and is quiet with the line off. INT0 does the same. The
image takes way 2; the slave then goes round the channels and the main loop makes its 1000 passes a second. What holds the two
lines low on this board, a pin or an input without a pin, is not known. A full image for this board needs the lines off too.

## The core image

`make first BOARD=<board> CORE=1` builds the same image with a test of the processor, the code banks and the RUN clock into
`build/first-core-<board>/`. Only a board that has nothing but a first image takes it (`status` in its file is not `works`); the
DEBUG image has these tests as commands (spec/core_test.md), but a first image takes no commands, so this one runs
them itself, one group after the other, before its main loop:

| group | bit | what it does |
|---|---|---|
| core | 01 | tests 1 to 8 of spec/core_test.md on the crystal clock |
| xram | 02 | one byte in each page F4 to FC, complemented and put back at once: where does the XRAM end |
| banks | 04 | calls into the banks 0 to 7 and back, and the sum of every code page of each bank against bank 0 |
| fetch | 08 | the fast read of the code fetch (FF6C = 60), the same sums again |
| run | 10 | M2PLL set up as in every full image, then the MCU on M2PLL / 4; the same sums again |
| again | 20 | the tests 3, 5, 6, 7 and 8 on the RUN clock |

The input look has the groups xram, banks, fetch and run only: its receiver and display code need the room, and the core test has its answers from
the other images.

After them the main loop sums one code page every 4 ms, in all banks in turn, and counts the pages whose sum is another
one than at the start.

- **Banks**: the image is one bank (code and constants below 0x6000, the input look below 0x7000, the show look below 0xA000). The packer lays a copy of it into the banks 1 to 7;
  a copy differs from bank 0 in the two bytes of `first_bank_mark` alone, B0 + bank and the complement of the bank's part,
  so every copy has the same sum. A call that lands in the wrong bank reads the wrong mark but does not crash.
- **A group that kills the image**: the group under way is noted in RAM that a reset does not clear (D8F0). If the next
  start of the same build finds the note, it skips that group, reports it as dead and goes on with the others. The group
  "run" counts as under way until the image has run for 5 s. A power cycle clears the notes.
- **Records**: each test leaves test number, argument, state, detail, result length n, the 8 header bytes of
  spec/core_test.md and n result bytes. They lie one after the other in the log, whose address and length are in the status
  block. The host reads them through the peek ranges of every first image, 13 bytes a read at most (spec/debug_slave.md).
  The new records: 21 = XRAM pages (a = first page; bit 0 the complement read back, 1 the old value read back, 2 the byte
  8 KB below changed with it), 22 = bank a (mark, shadow register inside and after, pages that differ, sum), 23 = fast
  read (FF6C before and after, pages that differ), 24 = RUN clock (P01 E5 before, at the switch and after; E0, E1, E4;
  FFED, FFE9, FFEE; pages that differ; polls of the settling loop; clock profile).
- **Writes**: spec/first/writes_core.tsv and, for the core test, writes_ctest.tsv, on top of writes.tsv. It writes no other pin than the first image.
- **Hot plug**: comes after the tests, about 2.6 s after a restart.

On the RTD2556T board every record came out as expected in six starts:

| question | answer on this die |
|---|---|
| processor | no difference to the RL6492 in the tests 1 to 8 (spec/core_test.md "Board result") |
| MOVX @Ri | MPAGE gives the page, P2 does not |
| end of the XRAM | F6FF: F4 to F6 hold a written byte, F7 to FC do not |
| code banks | 0 to 7, each from its own 64 KB of the flash |
| code fetch | FF6C = 60 works, on the crystal clock and on the RUN clock |
| RUN clock | the setup of the RL6492 images works; the tick says 87.7 MHz |

## The panel look

`make first BOARD=<board> LOOK=1` builds the core image with one more group into `build/first-look-<board>/`. It answers
which panel a new board has before any image drives it: it switches the panel's supply on for a moment, reads the panel's
own data over AUX and switches the supply off. The backlight stays off, no main link lane is started, and nothing is
written into the panel's DPCD.

Right at the start, before anything else, the image lets the backlight enable go and switches the panel's supply off: a restart may
find them on. "Backlight off" in this file means this: P6.4 let go, as the factory firmware does it (spec/board/rtd2556t_97.md). The group "look" (bit 40, loader/first_look.c) runs once per start, after the group "again":

| step | what | time | from |
|---|---|---|---|
| 1 | backlight enable and supply off, the level before the pin's function | |  |
| 2 | on the RTD2556T board the supply of power group A on (P8.0 = 1), 10 ms; ready probe of the display side (spec/chip/rl6432/power.md); step 1 again, because the pins of the group keep no function before; clocks, AUX PHY, AUX and hot plug pins | |  |
| 3 | wait with the supply off | 600 ms | T6 >= 500 ms |
| 4 | supply on; time until the panel's hot plug rises | at most 500 ms | T2 <= 200 ms |
| 5 | settle | 10 ms | T1 <= 10 ms |
| 6 | DPCD 000-00F, asked again every 5 ms while nothing answers | until 1.5 s after step 4 |  |
| 7 | DPCD 200-20F, then the EDID: its address pointer, 8 reads of 16 bytes (I2C over AUX) | |  |
| 8 | supply off; time until the hot plug falls | at most 600 ms | |

- The panel is not known when this image is made. The times are those of a data sheet for a 9.7 inch 2048x1536 panel
  (spec/panel/lp097qx1.md), and none is shorter than what the board's factory firmware keeps.
- The image has five requests, each with constant bytes, so the write gate sees all of them (spec/first/writes_look.tsv):
  no native write is possible. The only byte that goes to the panel is the EDID's address pointer, 00.
- **Records**, in the form of the core image: 31 = the display side (P00.F0, P01.DC, P80.06 as found, tries of the probe,
  P01.DC, P80.06 after, P9D 60, 61, 62, 64, 66, 67 as found, 61 and A0 after, hot plug, level of P8.0), 32 = supply on (hot plug before
  and after, ms until it rose, levels of P6.2 and P6.4), 33 = DPCD (a = 0: 000, 1: 200), 34 = EDID part a, 35 = supply off (ms it was on, ms until
  the hot plug fell, its level, last reply, tries, P9D.AF), 36 = levels at P4.0-P9.7, bit 0 = Px.0 (a = 0: as found, 1: power group A on,
  2: supply on), 37 = functions of P5.1-P7.0, registers 1019-1028 (a = 0: as the group came up, 1: supply on). Detail: 0 good, 1 refused, 2 busy, 3 silent, 4 short.
- If the group dies, the next start switches the supply off first and does not run the group again.

On the RTD2556T board a build that did not drive P8.0 found power group A off: 30 failed tries of the
ready probe, AUX registers all 00. With P8.0 = 1 the probe is good at the first try and the AUX PHY reads its reset
values. That build set the pins before the group had its supply, and the setting was lost: P6.2 stayed an input and the panel off. With
the pins set again after the probe the panel answers: hot plug after 39 ms, DPCD and the whole EDID, supply on for 55 ms
(spec/board/rtd2556t_97.md).

## The link look

`make first BOARD=<board> LINK=1` builds the panel look with one more step into `build/first-link-<board>/`: while the
panel has its supply the image trains the main link, reads the panel's verdict and switches the transmitter off again
(loader/first_link.c). It answers whether lane order, polarity, levels and link clock of a new board are right, before
any picture. The backlight stays off and the link carries the training patterns and the idle pattern only.

It comes between the steps 7 and 8 of the panel look, only when the panel answered there and its hot plug was seen to
rise in step 4. Three settings are tried one after the other, each from a transmitter that is off:

| a | link rate | spread | from |
|---|---|---|---|
| 0 | 1.62 Gb/s | down-spread as the factory firmware sets it |  |
| 1 | 1.62 Gb/s | none | tells a fault of the spread from one of the lanes |
| 2 | 2.7 Gb/s | none | the rate of the other board (spec/edp/link_training.md) |

| step | what | time | from |
|---|---|---|---|
| 1 | once: not before 50 ms after the hot plug | 50 ms | T3 >= 50 ms |
| 2 | link clock from off (spec/chip/rl6492/seq/dptx_cmu.tsv), N.F of the rate | 2 ms |  |
| 3 | transmitter on: scrambler and eDP mode, common mode, bias current, pull-downs off, supplies, lanes, termination, lane delays | 10 ms |  |
| 4 | the link clock's ready bit, its watchdog off | at most 20 ms |  |
| 5 | DPCD 600, 100, 101, 10A, 107; lanes and levels of this board | 10 ms after 600 |  |
| 6 | pattern 1 until every lane has clock recovery, pattern 2 until equalisation, symbol lock and alignment | at most 10 and 6 status reads, 1 ms apart | spec/edp/link_training.md |
| 7 | patterns off, DPCD 10A = 03, idle pattern; status and symbol error counts, the counts again | 200 ms |  |
| 8 | transmitter off, weak pull-downs on; status once more: the panel has to have lost the link | | LP097QX1 note 3 |

- The transmitter keeps the levels of the factory firmware. What the panel asks for in DPCD 206-207 is sent back to it
  in 103-106 and is in the record.
- **Writes**: spec/first/writes_link.tsv, on top of the panel look's table. The panel look itself keeps its own guarantee:
  its image has no native write. This one writes DPCD 100, 101, 102-106, 107, 10A and 600, each request with constant address bytes.
- `first_look_off()` also puts the transmitter off, between the backlight and the supply, at the start and at the end.
- **Records**: 38 = the transmitter as found (P38 80, 83-86, 88, 89, P55.02, P38.DD, P55 03, 0D, 56, 57, 73, P9C 10, A0), 39 = link
  clock (P38.D4 at first, ms until ready, P38.D4, P38 DD-DF, P55 00, 73, P38 89, 8E), 3A = training (DPCD 200-207 of the last
  read, status reads of pattern 1 and 2, levels sent, last request, its reply), 3B = idle pattern (DPCD 200-207, 210-217), 3C =
  DPCD 100-10F, 3D = transmitter off (DPCD 200-207, P55 00, 73, P38 8E, 91, P55 26, 36, P38 D5, D4); a = the setting. Detail as in
  the panel look, and 5 no clock recovery, 6 no equalisation, symbol lock or alignment. 3B and 3C only after a good training.

On the RTD2556T board the panel trained in all three settings, in four starts of four: clock recovery and
equalisation on four lanes at the first status read, at the lowest levels, and no symbol error in 200 ms of the idle pattern. With
the transmitter off the panel goes back to what it says before a training. So lane order, polarity and link clock of the board
are right (spec/board/rtd2556t_97.md).

## The colour look

`make first BOARD=<board> COLOUR=1` builds the link look with one more step into `build/first-colour-<board>/`: on the
trained link the image starts the chip's own display clock and timing and sends plain colours to the panel for about a
second (loader/first_colour.c). It answers whether display clock, display timing and stream are right, by the chip's own
CRC and by what the panel says, still with the backlight off. No input is used.

It trains the last setting of the link look alone (a = 2: 2.7 Gb/s, no spread) and comes after its step 7:

| step | what | time | from |
|---|---|---|---|
| 1 | display PLL from the crystal: down, M + 2 = 61, N applied, divider 1, loop, up, watchdog set pulse, offset 1952 / 32768 down, applied | 30, 8, 2 and 75 ms | the waits |
| 2 | display timing of the panel, running free; output = background colour, dither off; display CRC on | | spec/chip/rl6492/seq/display_freerun.tsv |
| 3 | three display V syncs, or nothing of the steps 4 to 7 | at most 50 ms each |  |
| 4 | framing of the main link on (P9C.C9 bit 0; the idle pattern does without it); stream: Mvid / Nvid, MSA, transfer unit, data a line; the transmitter counts Mvid by itself once, for the record | 45 ms | spec/chip/rl6492/seq/dptx_init.tsv step 24, spec/chip/rl6492/seq/video_on.tsv |
| 5 | video instead of the idle pattern at a V sync | | spec/chip/rl6492/seq/video_on.tsv |
| 6 | 30 frames against the tick | 0.5 s |  |
| 7 | black, red, green, blue, white, black, each with two CRC reads three frames apart; the panel's status and symbol errors before and after | 0.6 s |  |
| 8 | idle pattern, wait, display CRC, timing and PLL off; then the link look's step 8 | 45 ms | idle to supply off >= 40 ms |

- **Display clock**: crystal x (M + 2) / 4 / 2^p x (1 - offset / 32768) (and the same formula with other numbers in
  @f578296): 14.318 MHz x 61 / 4 x (1 - 1952 / 32768) = 205.343 MHz. This PLL is not the
  one of the RL6492, so the DPLL steps of spec/chip/rl6492/seq/display_freerun.tsv do not apply here.
- **CRC**: the same colours give known values on the RL6492: black 0, red 0D6BB3, green 510D6B, blue 99C8C5, then three
  zero bytes. The CRC is linear, so white has to be C5AE1D. The same values here mean the same pixels in the same places.
- **Writes**: spec/first/writes_colour.tsv and writes_stream.tsv, on top of the link look's tables, which keep their own guarantees: they have no video. The stream
  itself is loader/first_stream.c, which the show look has as well.
- The panel has its supply for about 1.8 s.
- **`HOLD=1`** (`build/first-hold-<board>/`): after step 7 white stays on for 15 minutes (`WHITE_SECONDS` seconds), at every start. Once a second it reads the
  panel's status and symbol errors, a display CRC and the FIFO flags and counts what is not right. Then the rest as above. While it runs, the EDID and the
  debug slave answer as always.
- **Records**: 3E = display clock (a = 0: as found, 1: set up): P01 BF, C0-C6, CA, D9, DA, P00.28, then for a = 0 P01 D7, DB, P00.10, P31.C0
  and for a = 1 P9C.C9 as found and the counted Mvid, three bytes; 3F = frames (ms, frames, P00 44, 45 = measured lines, P00.28, P9C 01, A4); 40 = colour a (R, G, B, CRC
  twice, P9C.A4); 41 = the panel at the start (a = 0) and the end (1) of the video (DPCD 200-207, 210-217); 42 = video off (DPCD 200-207, P9C.01,
  P00.28, P01 C2, CA); 43 = white held (a = 0: after a fifteenth of the time, 1: at the end): seconds, then counts of the reads with a lane or the
  alignment lost, not in sync, no answer, another CRC, no V sync, then all FIFO flags seen, reads with symbol errors for each lane, the first second with
  a fault (0 = none), the last DPCD 204, 205. Detail as in the panel look; 3 in 3E, 3F and 40 = no display V sync. Without it there are no records 3F to 41.

### The light look

`LIGHT=1` is the only switch that lights the backlight (loader/first_light.c): with plain colours, here, or with the picture of the input ("The show look with
the backlight"). `make first BOARD=<board> LIGHT=1` builds `build/first-light-<board>/`. After step 7 of the colour look, with
white on: 200 ms of video, brightness PWM on P6.5 (PWM5, 240 Hz from the crystal; half duty as the factory firmware starts), 20 ms, enable
P6.4 = 0. Then red, green, blue, white and black in turn, three seconds each, for ten minutes (`WHITE_SECONDS`), with the look of `HOLD=1` once a second but
without the CRC. Then P6.4 = 1, 20 ms, PWM off, 200 ms, and the rest as above (T8, T9 >= 200 ms, T14, T15 >= 10 ms). The crash and watchdog paths
release P6.4 too. The level of P6.4 does not tell whether the light is on: somebody has to look. Its writes: spec/first/writes_light.tsv, the only
table with P6.4 = 0. Record 44 = P6.4's level, functions of P6.4 and P6.5, PWM5 divider, enable, clock, duty (a = 0: on, 1: off again); of 43 only a = 1.

On the RTD2556T board the records of this step are as expected in four starts of four: display clock 205.35 MHz by the counted Mvid, 59.9 Hz by
the tick, the five colours with the CRC of the RL6492, the panel in sync without a symbol error. The first build had the framing of step 4
missing: the same CRC, but the panel not in sync and the FIFO flags 9C. With `HOLD=1` white stayed on for 900 s without a fault in any of the looks. P00 44, 45 do not show the lines of a frame on this die (5016): not judged.

## The input look

`make first BOARD=<board> INPUT=1` builds the core image with a step of its own into `build/first-input-<board>/`: it switches the terminations
of the HDMI input on, counts the source's TMDS clock (loader/first_input.c), locks the receiver PHY to a clock of 24 to 290 MHz
(loader/first_rxphy.c), measures the size of the picture (loader/first_rxmac.c), captures it into the scaler (loader/first_rxcap.c) and runs the
display timing of the panel in step with it (loader/first_display.c). It answers
which receiver of the chip the connector is wired to, whether the source sees a display and sends, whether the three data lanes run at its clock,
what picture comes, whether the scaler takes in every pixel of it, whether a display frame can last as long as an input frame, and how all of it
comes back after a source went away. The only interrupt it
opens is INT0 for the clock detector (loader/first_rxirq.c). It touches no key port and shows no picture: nothing is stored, and the panel stays
without its supply. It is not built on the panel look and does not go together with it.

The receiver is the one the board's factory firmware uses for this connector: MAC page 71, terminations and bias page 7A, a part of the clock
recovery page 7B. The steps run after the core tests, only on the RUN clock:

| step | what | time | from |
|---|---|---|---|
| 1 | records of the power groups and the receiver as found | | |
| 1b | supply of power group A on (P8.0 = 1), ready probe (spec/chip/rl6432/power.md), then panel supply and backlight driven off | 10 ms |  |
| 2 | detector reference M2PLL / 13 (P80.06), clock lane bias, power saving mode of the clock recovery: it gives the reference clock out, and without it there is none; detector clock on | 8 ms | (a count of 2750 for 74.25 MHz)@f578296 |
| 3 | HDMI, not DisplayPort (P7A.17 bit 0 = 0, **P7B.30 bit 3 = 1**), common mode, termination code, clock lane receiver on | |  |
| 4 | receive function on (**P71.AC bit 6**), then the lane inputs (P71.A7) | |  |
| 5 | detector: widest window, 4.7 ms to stable, both interrupts off, start | | spec/chip/rl6492/seq/rx_clkdet.tsv; divider and counting window (P71.E7 bit 6, P71.F6) from the second source |
| 6 | terminations on, then the hot plug of the board | |  |
| 7 | in the main loop a look every 64 ms, and at the tick after INT0: flags, latched count; a clock counts once two looks in a row gave the same count (within 2) | |  |
| 8 | one look later the PHY lock below, again at every look that finds the lanes off the clock | some 35 ms |  |
| 9 | behind every lock, in the looks after it, the MAC and the measure below | |  |
| 9b | with two equal results of the measure the capture below, one step a look | some 0.5 s |  |
| 9c | with the capture running the display side below, one step a look | some 0.5 s |  |
| 9d | with the display side in step the picture on it, below | some 1.5 s |  |
| 10 | with a picture for 2 s the hot plug let go for 0.5 s, six times in all | some 20 s |  |

**The PHY lock** (registers of page 7A in spec/chip/rl6432/regs.tsv):

| step | what | time |
|---|---|---|
| a | test output off, offset range 3, CMU watchdog off, clock buffer without hysteresis, digital part out of reset (P7B.00 = 07), ready signals of clock, equaliser and data by hand | |
| b | CMU off, lane 2 as its reference path, lanes on one by one (P7A.1A F0, F1, F3, F7), loop, gains of the digital clock recovery, dividers of the band (below); ready signals low, lanes through a reset (P7A.3A 00, F0) | |
| c | equaliser adaptation: modes, gains, limits (P7A.E0-FA), start values of the three lanes (P7A.A2-A9, B, C) loaded, all loops off | |
| d | equaliser of a low rate, offset calibration once (P7A.24 bit 6: 1, 0, 1) | 2 ms |
| e | frequency lock detector automatic, through a reset | 3 ms |
| f | CMU on (P7A.1B bit 7), P7A.3A = FF | 2 ms |
| g | clock out, equaliser on, loops of the band | 3 ms |
| h | the loops without bit 6, data out; lane inputs off and on with the swaps of the board (P71.A7 = 6F), lane FIFO through a reset | 20 ms |

**The bands** (at 28 counts on both ports; before that, the factory firmware's set-up called for every clock from
25 to 340 MHz, its writes compared). Count = the highest count of
the clock detector in the row, 26.984 kHz each:

| clock | count | P7A.2E 2F 1F[5:4] 20 21[2:0] and 44[7:5] 5A-5C A1 A2 A5 E0 E7 22 23 (A1, A2, A5: of all three data lanes) |
|---|---|---|
| up to 37.5 MHz | 1390 | 1D DF 00 4C 04 20 00 84 00 B2 1F EE 60 |
| up to 70 MHz | 2594 | 31 8F 00 24 03 20 43 86 00 B2 1F EE 60 |
| up to 75 MHz | 2779 | 31 8F 00 24 03 20 43 8A 00 B2 1F EE 60 |
| up to 100 MHz | 3705 | 7C F3 00 10 02 20 43 8A 00 B2 1F EE 60 |
| up to 150 MHz | 5555 | 7C F3 00 10 02 20 C3 8C 0C F2 37 EE 60 |
| up to 200 MHz | 7409 | F9 F3 01 10 01 0F C3 8C 0C F2 37 EE 60 |
| up to 250 MHz | 9261 | F9 F3 01 10 01 0F DF 5C 0F F2 37 6E 60 |
| up to 290 MHz | 10742 | F9 F3 01 10 01 0F DF 5C 0F F2 37 68 28 |
| up to 300 MHz | 11112 | as the row above, with the second start of the equaliser below |
| up to 340 MHz | 12596 | F3 F3 01 10 00 0F DF 5C 0F F2 37 68 28; P7A.2D bits 1:0 = 3, P7A.31 = 33, P7A.39 bit 0 = 1 |

P7A.A1 is the value while the lock is made. At 150 MHz the factory firmware takes the gain 0F from count 5554 on and the rest of the
row from 5558 on; ours change together, so a source at exactly 150.0 MHz (5557) has the row above here and all but the gain of the row below there.
The rows from 290 MHz on are, right on the board to 340 MHz and above on the first connector; the input look above ends at 290 MHz, the full firmware (rxphy_rows.tsv) has them.

**A source exactly at an edge**: the board counts the clock / 26.984 kHz less 1.1 to 1.35 (933 at 25.175 MHz, 999 at 27.0, 2407 and 2408 at 65.0,
2750 and 2751 at 74.25, 5502 at 148.5, 7753 at 209.25, now and then one more), so 37.5, 70.0, 75.0 and 100.0 MHz lie in the row below the edge
(1388, 2593, 2778 and 3704) and 150.0, 200.0 and 250.0 MHz in the row above (5557, 7410 and 9263). Our edges in 0.1 MHz do the same:
37.6, 70.1, 75.1, 100.1, 150.0, 200.0 and 250.0 (CHIP_TMDS_BAND_LO_100KHZ). Seen on the board: a source at exactly 37.5, 70.0, 75.0,
100.0, 150.0 and 200.0 MHz took the row and the count meant for it and the receiver kept its lock; 250.0 MHz not.

**Above 200 MHz every data lane has its own VCO** (analog clock recovery). It waits for no status bit: the order and the times are all there is.
Steps a, c and d are those of the table above with the values of the band; what is different:

| step | what | time |
|---|---|---|
| b | analog clock recovery of the lanes 0 to 2 (P7A.2A bits 7:6 = 1, 2B bits 7:6 = 3; the clock lane keeps the other way), lane 2 not the reference path (P7A.1B bit 0 = 0, bit 5 = 1), P7A.1E = 43, P7A.31 = 55. Up to 200 MHz these are 0, 0, bit 0 = 1 and bit 5 = 0, 6E, 4C | |
| e | frequency lock detector automatic, CMU on, lane 0 with the equaliser on (P7A.12 = 17), then the detector through a reset; at once the loops of the band, DF | 3 ms (the factory firmware 0.3 ms) |
| f | the loops off for good; P7A.2C bit 4 = 1, P7A.12 = 15, high gain of the summing stage (P7A.1D bit 4); start value of the servo by the offset of the lane, loaded with 20 (P7A.AA); offset calibration again | 2 ms (0.13 ms) |
| g | the bands the detector found (P7A.36-38) by hand into P7A.32-34, automatic off (P7A.2C = 15), twice the charge pump current (P7A.31 = 5A) | 1 ms (20 us) |
| h | the loops closed by hand (P7A.2C = 75), 1 ms later the current back (P7A.31 = 55) | 1 ms each (70 us) |
| i | data out (P7A.12 = 1D, P7A.11 bit 0); the lane inputs and the lane FIFO as in step h above | 20 ms |

**From 290 MHz on the equaliser starts twice**, between the steps e and f:

| step | what | time |
|---|---|---|
| e1 | the limits of the running adaptation recorded (P7A.F2 bit 0 = 1) | 1 ms (the factory firmware 0.13 ms) |
| e2 | recording and all loops off; per data lane the recorded limits 4 and 2 read (P7A.F2 bits 7:6 lane, 5:1 limit; value in P7A.F3). Limit 4 at 10h or more: tap 2 starts at 6, tap 1 at the sum of the two limits, both loaded (P7A.AA = 06, then 00). Below 10h the lane keeps the start values of the row | |

The factory firmware leaves limit 2 out on port D2 up to 340 MHz and adds it in every other case; ours adds it always. Above 300 MHz twice the
charge pump current is P7A.31 = 36. Port D3 has the same on page 7C, with the bit of P7A.39 at P7C.22 bit 0.

After a lock the factory firmware reads threshold and tap 0 of each data lane, and locks again when one has threshold 0 with tap 0 at 15h or more. Ours does
not: in 800 locks at 148.5 to 340 MHz the threshold was 04 and tap 0 at most 07, without a bit error (one short cable).

- P7A.0E, 10 and 3A stay as step b left them (02, 42, F0): the ready signals by hand and the last release of the lanes belong to the way of the CMU.
- Start value of the servo (P7A.A3, B3, C3): 90; 88 for a lane whose offset (P7A.28-2A bits 4:0) is below 08, 98 above 18. The factory firmware looks at
  P7A.27, 28 and 29 for the lanes 0 to 2, one register before the ones the register database names; we take the lane's own. The board's
  offsets behind a calibration were 0E to 11 in every record, where both give 90.
- The RL6492's way (spec/chip/rl6492/seq/rx_phy_lock.tsv, procedure F) also counts the VCO and tries the band beside; the factory firmware of this board does not.
- A source of 209.25 MHz (2048x1536 at 60 Hz) locks this way: 133 counts on every lane, 2208 x 1580 measured. Above it nothing has been at the input.

- **Locked** = the counter of P71.CA[28], [29] gives the same for the clock lane and the three data lanes: 373 at 74.25 MHz (within 2 counts). Without a clock on a lane the counter does not end. The decoder's own flags (P71.A4 bits 7:3) then
  tell that a picture comes.
- **A count takes 1024 clocks of the lane**: 13.8 us at 74.25 MHz, 38 us at 27 MHz, 43 us at 24 MHz. It is asked for every 5 us, for 60 us at most
  (spec/chip/rl6492/seq/rx_mac_verify.tsv step 13). Before build 34B2A68E the image gave up after some 14 to 15 us: at 65, 27 and 25.2 MHz the lanes were
  right and the decoder saw the picture, but the count was not ready, so the image called them unlocked and began again.
  Since then sources of 27.0, 40.0 and 65.0 MHz lock on the board, 1025, 692 and 426 counts on every data lane, and their pictures are measured
  right. 25.2 MHz lies in the row of 27 MHz and has not been at the input again.
- **Power group A feeds the analog part**: without P8.0 = 1 the clock is counted all the same, but the offsets P7A.28-2A read 00 (10 with
  it) and no lane ever gets a clock.

**The MAC and the measure**, one step a look (the registers are those of the RL6492's page 02, here on page 71):

| look | what | from |
|---|---|---|
| a | the decoder: outputs off, packet slots for the AVI InfoFrame and General Control, no watchdog on the video, no HDMI 2.0, HDMI or DVI by what comes, filter of the data enable; then data and clock out (P71.B9 = 0, port 30 bit 3, port 80 bit 7, P71.A6 bits 6:3); the off-line measure set up on source **2** and stopped | spec/chip/rl6492/seq/rx_mac_init.tsv, rx_mac_verify.tsv, rx_measure.tsv steps 15-17 |
| b | the measure started, continuous | rx_measure.tsv step 19 |
| c | at every look: error flags; with P30.02 bit 7 = 0 a new result is taken over (bit 6) and read. An error flag starts it again from its set-up | rx_measure.tsv steps 22-33 |

- **Source of the measure** = 2 for receiver page 71 (the only one of the 16 that gives a result). Without a result the
  registers keep the last one, so only P30.02 bit 7 = 0 tells of a new one.
- **Time base**: the crystal, as P40.07 comes up (0D): 381 clocks for a line of 37.5 kHz. With P40.07 = 14 (M2PLL / 4) it is 2338 clocks.
  The two agree with the TMDS clock divided by the H total.

**The capture** (loader/first_rxcap.c), once the measure gave the same size twice; a picture that goes away or changes its size starts it over:

| phase | what | until | from |
|---|---|---|---|
| search | double buffer of page 31 off, path 0 of P31.00 = **5** (receiver page 71), P00.10 = 0D, syncs neither turned nor delayed; the boundary search over the whole frame | three looks with an input V sync (P00.03 bit 0) | rx_measure.tsv steps 35-49 |
| window | the area found must have the active size of the measure. H start = the start found + 1, V start = the start found; an H start above 10 goes into the H sync delay (at most 973), the register takes the rest less 2; then the CRC behind the window: P36.00 = 00, 08 | three looks with a V sync | spec/chip/rl6492/seq/disp_capture.tsv |
| compare | the input CRC (P36.01-06); the decoder's CRC started (P71.A4 bit 0: 0, 1), awaited (P71.A3 bit 7) and read (P71.A5, six times); one look later the input CRC again. The same as before: the picture stood still, and the two CRCs are compared | for ever |  |

- **The two CRCs are the same only when the window is right to the pixel.** The decoder's CRC covers the data enable of the source and knows nothing of
  the window; one pixel or one line beside it, one less or none at all gives another value behind the window. So it needs no
  known picture. On the board they were the same in 627 still pictures of 627, in four starts with six returns of the source each.
  With known pictures the CRC is the reckoned one at 1280 x 720, 1920 x 1080 and 2048 x 1536. 000000 is a black picture or none.
- **The measure can stay wrong** when the source starts a frame anew in the middle of another one: seen at 720 x 480 only, 478 active lines, H total 936
  to 959, P30.03 bit 0 = 1 (overflow of the data enable's H counter), until the source went away. The boundary search found the
  right area all the time, so the decoder's picture was right and the measure alone was not. The image did not take that flag for an error then. Now:

| what is seen | what is done | from |
|---|---|---|
| a flag of P30.03 other than the half timeout (bit 6) | the measure stopped, set up and started again; the last size stays valid for four looks at the measure |  |
| the search finds another size than the measure | the same, and the search again |  |
| a result with another sync polarity (P30.04 bits 7:6) and the same size | the capture stopped and the active area searched again |  |
| four still pictures in a row with another CRC than the decoder's | the active area searched again, once; the next time after the two have been the same |  |
| one of them for the 4th, 8th, ... time in a row | the MAC set up before it |  |
| for the 16th, 32nd, ... time in a row | the PHY locked anew before that |  |

  The record 4A tells which of these steps were taken. The first one was enough both times the flag came on the board; the others have
  been needed in the emulator only.
- **P31.0C stays as it comes up (70)**: with 00, the value of the RL6492's steps, the flags P00.03 stay 0. No clock of
  page 40 has to change for it.
- P00.10 bit 1 stays 0: with 1 the same window gives another CRC.
- P71.A4 holds the flags of what the decoder saw and the start of its CRC. Who clears the flags writes the lower bits as read.

**The display side** (loader/first_display.c, its plan loader/first_dplan.c). There is no memory between the input and the panel, only a line buffer. So
a display frame has to last exactly as long as an input frame, and the panel's lines have to be read as fast as the input's active lines come. The
whole panel shows the whole picture; an input of more than 2048 x 1536 pixels or a line rate out of the panel's range is refused.

| quantity | rule | from |
|---|---|---|
| line rate | the input's x 1536 / active lines, 32 to 101.2 kHz | spec/video/disp_plan.tsv, for the lower end |
| clocks of a line (DH) | the panel's own clock (205.21 MHz) / line rate, in steps of 4, 2160 to 2348 | spec/video/disp_plan.tsv |
| lines of a frame (DV) | the nearest number for which the last line is DH - 150 clocks | spec/video/disp_plan.tsv |
| display clock | DV x DH - 150 clocks in the time of an input frame | |
| delay | from the input V sync to the display's: the line buffer has 2.5 lines when the first panel line is read, 3 when lines are made between them; when the display V sync would end after the capture begins, all display windows go some lines down instead | spec/chip/rl6492/seq/disp_sync_delay.tsv |
| display PLL | crystal x (M + 2) / 4 / 2^p x (1 - offset / 32768); p so that the PLL runs at 142 MHz or more (the factory firmware's edge is between 140.5 and 140.75 MHz); M + 2 = the clock x 2^p x 16 / 15 rounded, so that the offset has room both ways; loop register 7A, from M = 2F on 7B, 3D 7C, 4B 7D |  |

tests/host/test_first_dplan.c compares these numbers with the policy and the plan of the RL6492 images for twelve pictures, and the PLL with the
values. The registers are those of the colour look; the ones it does not have:

| phase | what | from |
|---|---|---|
| free running | PLL, timing, P00.28 = A3; the display CRC runs, the background is red, green and blue in turn, one a round | spec/chip/rl6492/seq/display_freerun.tsv |
| a round, three looks | P30.40 and P30.45 = 00, 01; two looks later 03 in both: the length of the active part of an input frame (P30.42-44) and of a display frame (P30.47-49), in crystal clocks | spec/chip/rl6492/seq/meas_region.tsv |
| correction | the display's length has to be the input's x (1535 DH + 2048) / display clocks of a frame x input clocks of a frame / ((active lines - 1) x H total + active pixels). The offset gets what is missing, free running until nothing is, later when it is off by more than one step | |
| frame sync | P00.43 bit 3 = 1; delay in P00.3E, 40 (lines), P00.3F, 41 (16 clocks each, one less) and P00.3D (clocks); P00.0C = 00; then P00.28 = 2B, the background still forced | spec/chip/rl6492/seq/disp_fsync.tsv |
| picture gone | P00.28 = 20, CRC and counters stopped, offset and PLL off | |

- **P00.44 and 45 with bit 7 = 0 show the clocks of the last line**: in frame sync it is what the input leaves of the display frame. One step of the
  offset (30.5 ppm) moves it by 122 clocks of 3.76 million, as reckoned. With bit 7 = 1 they show the lines of a frame less one.
- **On the board** in step with seven modes from 720 x 480 to 2048 x 1536, 27.0 to 209.25 MHz, at 50 and 60 Hz, the last line within 2 clocks.
- The link and the panel stay off: what the display side makes is known by its CRC and its flags only.

**The picture** (loader/first_scale.c). The captured picture goes through the line buffer and the scale-up onto that timing, no memory in between. The
registers are set while the background is still forced; after eight rounds right in a row, every colour twice, the picture takes its place. That the RTD2556T
does this as the RL6492 does was seen at 1280 x 720, and then with known pictures at 2048 x 1536, 1920 x 1080, 1280 x 720 and 720 x 480: every
display CRC that can be reckoned was right. Those are the unscaled pictures and plain colours; that the scaler's sums are right at an edge
inside a scaled picture is belief, they are only the same every time.

| phase | what | from |
|---|---|---|
| scale-up, with the timing | P00.32 bits 1:0 = 0; port P00.33, 34: 0 in every entry 00 to 1F, then factor 2^20 x input / panel in 03 to 05 (height) and 00 to 02 (width), start of the filter 128 x (input + panel) / panel, low byte, in 11 and 10; an axis that does not scale has 0FFFFF and FF, and its bit in P00.37 (5 width, 4 height); the coefficients of chip/rl6432/scaler_coef.c twice, P00.35 = 80 and C0, then 10; P00.32 bit 0 = 1, bit 1 only when the height scales | spec/chip/rl6492/seq/disp_scale.tsv |
| line buffer, with the timing | size of the captured picture in the port P00.30, 31 and in P05.B7, B8 (lines), BE, BF (pixels), CD, CE (lines shown); P05.BC, BD = 0; B9 = 82; CF = 05; D0 = 10, which makes them apply. Before all that P00.22 bits 1:0 = 3 and F2 = 80, F2 = 00 after the port | spec/chip/rl6492/seq/disp_bypass.tsv; F2 = 80 and the order |
| shown | P00.28 = 0B: the same frame sync, the background no longer forced | spec/chip/rl6492/seq/disp_bypass.tsv |
| a round | the first three bytes of the input CRC before and after; P00.02 bits 1:0 (overflow, underflow) and P00.03 bits 7:6 cleared before, read after; display CRC |  |

- The scale-down stays as it comes up, off: no picture here is larger than the panel.
- **P05.F2 comes up 01 on this die**, not 00 as on the RL6492. With bit 0 = 1 nothing of the picture reaches the display: an underflow in every frame at any
  delay, and a display CRC that does not change when the capture is switched off. With 00 the flags are gone and the CRC follows the picture.
- **Two things come up in any state, another one from start to start**, and either makes the picture black or frozen although the panel's link and
  every CRC of the input are right. The self-test of the line buffer can hold what it gives out at 0, without a flag; one pulse of P05.F2 bit 7 frees it. The
  entries 06 to 0F and 12 to 18 of the scale-up port, which no sequence here writes, can hold any value; then there is an overflow and an underflow in
  every frame and a picture that stays the same with the capture off. All entries 00 to 1F are cleared before the factors. A picture has to be compared over
  several starts: one start cannot tell a wrong register that comes up by chance.
- **The filter tables of the scale-down** (P00.26, 27) can come up wrong. One start of the full firmware, which did not write them, showed the plain colour 123456 wrong at
  2560 x 1600 and at 3840 x 2160, where the height is scaled down, and 000000, 010101, FFFFFF and the three full colours right. Both display CRCs follow from one table whose
  rows 1 and 10 sum to 1138 and 1531 instead of 1024; no single row gives either of them. In another start the same colour was right. How the two rows came to be is not known:
  in the starts read since then the table was the same each time, and not the reference's. With the tables written 123456 was right at both sizes, and at
  2560 x 1600 in ten starts of ten.
- The entry 40 of the scale-down port, bits 13:6 of the vertical start phase, came up 01 or 05. That moves the lines at an edge of a phase to the next row of the filter: with
  the vertical filter on by hand, 05 gave a menu screen another CRC and 01 the old one back.
- The full firmware writes both tables and the low bits of both start phases before the factors (ip/scaler/scaler.c): across Silma's own filter of the scale-up, down a
  straight line between two lines. The looks here never scale down and leave them.
- The field bits P00.32 bits 7:6 and P00.13 come up in any state too and are cleared. Bit 7 of P00.32 set without bit 6 gives a picture another display CRC; the other
  combinations, and P00.13 = 80, gave the same one.
- **The colour stages** (loader/first_stages.c) lie between the captured picture and the display CRC, and on this die their switches come up in any state too. One
  start with known pictures had a wrong green, steady and without a flag, 123456 shown as 12FF56: the second sharpness, P14.C0, had come up E0 (bit 7 = on) with a filter of chance in C1 to FF. In a good
  start that filter and E0 written by hand changed the display CRC of a still picture, 60 (bit 7 off) gave the old one back, E0 the wrong one again, and with
  three known pictures it gave exactly the CRCs of the wrong start.
  So the switch of every stage is written off with the scaler, before the picture is shown: P00.62, 67, 9C, entry 0C of the port P00.60, 61, P07.C7, CC, D0,
  E0, F0, P09.B0, D0, P14.A1, C0, P25.A0 = 00, P11.A1 = 02, P12.A0 = 70, P09.A1 = 20, P34.00 = 28 (the values after a reset). Their tables and
  filters stay as they come up. The port P00.98, 99 of the digital filter is not written: every entry read 00 in the start that was read.
- **Open**: three earlier starts in 135 gave a picture another display CRC than the other starts did, steady and without a flag. That it was the same switch is
  belief, page 14 was not read in them. What the first had in P00.13, P00.32, P05.B4, C9 and CA, set by hand in a good start, changed nothing. P05.E4, which
  spec/chip/rl6492/seq/disp_bypass.tsv sets to 0, is left as it comes up here (6A); written 0 by hand it changed nothing.
- At 1280 x 720 the flags stay away with a delay of 14.9 to 16.6 input lines, below it is an underflow, above an overflow; the plan takes 15.9.
- **The delay of a scaled-up picture in the full firmware** (Dt, chip/rl6432/chip_cfg.h CHIP_SYNC_DT_UP). At 1280 x 720 no flag from 1.04 input lines under Dt 3.00 to 0.81 over it; past
  either end an overflow that stays when the delay is put back, the same two places with the image that has the shorter delay. The upper end is what the line buffer holds, 65536 / 24 pixels and one line: fewer lines the wider the input.
  Reckoned with that, 1920 pixels a line leave some 0.1 line over Dt 3.00, and less where the display total is rounded down, because the display then falls behind the input over the frame:
  0.4 lines for 1920 x 1200 with 1223 lines in all (1565.44 display lines, 1565 taken). That mode had no picture at Dt 3.00, a fault of the line buffer at every try for 25 s.
  So a height scale-up takes Dt 2.65 on this chip (the RL6492 moves its Dt with the drift, spec/video/disp_plan.tsv sync_dt_drift). With it that mode has its picture, and the overflow begins 0.25 to 0.28 lines over it, that is
  under the old 3.00; at 1920 x 1440 (48.9 Hz) 0.43 to 0.45 and at 1920 x 1080 (60 Hz) 0.53 to 0.55 over it. Downwards 1920 x 1200 has 0.38 lines or more. The reckoning is good to
  0.15 line: it gave 2.98, 2.94 and 3.08 for the three upper ends, the board 2.91, 3.09 and 3.19. Its narrowest lower end is 2.28, at 720 x 480, not measured.
- **How it is judged.** A picture whose input CRC is the same before and after a round stands still, and the same input CRC has to give the same display CRC
  again. A picture of 2048 x 1536 goes through unchanged, so both CRCs have to be equal; when they are not, the round is not right and bit 4 of the
  record 52 stays set. With another size the image cannot tell. A plain colour stays that colour, so its display CRC is
  that of the colour look at every input size.

**INT0** (loader/first_rxirq.c): the external line that shares it is switched off (MCU FFB8 = 00: it is held low on this board),
P00.04 bit 7 lets the scaler's interrupts through. With a settled clock the detector's unstable interrupt is open (P71.E6 bit 1), without any count its
stable one (P71.EF bit 7), in between none. The handler masks and acknowledges, and the main loop looks at the next tick.

- **The decoder holds INT0 as well**: when the source stops, P71.CA[60] bit 7 comes up with every enable of that register 0, and INT0 stays asserted
  until a 1 is written to it (the same on the RL6492). It is behind an index, so the main loop clears it at every look, before
  INT0 opens again. Seen first as eight interrupts in a row without a source.
- Eight interrupts of neither the detector nor the decoder switch INT0 off for good; the looks every 64 ms go on in any case.

**The hot plug let go** (loader/first_rxdrop.c): P8.3 released for 500 ms, six times, each after 2 s of a picture. It tells how a source goes away and
comes back without anybody at the cable. The terminations stay on.
With a 74.25 MHz source the clock is settled about 0.1 s after the hot plug is back, the lock there 64 ms later, a picture after some 0.36 s; the lock
takes two tries each time. The rows up to 75, 100, 150, 200 and 250 MHz of the table have met a source, the two below them too, and the last one, from 250 MHz, in the full firmware.

- **Count**: TMDS clock / 26.984 kHz as on the RL6492, with divider and window as in step 5 or with neither of them.
- **Two traps**: with P7B.30 bit 3 = 0 no clock reaches the MAC, although the terminations wake the source. P71.A7 keeps no
  value while P71.AC bit 6 = 0. Both come up 0.
- **Writes**: spec/first/writes_input.tsv and, for the hot plug let go, writes_drop.tsv, on top of the tables of the core image.
- **Records**: 45 = power (a = 0: as found, 1: set up): P00 F0, F1, P6F 20-23, 26, P80.06, tries of the ready probe, P7A 28-2A; detail 2 = group A
  did not come up; 46 = receiver (a the same): P7A 17-1B, P71 A7, AD, B6, E1,
  E6, E7, P7B.30, P71 AC, EC, EF, F6, detail 1 = not on the RUN clock, nothing written; 47 = the clock, which goes on changing: bit 0 a clock now, bit 1
  ever; P71 EF, E6, B6; ms from the terminations to the first clock; count now, lowest, highest; looks without a clock after one with it; looks that
  found the unstable flag; looks (words high byte first); 48 = the lock, which goes on changing: bit 0 locked now, 1 ever, 2 a clock outside the band
  came, 3 locked and the three lanes carry a picture; tries; P71.A4 bits 7:3 since the look before; P71.CB; counts of the clock, red, blue and green
  lane (words, FFFF = none); P7A 28-2A; looks that lost the lock; 49 = the picture, which goes on changing: bit 0 a result at this look or shortly
  before, 1 ever, 2 the measure runs; P30.03; P30.04; results with another size than the one before; H total, V total, H active, V active, crystal
  clocks of a line, results (words); 4A = with it: H and V sync, one of their phases (words, crystal clocks and lines); P71.B4; P71.CC since the look
  before; looks with an error flag; times the MAC was set up; different pictures since the start; every error flag since the start; measures begun again
  since the capture found another size; set-ups of the MAC and locks of the PHY for a measure that stayed wrong stand in bytes 11 and 13, and byte 12 is
  the most looks with an error flag between two results; 4B = INT0: bit 0 open, 1 it told of the detector
  at least once, 2 given up; how often the clock left, how often it came, interrupts of neither detector nor decoder, sources INT0 did not tell of, FFB8,
  times the decoder's flag was cleared; 4C = the
  hot plug: 1 under way, 2 done; times let go; for each four words in ms, FFFF = never: from the release to the clock gone, from the hot plug shown again to
  a settled clock, to the lock, to the first result; 4D and 4E = the first eight different pictures, a row each: count of the clock, H total,
  V total, H active, V active, crystal clocks of a line (words). A picture counts after two equal results; 4F = the capture, which goes on changing: bit 0
  the window set and the CRC running, 1 the last still picture had the same CRC twice, 2 one of them had; P00.03 bits 2:0 since the look before; H start,
  V start, width and height found (words); the CRC behind the window, the decoder's CRC (6 bytes each, high byte first); still pictures with both the
  same (word, wraps); still pictures with a difference; pictures that moved; searches begun; searches that found another size than the measure; phases
  given up after a second without a V sync or a CRC of the decoder; 50 = the last eight different still pictures with both CRCs the same, oldest first, a
  row each: the first three bytes of the CRC (the others are 0 with 8 bits a colour), how often in a row, count of the clock (word); 51 = the display
  side, which goes on changing: bit 0 the timing runs, 1 in frame sync, 2 the last round was right, 3 one was, 4 the panel cannot show this picture;
  P00.03; M; p (4 bits) and offset (12 bits); DH and DV (words); delay in whole lines, and the clocks beyond them (word); lines the windows lie lower;
  length of the input's active part, of the display's, and what it has to be (3 bytes each); display CRC (3 bytes) and its colour (0 = the red background, then green and blue, 3 = the picture);
  rounds in frame sync with length and colour right (word, wraps); rounds with a wrong length, with a wrong CRC of a colour; corrections; set-ups; the shortest and
  the longest last line in frame sync (words, since the last set-up); rounds without a display V sync or a length; 52 = the picture on the display side, which
  goes on changing: bit 0 scaler and line buffer set, 1 shown, 2 the last round stood still with the display CRC of the one before and without a flag, 3 one did, 4 a
  still picture of the panel's size had another display CRC than input CRC;
  P00.02 and P00.03 bits 7:6 of the last round; input CRC and display CRC (3 bytes each); still rounds with the same display CRC (word, wraps); still
  rounds with another one for the same input CRC; rounds in which the input CRC changed; rounds with an overflow, with an underflow; times shown; 53 = the
  last six different still pictures there, oldest first, a row each: input CRC and display CRC (3 bytes each), how often in a row; 55 = the switches of
  the colour stages as they came up: P00.9C, P11.A1, P25.A0, P12.A0, P14 A1, C0, P07 C7, CC, D0, E0, P09 A1, B0, D0, P00 62, 67, P34.00, P07.F0, P00.61 at entry 0C.

## The show look

`make first BOARD=<board> SHOW=1` builds the input look with panel and link into `build/first-show-<board>/`: the picture of the HDMI input goes on to the
panel (loader/first_show.c). It answers whether the panel holds the link while the display timing follows the source, for minutes, at 50 and
60 Hz, and over a change of the mode. The backlight stays off without `LIGHT=1`. It does not go together with the colour look.

| step | what | time | from |
|---|---|---|---|
| 1 | the input look, all of it but the hot plug let go: the source stays | | |
| 2 | at the first look with the picture in place of the background (P00.28 = 0B): panel supply, EDID and one training, as in the panel look and the link look with the setting a = 2 alone; supply and transmitter then stay on. Once a start, whatever comes of it | under 4 s, the main loop waits |  |
| 3 | at a later look with the picture there: framing, M / N, MSA and transfer unit for the display timing that runs, then video at a V sync | some 50 ms | spec/chip/rl6492/seq/video_on.tsv, as in the colour look |
| 4 | once a second DPCD 200 to 207 and the symbol error counts 210 to 217, and the flags of the transmitter's FIFOs | |  |
| 5 | the source gone: the display timing of before goes on, running free, with black instead of the picture; the panel keeps its frames | |  |
| 6 | the next picture, also one of the same mode: idle pattern, wait, then the display side off and set up anew, and step 3 again | 45 ms | 40 ms of idle before the supply goes; the clock is treated the same |

- **Seen**: 1280 x 720 at 50 Hz held for 15 minutes in one start, 876 looks without a fault, 4690 rounds of the display timing right. At 60 Hz
  2048 x 1536 (209.25 MHz) held for ten minutes, 1920 x 1080, 1280 x 720 and 720 x 480 for five each, all in one start, with changes of the mode with the
  panel on: no lane lost and no symbol error, every display CRC of five patterns a mode the reckoned one or, for
  scaled bars and checkers, the one of earlier starts.
- **A display frame begun anew in the middle raises the transmitter's FIFO flags** (P9C.A4 = E0). Done by hand with the MCU halted, by an edge of the V sync at any
  place of the frame or by going from free running to frame sync, it was so ten times of ten; after a clear the flags stayed away. An edge of the V sync some
  lines from its place raised none. So the flags are the mark of a source that begins its frame anew, not of a link that goes wrong. The looks with E0
  after new patterns at 720 x 480, and the one with an overflow and an underflow, fit that: the generator starts its timing again with every new pattern. That
  those were the same is an inference.
- **One still picture whose input CRC is not the decoder's** (record 4F) comes in some starts with a menu screen as the source, in the first seconds, never in 270 s of
  watching later and never in 20 starts with a pattern generator. It is taken for the source's, which sets its transmitter up again at the
  hot plug; the picture itself was not seen.
- **The capture counts from the leading edge of the syncs.** A source that turned the polarity of its syncs some 5 s after it had begun a mode left the window 32 pixels,
  the width of the H sync, and one line beside the picture, with the same size, and the image showed it so. In two other changes with such a turn the measure
  stumbled and the area was searched again by chance. Now a turn of the polarity is a reason by itself (table under "The capture"): right on the board in eight
  reads with such turns. A search that meets the turn half way is known from the emulator only.
- **The stream follows the plan** (loader/first_dstream.c): Mvid = (M + 2) x (32768 - offset) x 7 / 528 / 2^p with Nvid 32768 and a link clock of 270 MHz; valid symbols
  of a transfer unit in eighths = Mvid x 3 / 512; H and V total and the V start of the plan. tests/host/test_first_dplan.c compares them with lib/disp_plan.c for
  twelve pictures. A correction of the offset in frame sync does not touch them: one step is 0.7 of an Mvid.
- **A link that goes wrong is counted, not mended**: it is not trained again before the next start.
- The core tests of the panel come last here, so a start of this build that died in step 2 leaves the panel off in the next one (bit 5 of the record).
- **Room**: code and copies go up to 0xA000 (tools/first_pack.py `END_SHOW`), so only for a chip without a boot marker. 86 sectors.
- **Writes**: the tables of the input look without writes_drop.tsv, those of the panel look and the link look, writes_stream.tsv, writes_show.tsv. No table lets the
  backlight on; `LIGHT=1` adds writes_light.tsv.
- **Records**: those of the input look but 4C, those of the panel look and the link look (a = 2) but the ones of the switching off, and 54 = the link, which goes on
  changing: bit 0 the panel was started, 1 supply on and link trained, 2 the frames are on it, 3 the last look found nothing wrong, 4 one did, 5 left
  off; detail of the last look as in the panel look; DPCD 202 to 205; Mvid, and Mvid as the transmitter counted it (words); symbols of a transfer unit in
  eighths; times the frames were put on; looks (word, wraps); looks with a lane or the alignment lost, not in sync, without an answer, with a FIFO flag; those
  flags; looks with symbol errors for each lane; the first and the last look with any of these (words, 0 = none). The first look after the frames came on
  clears the counts and is not judged.

### The show look with the backlight

`make first BOARD=<board> SHOW=1 LIGHT=1` (`build/first-show-light-<board>/`) is the show look for somebody to look at. The backlight comes on, as in the light
look, at the first look at the link that finds nothing wrong, two seconds after the frames came on, and goes off after ten minutes (`WHITE_SECONDS`).

- **Every new picture has a time of its own**, also one of the same mode: a source that starts again or changes its mode brings the light back (nobody has to
  restart the board to see it). A picture that only changes what it shows does not.
- **Off before the frames go** (step 6): P6.4 released, 20 ms, PWM off, 200 ms of frames, then the idle pattern (T9 >= 200 ms). The main loop waits for
  it. A source that is gone leaves the light on for the rest of its time, with the black frames of step 5.
- A look that finds something wrong does not switch the light off, but there is no light on a link that was never right.
- Do not halt or restart the board while the light is on: supply and light then go off together.
- **Records**: 54 has bit 6 = the light is on, and three bytes more: times it was switched on, looks since the last time, one a second (word). 44 as in the light
  look, one for the first time on and one for the first time off.

## Status

The status block D800 has the layout of spec/debug_slave.md. The place of the panel's block, D840, holds:

| offset | bytes | content |
|---|---|---|
| 00 | 2 | 46 31 |
| 02 | 1 | version, 2 (version 1 had nothing after offset 07) |
| 03 | 1 | the debug slave's channel: 1 = DDC0, 2 = DDC1, 3 = DDC2, 4 = DDC3 |
| 04 | 1 | 1 = a host talked to it there, it stays |
| 05 | 1 | channels whose DDC RAM did not take the EDID: bit = channel code; they stay on NACK |
| 06 | 2 | channel changes, high byte first |
| 08 | 1 | INT1 asserted without a host, bit = step: 0 as set up, 1 DDC class routed away, 2 event flag cleared, 3 line off, 4 line off with the buffer empty interrupt on, 5 line off with the clock activity interrupt of DDC1 on, 6 line on with the EDID flags cleared |
| 09 | 1 | INT0 the same way: bit 0 as set up, 1 event flag cleared, 2 line off |
| 0A | 1 | the way taken, table above |
| 0B | 1 | 1 = core image; the rest of the table is 0 without it |
| 0C | 1 | 1 = the tests of this start are over |
| 0D | 1 | the group under way (bit) |
| 0E | 1 | groups that an earlier start of this build died in |
| 10 | 2 | address of the log, high byte first |
| 12 | 2 | bytes in the log |
| 14 | 4 | code pages summed in the main loop |
| 18 | 2 | of them with another sum than at the start |
| 1A | 2 | bank and page of the first of them |

## Files and write order

`build/first-<board>/`: first-bank0.bin (64 KB), first-sectors.tsv, manifest.json, edid.hex, first.noi, first.map.
first-sectors.tsv lists the 16 sectors of bank 0 in the order they are to be written. The last one lets the image start:
the sector of the boot marker on a chip that has one (spec/image.md BM5), sector 0 with the reset vector on a chip without
(row boot_marker = none of spec/chip/rl6432/boot.tsv). Every other sector of the flash stays as it is.

The core image has a second file, first-banks.bin: the flash from 0x10000 to 0x7FFFF. Its first-sectors.tsv has the sectors
of the copies first (42, the input look 49, the show look 70), then the 16 of bank 0; manifest.json also names the sum of a copy (`code_sum`).

## Checks before the first write

- `make first BOARD=<board>`: link, write gate, packer.
- tests/host/test_first.py: the build for both boards, the gate and the packer with injected faults.
- emu2 `tools/m0check.py all build/first-<board>/first-bank0.bin --noi ... --edid ... --peek-allow
  spec/first/debug_peek_allow.tsv --contract tests/emu/m0_contract.json --no-handlers`, for an RL6432 with `--chip RL6432
  --knock 100` and once for each of `--hdmi-ddc DDC0` to `DDC3`, and with `--movx-ri zero` as well: the programming slave
  answers through every reset, the replies are right, the watchdog restarts the image, no write outside the never-write list.

- the same with `--int-hold pin`, `pin-gate`, `event` and `edid`: each cause that may hold the interrupt line.

The emulator's model of this chip is made from register tables, not from measurements. The first start showed that the die
starts from bank 0 without a marker, and that FF22 does not take the acknowledge of 0x35 off a channel,
which the emulator's checks do not model. Not known: the two registers after DDC3 control 2 (not readable
through the debug slave for that reason).
