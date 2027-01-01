# Infrared remote control

The chip has a hardware decoder for infrared remotes (register page 23, `spec/chip/rl6492/regs.tsv` rows `IR_*`). Its
input is package pin 22. PCB800869 has no infrared receiver, so the decoder is in DEBUG images only
(not LAB, not DP: no room), it is off after every start, and only the debug command `C5 46 00 01` switches it on. An
open pin may read noise; a noise code must never move the menu of a board without a receiver. On the bench board the
open pin was quiet: no decoder flag and no code in about 60000 key samples over 11 minutes, 30 s of them with the source
off. One board on one day does not settle it for the next one, so the default stays off.

What is proven and what is not: the register names, bits and units are from the register databases of the sister chips,
the values from the trace of the factory firmware, and the reset values from the bench. The
way from a fed code to the menu and to the key wake is proven on the bench. No signal has ever been
decoded on this board: the byte order of a code and the behaviour of the flags are a belief until a receiver is fitted.

## Protocol: NEC

One code = a leading burst of 9 ms, a space of 4.5 ms, 32 bits and a last burst; a bit = a burst of 560 us and a space of
560 us (0) or 1690 us (1); the bytes are address, inverse address, command, inverse command, each with its lowest bit
first. A held key sends a repeat code (burst 9 ms, space 2.25 ms, burst) every 108 ms, without the command.

| fact | value |
|---|---|
| the factory firmware decodes NEC | windows of the page 23 writes fit the NEC times and nothing else |
| sample period | (0x011D + 1) / 14.318 MHz = 19.97 us; the same divider before and after the MCU clock switch, so the decoder runs on the crystal |
| `IR_DATA1` = command, `IR_DATA0` = its inverse | the factory firmware compares the two bytes as an inverse pair and its key table holds small numbers in `IR_DATA1` |
| `IR_DATA3` = address, `IR_DATA2` = its inverse | by symmetry; the factory firmware does not check them; the public driver of the same block takes the address from the lowest byte of its word, which fits |
| the reference build decodes RC6 | `IR_VARIANT` rc6_en = 1, windows of RC6 |

The extended NEC form (16-bit address, no inverse) is counted as a foreign remote.

What a published driver of the same block adds (`PUB:bpi-w2/rtk_irda.c@6e6aefc3`; same registers, other chip, none of it tried here):

- `IR_SAMPLE_*` hold the crystal clocks of a sample minus 1, 20 us there too. The time in which the block still looks for the
  next part of a code is 50 ms there (2500 samples; the factory firmware here: 2560).
- The six window registers that the maker sets are lower limits, 70 to 80 % of the nominal time; it leaves the upper limits open.
- Raw store: a read gives one-bit samples, the oldest in the highest bit.
- Its repeat window is 250 ms, the time chosen below.

## Windows

`nec.tsv` gives each pulse its nominal time and the tolerance, `decoder.tsv` the sample period; `tools/gen_ir.py` (`make
ir`) turns them into the register values of `ip/ir/ir_nec.h`: shortest = rounded up, longest = rounded down, in sample
periods or 4 of them. The factory windows of a bit burst and a 0 space are 480 to 600 us. 340 to 780 us, because
a receiver module may make a burst up to 160 us longer or shorter and the space changes the other way,
and the clock of a cheap remote is a few percent off (tests/host/test_gen_ir.py: 5 % and 160 us together). The windows
of the two spaces and of the two leader spaces never overlap (checked by the generator).

## No interrupt

The key sample (every 10 ms, `spec/keys/timing.tsv` debounce_period) polls `IR_STATUS` data_valid. A code takes at least
67 ms, a repeat code comes every 108 ms and the decoder stores two codes, so no code is lost, and the interrupt handlers
stay as they are.

The factory firmware drops a code when too_long is set. The poll reads the flags up to 10 ms after the code, when the
silence after it may have set too_long already, so the flag alone drops nothing here: the two inverse pairs
decide. After a code whose pairs do not fit, the decoder is reset like in the factory firmware.

## Steps

| step | what |
|---|---|
| start 1 | unit off, windows, filter, times, format (32 bits, length coded, with leading burst), variants off |
| start 2 | sample period, all flags cleared |
| start 3 | pin 22 function 0x05 (rule PIN.IR) |
| start 4 | unit on, last (register database) |
| stop | unit off; pin 22 keeps 0x05, an input like its reset function |
| code | read `IR_DATA0` to `IR_DATA3`, then `IR_DATA_EXT0` to `IR_DATA_EXT3` as the factory firmware does (which read frees the store is not known), then clear every flag |

The clock gate `IR_CLK_GATE` stays at its reset value: neither firmware writes it.

## Keys

A command becomes the same key event as the rocker (`spec/keys/README.md` "Logical events"), through the same place in
svc/svc_keys.c. So the menu, the quick card and the wake from power saving need no code of their own.

- Every command code gives its event once, at once.
- A repeat code belongs to the last command when it comes within 250 ms of it or of the last repeat code (one lost
  repeat code). Only keys with repeat = yes step on, from the fifth repeat code (540 ms, the rocker's repeat_delay is
  500 ms), then at every repeat code (108 ms; the rocker: 125 ms).
- A bad code or a foreign one ends the hold.
- While the backlight is off a code gives no event; a command of the board's remote tells the receiver service, like a
  rocker press does (`spec/power/power.md` KW1), and its repeat codes give nothing after the light either.

## Remotes

`remotes.tsv` = address, command, event, and the one remote that the images know (its line `#@ remote`); it becomes `build/board/<board>/ir_cfg.[ch]` of
every board whose file says `infrared = fitted` or `not fitted` (a place for a receiver).
Both tables of the common 17-key kit remote are there: `kit17` with the arrows below the digits, and
`kit17_top` with the arrows above them. They share the address, and the arrow codes of one are digits of the other, so a
board takes one of them. Another remote needs only rows here.

## Debug command C5 46 o v

| o | operation |
|---|---|
| 0 `IR_POWER` | v = 0 decoder off, 1 on; another v does nothing |
| 1 `IR_CODE` | feed a good code of the board's remote with command v |
| 2 `IR_REPEAT` | feed a repeat code (v not used) |
| 3 `IR_BAD` | feed command v with a wrong inverse |
| 4 `IR_FOREIGN` | feed command v of another address |

A fed code takes the place of the decoder's at the next key sample and runs the whole path after it, also with the decoder
off.

Results: `ir_svc` (svc/svc_ir.h) and `ir_keys` (lib/ir_key.h), read by symbol. Safe mode refuses the command. The
set-up and the flags of the decoder may be peeked in these images (`debug_peek_allow_ir.tsv`), its code and sample ports
not: a read there may free the store.
