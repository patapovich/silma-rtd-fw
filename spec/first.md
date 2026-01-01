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
is served by then, so the source sees a display when there is one to read (gpio_hotplug_show() of the board's board_pins.h; on the
PCB800869 it does nothing). The code fetch keeps the read mode of the reset (FF6C is not written), which is enough at the
crystal clock. What it may write at all is the table spec/first/writes.tsv; tools/gates/gate_first.py compares every write
of the linked image with it, and `make first` stops before the packer when one is missing.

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
`build/first-core-<board>/`. Only a board that has nothing but a first image takes it (`FIRST_ONLY` in its board.mk); the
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

After them the main loop sums one code page every 4 ms, in all banks in turn, and counts the pages whose sum is another
one than at the start.

- **Banks**: the image is one bank (code and constants below 0x4000). The packer lays a copy of it into the banks 1 to 7;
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
- **Writes**: spec/first/writes_core.tsv, on top of writes.tsv. It writes no other pin than the first image.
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

Right at the start, before anything else, the image puts the backlight enable and the panel's supply to off: a restart may
find them on. The group "look" (bit 40, loader/first_look.c) runs once per start, after the group "again":

| step | what | time | from |
|---|---|---|---|
| 1 | backlight enable and supply off, the level before the pin's function | |  |
| 2 | ready probe of the display side (spec/chip/rl6432/power.md), clocks, AUX PHY, AUX and hot plug pins | |  |
| 3 | wait with the supply off | 600 ms | T6 >= 500 ms |
| 4 | supply on; time until the panel's hot plug rises | at most 250 ms | T2 <= 200 ms |
| 5 | settle | 10 ms | T1 <= 10 ms |
| 6 | DPCD 000-00F, asked again every 5 ms while nothing answers | until 250 ms after step 4 | T2 |
| 7 | DPCD 200-20F, then the EDID: its address pointer, 8 reads of 16 bytes (I2C over AUX) | |  |
| 8 | supply off; time until the hot plug falls | at most 600 ms | |

- The panel is not known when this image is made. The times are those of a data sheet for a 9.7 inch 2048x1536 panel
  (spec/panel/lp097qx1.md), and none is shorter than what the board's factory firmware keeps.
- The image has five requests, each with constant bytes, so the write gate sees all of them (spec/first/writes_look.tsv):
  no native write is possible. The only byte that goes to the panel is the EDID's address pointer, 00.
- **Records**, in the form of the core image: 31 = the display side (P00.F0, P01.DC, P80.06 as found, tries of the probe,
  P01.DC, P80.06 after, P9D 60, 61, 62, 64, 66, 67 as found, 61 and A0 after, hot plug), 32 = supply on (hot plug before
  and after, ms until it rose), 33 = DPCD (a = 0: 000, 1: 200), 34 = EDID part a, 35 = supply off (ms it was on, ms until
  the hot plug fell, its level, last reply, tries, P9D.AF). Detail: 0 good, 1 refused, 2 busy, 3 silent, 4 short.
- If the group dies, the next start switches the supply off first and does not run the group again.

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

The core image has a second file, first-banks.bin: the flash from 0x10000 to 0x7FFFF. Its first-sectors.tsv has 28 sectors
of the copies first, then the 16 of bank 0; manifest.json also names the sum of a copy (`code_sum`).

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
