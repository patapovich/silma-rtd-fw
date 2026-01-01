<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# The learner

A first image (`spec/first.md`) that finds out what the pins of a board do. It is built once per chip and knows no pin of
any board: a computer sends it over the HDMI cable how the factory firmware of this very device held each pin
(`tools/device_read.py`, `spec/flash/README.md`, one read with a picture and one without). The learner puts a pin only into one of those two
states, or lets it go as a reset does, one pin at a time, and tells what the device says to it.

`make first LEARN=1 BOARD=<board>`; the board only names the chip. So far the RTD2556VD (RL6492).

| part | file |
|---|---|
| numbers both sides use | `loader/learn_prot.h`, read by `tools/learner.py` too |
| requests, start | `loader/learn.c`, taken in INT1 by `kernel/int1_learn.h` |
| pins | `loader/learn_pins.c` |
| asking the panel | `loader/learn_panel.c`, `loader/first_aux.c`, the eDP drivers of the full images |
| link and plain colours | `loader/learn_link.c`, `lib/dp_link.c`, the eDP drivers of the full images |
| the include folder in place of a board | `loader/learn/` |
| what it may write | `spec/first/writes.tsv` and `spec/learn/writes.tsv`, gate `tools/gates/gate_first.py` |
| the computer's side: table, moves, search | `tools/learner.py` |
| the computer's side: what a person reads and is asked | `tools/learn_walk.py`, started by `./silma learn` |

## What it can not do to a board

- **No pin of its own.** At a start it touches no pin. After a start of the chip alone (a crash, the watchdog, the
  programming slave) the pins stay as the firmware before left them; after a power cycle they are inputs, as the reset
  leaves them. One function of the image writes a pin whose number is no constant, `pin_put()`; the write gate knows it by
  name and refuses every other such write.
- **Only states of this board.** A pin gets there only from the table, and the table is taken only when its sum is right,
  every state is an input, push-pull or open drain with a level, no pin is in it twice, and no pin is one the chip itself
  has the eDP port or another function on. The table reads back over the cable before a pin moves.
- **The level before the function**, so an output starts at its level. A pin of port 1 or 3 is changed in the port's latch
  by one instruction that leaves its neighbours.
- **Every move ends by itself**: 1 s at most (`LN_LET_MAX`, `LN_SHOW_MAX`). A pin that a request keeps goes back when no
  request came for 30 s (`LN_HEARD_MS`).
- **One rest for all**: between two times that a pin is as with a picture lie 600 ms (`LN_REST_MS`), because any of them may
  be the supply of the panel (`spec/chip/rl6492/seq/panel_on.tsv` step 2).
- **A crash ends in the held state.** The table lies in RAM that no start clears, with a sum; a start that finds it valid
  and in use puts every pin back as without a picture, before anything else.
- **The search only reads the panel**: DPCD 000 to 00F and 200 to 20F, and its EDID. The one byte written on that bus is the
  EDID's own address pointer, and the lanes stay off. Only LINK writes to the panel: the link configuration (DPCD 100 to
  107 and 10A) and the power state (600), with addresses that are constants of the image. The eFuse of the chip is read, never
  programmed.
- **The link ends before its supply.** The pin that LINK moved goes back only after the lanes are off, whatever ends it: DARK,
  FREE, a new start of the chip, or 30 s without a request.
- **No flash write**, as in every first image.

One state is not from a read: "let go". Every power cycle of the board has it, for the time until its firmware runs. The
learner keeps it for up to a second. A pin that switches a voltage which a cable can carry out of the board (the USB-C
supply switch of a board with such a port) must not be let go for that long; `search()` takes such pins as `leave`.

- **Lanes off before the pins.** A restart of the chip alone can find the transmitter of the firmware before still running
  (as it keeps the pins). HOLD switches it off first.

## A request

One write to the debug slave 0x35: `4C op arguments sum`, sum = the low byte of `op` and the arguments added. At most 15
bytes follow `4C`; the buffer of the slave takes 16. INT1 takes the request when its sum is right and the one before has
ended; else it counts as refused and nothing happens. The main loop does it. Then `LB_SEQ` of the block counts one up and `LB_ERR` tells how it went.
The reads of `spec/debug_slave.md` (peek and burst) go on meanwhile.

