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
| the include folder in place of a board | `loader/learn/` |
| what it may write | `spec/first/writes.tsv` and `spec/learn/writes.tsv`, gate `tools/gates/gate_first.py` |
| the computer's side: table, moves, search | `tools/learner.py` |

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
  be the supply of the panel (`spec/seq/panel_on.tsv` step 2).
- **A crash ends in the held state.** The table lies in RAM that no start clears, with a sum; a start that finds it valid
  and in use puts every pin back as without a picture, before anything else.
- **The panel is only read**: DPCD 000 to 00F and 200 to 20F, and its EDID. The one byte written on that bus is the EDID's
  own address pointer. The lanes stay off. The eFuse of the chip is read, never programmed.
- **No flash write**, as in every first image.

One state is not from a read: "let go". Every power cycle of the board has it, for the time until its firmware runs. The
learner keeps it for up to a second. A pin that switches a voltage which a cable can carry out of the board (the USB-C
supply switch of a board with such a port) must not be let go for that long; `search()` takes such pins as `leave`.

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
| 20 ASK | pin or FF | who is the panel, with this pin as read with a picture meanwhile | held |

A pin is its place in the table. The table has three bytes a pin: its function register minus 1000, its state without a
picture, its state with one; a state is the function (0 input, 1 push-pull, 2 open drain) plus 10 when it is held high.

Block D900 and answer DA00: `loader/learn_prot.h` names every byte.

## The panel

The display side comes up in the order of the panel service of the full images. At the start: power group A until its
registers keep a value, and its clock to the crystal, before the M2PLL is set up (`spec/seq/display_power.tsv` steps 29-30:
the learner always starts after another firmware, which may have left that clock on the M2PLL). At the first ASK: clocks from
the M2PLL, transmitter off, eDP pins, bias, AUX and the hot plug detector. It stays up. Then the pin moves, and the learner asks for DPCD 000 every few ms until the panel answers, for up to 700 ms.
`LB_RISE` and `LB_ANSWER` tell when hot plug and answer came. Only the answer counts: on the PCB800869 the hot plug line is
high without a powered panel too. `LE_SILENT` = no answer: the pin is not the panel's supply, or
no panel is there.

The panel's supply is only on for as long as an ASK lasts, under one second, and the backlight is never moved by it.

## The search

`tools/learner.py search()`:

1. The computer sees a monitor (the hot plug of its HDMI port): the pins that are the same in both reads are let go one at a
   time until it does not see it any more. That pin is the hot plug. If it sees none, the pins that differ are shown.
2. The panel is asked with no pin moved, then with each pin that differs. The one with which it answers is its supply.

A pin whose job is not found stays held as it was read.

## Next

Not built yet: training the link and plain colours with the panel's own data in place of a profile, the backlight, the HDMI
input, the buttons. `struct panel_profile` is RAM in this image for that.
