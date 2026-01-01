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
known it writes no pin. The code fetch keeps the read mode of the reset (FF6C is not written), which is enough at the
crystal clock. What it may write at all is the table spec/first/writes.tsv; tools/gates/gate_first.py compares every write
of the linked image with it, and `make first` stops before the packer when one is missing.

The modules are the ones of the other images, compiled with `SILMA_FIRST`; only loader/first_main.c and
loader/first_ddc.c are its own. So a board that starts the first image has proven the start-up code, the tick, the
watchdog and the debug slave of the full image.

## The DDC channel is not known

An RL6432 has DDC0 to DDC3, and which of them the HDMI connector uses is a fact of the board. An image on the wrong
channel is mute. The first image therefore

- serves the EDID on all four channels,
- moves the one debug slave round them, 5 ms on each: a round takes 20 ms,
- stays on a channel for 30 s after the last interrupt a host caused there.

A host that wants to talk repeats a read command until it is acknowledged, at most 100 ms, with a pause that is not a whole
part of the round (1.3 ms in the emulator's check). After the first answer the slave stays where it is. The channel is then
read from the block below.

The channel select code 0 is not part of the round: with it the slave stays on the channel before
(spec/debug_slave_park.md, P10), and the firmware would hold the clock line of another one.

On the RL6492 the slave stays on DDC1, as in every image.

## Status

The status block D800 has the layout of spec/debug_slave.md. The place of the panel's block, D840, holds:

| offset | bytes | content |
|---|---|---|
| 00 | 2 | 46 31 |
| 02 | 1 | version, 1 |
| 03 | 1 | the debug slave's channel: 1 = DDC0, 2 = DDC1, 3 = DDC2, 4 = DDC3 |
| 04 | 1 | 1 = a host talked to it there, it stays |
| 05 | 1 | channels whose DDC RAM did not take the EDID: bit = channel code; they stay on NACK |
| 06 | 2 | channel changes, high byte first |

## Files and write order

`build/first-<board>/`: first-bank0.bin (64 KB), first-sectors.tsv, manifest.json, edid.hex, first.noi, first.map.
first-sectors.tsv lists the 16 sectors of bank 0 in the order they are to be written. The last one lets the image start:
the sector of the boot marker on a chip that has one (spec/image.md BM5), sector 0 with the reset vector on a chip without
(row boot_marker = none of spec/chip/rl6432/boot.tsv). Every other sector of the flash stays as it is.

## Checks before the first write

- `make first BOARD=<board>`: link, write gate, packer.
- tests/host/test_first.py: the build for both boards, the gate and the packer with injected faults.
- emu2 `tools/m0check.py all build/first-<board>/first-bank0.bin --noi ... --edid ... --peek-allow
  spec/first/debug_peek_allow.tsv --contract tests/emu/m0_contract.json --no-handlers`, for an RL6432 with `--chip RL6432
  --knock 100` and once for each of `--hdmi-ddc DDC0` to `DDC3`, and with `--movx-ri zero` as well: the programming slave
  answers through every reset, the replies are right, the watchdog restarts the image, no write outside the never-write list.

The emulator's model of this chip is made from register tables, not from measurements. Not known before the first
start: whether the die starts from bank 0 without a marker, whether FF22 parks as on the RL6492, and the two registers
after DDC3 control 2 (not readable through the debug slave for that reason).