| op | arguments | what | state |
|---|---|---|---|
| 10 PUT | place, bytes | a part of the table | not held |
| 11 TAKE | n, sum high, sum low | check the table | not held |
| 12 HOLD | | every pin as read without a picture | table |
| 13 LET | pin, t | one pin let go for t x 10 ms, then back | held |
| 14 SHOW | pin, t | one pin as read with a picture for t x 10 ms, then back | held |
| 15 ON | pin | the same, kept | held |
| 16 OFF | pin | back | held |
| 17 FREE | | every pin back, then let go; the table is forgotten | held |
| 18 ALIVE | | nothing; the 30 s start again | |
| 20 ASK | pin or FF | who is the panel, with this pin as read with a picture meanwhile | held, no link |
| 21 DATA | place, bytes | a part of the panel's data | no link |
| 22 SETUP | n, sum high, sum low | check the panel's data | no link |
| 23 LINK | pin or FF | the link trained, with this pin as read with a picture until DARK; a black picture | held, data checked |
| 24 COLOUR | red, green, blue | the whole picture in one colour | link |
| 25 DARK | | picture and link off, then every kept pin back | held |
| 26 KEYS | lines | the pins of these lines (a bit each, 0 to 3) on the key converter, which runs from now on | |

A pin is its place in the table. The table has three bytes a pin: its function register minus 1000, its state without a
picture, its state with one; a state is the function (0 input, 1 push-pull, 2 open drain) plus 10 when it is held high.

Block D900 and answer DA00: `loader/learn_prot.h` names every byte.

## The panel

The display side comes up in the order of the panel service of the full images. At the start: power group A until its
registers keep a value, and its clock to the crystal, before the M2PLL is set up (`spec/chip/rl6492/seq/display_power.tsv` steps 29-30:
the learner always starts after another firmware, which may have left that clock on the M2PLL). At the first ASK: clocks from
the M2PLL, transmitter off, eDP pins, bias, AUX and the hot plug detector. It stays up. Then the pin moves, and the learner asks for DPCD 000 every few ms until the panel answers, for up to 700 ms.
`LB_RISE` and `LB_ANSWER` tell when hot plug and answer came. Only the answer counts: on the PCB800869 the hot plug line is
high without a powered panel too. `LE_SILENT` = no answer: the pin is not the panel's supply, or
no panel is there.

The panel's supply is only on for as long as an ASK lasts, under one second, and the backlight is never moved by it.

## Link and colours

The image has no panel of its own: `struct panel_profile`, without the head, limits and ids of an image, lies in RAM at DC00 and comes over the cable, with four bytes on how
the lanes are wired. `tools/learner.py panel_data()` makes it with the formulas of `tools/gen_panel.py`. What this device told goes
in:

- timing: the first detailed timing of the EDID; if there is none, what the factory firmware sent as stream data, taken as 60 Hz;
- link: rate, lanes, spread, drive, pre-emphasis and wiring as `tools/device_read.py` found them while a picture was shown.

All else is the rows of the first board and its panel (`spec/edp/panel_profile.tsv`, `hw/panels/lp097qx1.conf`). The drive is used as read: the chip's eFuse is in that value already. Only four
lanes at 1.62 or 2.7 Gb/s; `panel_values()` refuses any other link.

LINK goes the way of `spec/chip/rl6492/seq/panel_on.tsv` and `spec/chip/rl6492/seq/link_training.tsv`: display timing free running, clocks, supply, lanes,
training, stream. The input is not used; the picture is the background colour. After LINK and after each COLOUR the answer
holds DPCD 200 to 207, the symbol error counts 210 to 217, and the display CRC; the block holds the transmitter's FIFO flags and
pattern. `colour_faults()` judges them without a person: every lane in step, no symbol error, black has the CRC 0, and the CRC
of white is that of red, green and blue together (the CRC is linear). The backlight stays off unless a request moves its pin.

## The search

`tools/learner.py search()`:

1. The computer sees a monitor (the hot plug of its HDMI port): the pins that are the same in both reads are let go one at a
   time until it does not see it any more. That pin is the hot plug. If it sees none, the pins that differ are shown.
2. The panel is asked with no pin moved, then with each pin that differs. The one with which it answers is its supply.

A pin whose job is not found stays held as it was read.

What the PCB800869 told: both searches end without a pin there.

The panel answers with every pin held, 23 s after its supply pin went low, and its link trains then too. So the question in step 2
cannot tell that pin from the others. The pin is one of the four that differ between the reads; its job has to come from elsewhere.

The hot plug is only found on a board where letting its pin go takes the monitor away. It does not there:
the pin drives a transistor that pulls the line low, and without a level the transistor is off. The level that
switches it on is in no read of the factory firmware there, so the learner does not try it.

## The person

Some things no search can see. `by_eye()` puts each pin that moves with the picture and has no job yet for a second as with a
picture, as often as the person asks for it, up to five times. The person tells whether the screen gets light, or a lamp changes, its colour,
and whether it was lit in that second. The supply shows nothing. When the panel did not name it (above), the one pin that is left over is taken
for it: it is the supply, or a pin that must go with it, and either way it is on for the link and off afterwards. More than one left:
none is named; each goes into the file as `with picture`, and is switched with the picture.

