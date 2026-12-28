# Silma hardware spec

Facts about the RL6492 (RTD2556VD) and the PCB800869 board, written in our own words. Code is written
from these files only.

## M0 (boot, debug slave, LEDs, watchdog, recovery path)

| file | content |
|---|---|
| `chip/rl6492/regs.tsv` | the register model: every register field M0 and M1a write, read or must avoid and the fields the M1b draft needs (column `use`), one row per field with access, reset and meaning; schema, access table and generator in `chip/README.md` (it replaced `regs/` in refactor step S1) |
| `chip/rl6492/seq/` | ordered init sequences with values, waits and reasons (`boot_order.md` first; form: `chip/seq.md`) |
| `chip/rl6492/irq.tsv` | every interrupt source: vector, enables, flag, clear path, priority, M0 state |
| `chip/<chip>/never_write.tsv`, `board/<board>_never_write.tsv` | registers and values that would break the ISP recovery path (rule R1), the safe state, the panel or the receiver: the rules of the chip and those of the board's pins |
| `chip/<chip>/debug/debug_peek_allow.tsv` | addresses the debug slave may read (peek, burst; release and DEBUG): an allowlist, generated into the handler's table |
| `release_state_trail.tsv` | the read-only state and fault trail of release images (records, breadcrumbs, status blocks): ranges a host reads with peek and burst; gate `dbgallow` keeps them readable (user decision 2026-12-11) |
| `chip/<chip>/debug/debug_poke_allow.tsv` | addresses and values the DEBUG poke (`3B`) may write: an allowlist, generated into the handler's table |
| `image.md` | flash image layout: what the boot ROM needs (boot marker rules BM1-BM6), the sectors Silma writes and never writes |
| `watchdog.md` | watchdog facts, the factory firmware's use, the M0 design numbers |
| `debug_slave.md` | debug slave 0x35 protocol v1, status block, boot and crash records |
| `debug_slave_park.md` | what keeps the IIC slave on or off the HDMI DDC; the park and connect sequences (rule R4) and bench test |
| `board/pcb800869.md` | board parts, pins, LED states, backlight enable circuit, HPD, DDC bus |
| `board/variants.md` | parts that differ between copies of one board: what the firmware can tell, where the fact goes |
| `edid_m0.md`, `edid_m0.hex` | Silma's EDID for the HDMI input, byte by byte (the .hex is generated, `make edid`) |
| `open_facts.md` | what is not known yet and the test that settles it |
| `QUESTIONS.md` | questions found while implementing, with the choice the code makes until the spec answers |

## Panel, video and power

| folder or file | content |
|---|---|
| `edp/` | the panel side (milestone M1a): display power group, eDP transmitter, AUX, link training, panel power, safety rules; `edp/README.md` first |
| `video/` | the input side (milestone M1b): HDMI receiver bands and limits, display plan and timing, scaler coefficients, history-record layouts |
| `power/` | power saving (milestone M2) |
| `dp/` | the USB-C DisplayPort input (milestone M4, draft): register blocks, DPCD capability table, link-training matrix; `dp/README.md` first |
| `vga/` | the analog (VGA) input, draft without code: pins, power and clocks, order from no signal to a picture, limits, mode table rules, interface; `vga/README.md` |
| `lvds/` | the LVDS output, draft with a driver no image links: pads, bit tables, clock, order, what a board has to say; `lvds/README.md` |
| `osd/` | the OSD block (milestone M3): ports, SRAM map, row / character / window formats, global controls, write sets, page hash, the 12 x 18 font source; `osd/README.md` first |
| `backlight.md` | backlight dimming: board limits, requirements (BLD.*), open facts |
| `update/` | firmware update from a PC: loader, flash layout, package, boot record log, protocol (`format.tsv`, `protocol.tsv`); `update/README.md` first |
| `panel/` | one profile per panel model |
| `first.md`, `first/` | the first image for a new board: what it does, its core test build, its peek ranges, every register it may write |

## Conventions

- Addresses: SFRs as direct addresses (0x80-0xFF); MCU registers and RAM as XDATA addresses; scaler registers as
  XDATA page << 8 | register (P10_12 = 0x1012).
- All values are bytes in hexadecimal. A multi-byte value is listed byte by byte, most significant byte at the
  lowest address.
- Register names are the register database names where it has the register, otherwise our own.
- "the factory firmware trace" is the factory firmware boot trace. Its register model starts at zero, so a read-modify-write value
  in the factory firmware trace can differ from the chip value; the spec always gives the chip value.