A lamp may stand the same in the read with a picture and in the one without, by chance (it did in one of four). `table`
takes further reads with a picture: a pin that differs in any of them counts as one that moves.

## Buttons

The pins that the factory firmware had on the key converter (function 03) name the lines. KEYS puts these pins on it and starts it; the
values are read over the bus from FF09 to FF0C (`spec/chip/<chip>/boot.tsv` row `pins_buttons`). A line whose pin is an output in the table is
refused, `LE_PIN`: nothing is written. These pins are inputs, so KEYS drives nothing.

`buttons()` asks for one button after the other. One line has to leave its value at rest and hold still for a quarter of a second; its window
is that value and one step of the converter, 8, on each side. Refused: two buttons whose windows meet, a button on two lines, one that does not come back.

## Input

The HDMI input is not searched for. `tools/device_read.py` reads what the factory firmware set while it showed a picture: which receiver port
the picture came from (P31.00), and whether the colours or the two wires of each pair are swapped (P02.A7). A port code nobody has seen
stands as "not known".

## The two files

`tools/learn_files.py` writes the board file and the panel file from all of this, in the format of `hw/boards` and `hw/panels`. Each line says who told
its value: the factory firmware, the panel, the link of the learner, or the person. What nobody can tell stands as `not known`: the
connector, the voltages, the backlight's kind. The status is `new`.

- Crystal: the learner's main loop counts milliseconds; the computer compares them with its own clock for 5 s. Within 1 % of 14.318 MHz it is that one.
- Drive: the code read is turned back into the standard level with the eFuse value of the chip. Another code than the known level has no name.
- Pins that move with the picture get their use. Every other pin of the table gets a `hold` line with its state without a picture. A pin
  register without a package pin gets no line; the tool names it.
- A pin with a fixed job in the chip (`job` in `spec/chip/<chip>/pins.tsv`) gets no `hold` line: the firmware's part for that job owns it. A comment
  says how the factory firmware held it.
- DDC channel: the learner's debug slave goes round the channels and stays where a host talks to it, so the channel in its status block is the one
  behind the cable (`spec/first.md` "Status").
- Flash write protect: the pin the writer had to raise before the flash took the learner. It is given to the tool, not guessed.
- Panel timing and limits: only what the EDID names. The waits of the power sequence are those of the first panel; no device tells them.
  The file has no line `variable refresh blank`: nobody has watched the panel with such a source, and without the line each frame keeps
  the limit of all others.

`tests/host/test_learn_files.py` holds the files of the PCB800869 against the tables of that board made by hand: every output has the same pin, kind and
level. One difference is meant: the hot plug pin stays a `hold` line, held as the computer sees a monitor.

## The walk

`tools/learn_walk.py` leads a person through all of it, in this order:

1. Reads of the device with its own firmware: three with a picture, one without. A device without a picture, a chip without a learner
   and a board that has a page already end it here; so does any word but `write`. Until then nothing was written.
2. A copy of the flash, then the learner.
3. The table and HOLD at once, the crystal, the search.
4. The eyes: which pin lights the screen, which are lamps. Then red, green, blue and white with the light on.
5. The buttons: the person says which set of `spec/keys/keysets.tsv` the board has and presses each.
6. The text on the board, the model of the panel, the two files. A file that exists is never written over.

**The looks have a white picture.** Without one a light behind a dark panel is easy to miss. So the link comes first: with the supply that the panel
named, or with no pin when the panel answers anyway. When nobody sees the light then, each pin without a job is tried as the supply, with each other
one as the light. This sends a picture only to a panel that has answered. A light nobody saw ends the walk without files.

**While the person thinks** the learner gets a request every 1.5 s, else its 30 s would end the picture.

**The folder** keeps the reads, `device.json` (what is written) and `moves.log`, a line for each move before it is made. The same command with the same
folder goes on from there, also after a write that broke off. Every end puts link, light and supply off and says what is in the device.

The walk has no cable of its own. `class Hands` names what the program around it must do: read, copy the flash, write, switch the picture off.
`./silma learn` is that program (`tools/silmalib/device.py`): it makes the learner once the first read has shown a board nobody knows, and puts the two
files into `hw/` at the end, beside the others and never over one. Run by itself, `tools/learn_walk.py FOLDER --bus N` goes on with a learner that is in the device already.

`tests/host/test_learn_walk.py` runs it on a made-up board with the recorded pins of the PCB800869. The person in it sees only what those pins would show.

## Next

The walk ran on the PCB800869 with answers from a program.
Not shown yet: a person at a board, so neither the light, the lamps nor a pressed button were seen.
