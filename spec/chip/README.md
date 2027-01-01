# Register model (per chip)

One table per chip, one row per register field: `spec/chip/<chip>/regs.tsv`. It is the only source of register
facts for code: `tools/gen_regs.py` generates `chip/<chip>/fields.h` (XDATA registers) and `chip/<chip>/sfr.h` (the
8051 core SFRs) from it, and the build's `fields.json` for the gates. The generated headers are committed (readable
without running a tool; a spec change shows its effect in the diff) and gate `gen` fails when they differ from a
fresh generation (`make regs` regenerates them).

The same table as pages to read, one per hardware block, is the register book `docs/regbook/rl6492/README.md`
(`tools/gen_regbook.py`, written by `make regs` too; gate `docs` fails when it is stale).

Chips: `rl6492/` (RTD2556VD, the PCB800869) and `rl6432/` (RTD2556T, trial images only, next section). The
`rl6492` table holds the fields the code uses and the fields the M1b draft needs.

## The other tables of a chip

| file | content |
|---|---|
| `<chip>/seq/` | the init sequences and the manifest of their step tables (`seq.md`) |
| `<chip>/never_write.tsv` | registers and values no image writes: the ISP recovery path (`R1.*`), the panel side (`M1A.*`), the receiver (`M1B.*`). The rules of pins are a board's, `spec/board/<board>_never_write.tsv` |
| `rl6492/field_values.tsv`, `rl6492/field_inputs.tsv` | what each field value of a step table means and why it is right, and the quantities the computed ones come from (`seq.md`, "What a value means") |
| `rl6492/audio.tsv` | times of the audio output (`tools/gen_audio_cfg.py`) |
| `<chip>/debug/` | what the debug slave may read, and what a DEBUG image may poke; lists for the panel, LAB, DP and infrared images in folders below it |
| `rl6492/irq.tsv` | every interrupt source: vector, enables, flag, clear path, priority, M0 state |
| `rl6492/band_*.tsv` | the receiver PHY's values per clock band (`tools/gen_rxphy.py`) |

## Second chip (compile check)

`rl6432/` is no supported chip yet: a board with it gets the first image and the trial image only (docs/porting-guide.md,
section 5). Its table serves two things.

- **The layer rule has a compiler behind it.** Gate `chipcompile` (`tools/gates/gate_chipcompile.sh`, alone: `make
  compile-rl6432`) compiles every `svc/` and `lib/` module of a build against `chip/rl6432/`. A register
  this table does not have stops the build. When a new inline verb fails the gate, either the
  verb moves into a block's C file or the register gets its row here.
- **It is the start of a port.** `rl6432/regs.tsv` holds, at that chip's addresses, the registers of the first level: core,
  watchdog, clocks, DDC channels with channel 3, debug slave, flash port, power groups, port pins, key ADC, and the eDP
  transmitter with its AUX channel. For the full firmware it also has the scaler, the OSD, the colour stages, the HDMI
  receiver, the picture measure and the transmitter clock, each register under the name the shared code uses. Not in it:
  audio, HDCP, the display PLL under its shared names, and the eFuse (page 24, left out on purpose: no
  code for this chip can name it). `rl6432/boot.tsv` has the memory map, `rl6432/power.md` the power groups and their order,
  and `rl6432/debug/` what the debug slave of the full firmware may read and, in a DEBUG image, poke (the first images have the
  shorter lists of `spec/first/`).

What a row of `rl6432/regs.tsv` says and does not say:

- The layout and the reset values come from the register databases (`own-die-db`, or `same-name-same-address` on pages 9C and
  9D, which the database of the die lacks). A field name shared with the RL6492 table is there only where the bits agree.
- Named values are those Silma uses on the RL6492, unless the row's evidence names a bench run of this die.
- The HDMI receiver rows are those of page 71, the receiver of digital port D2, and of page 72, that of port D3, which has the
  same layout; their PHYs are on pages 7A and 7B and on page 7C. A name of port D3 is that of port D2 with `PORT3` behind the
  prefix, and the column `notes` has the row of port D2. A row that says "not tried on this die" is layout only. Where the two chips differ the row says so (gate byte `CLK_DCLK_GATE1` at 0x01DB, no read select at the OSD
  port, one input gamma table, an 8-bit lane count).
- A port pin has no role name, only its port number: the role is a fact of a board. The four exceptions (`SYS_PIN_PANEL_VCC`,
  `SYS_PIN_BL_EN`, `SYS_PIN58_FN`, `SYS_PIN83_FN`) are names that shared headers ask for.

`chip/rl6432/chip_cfg.h` gives the chip's own numbers, each with its source or marked as a belief; nothing in it is borrowed.

## Pins: `pins.tsv` and the rows `pins_*` of `boot.tsv`

`<chip>/pins.tsv` has one row per pin function register (page 10), in the order of the addresses. It holds what is the same on every
board with the chip; what a board uses a pin for is in `hw/boards/<board>.conf`. `tools/gen_board.py` reads both.

| column | content |
|---|---|
| `fn_reg` | address of the pin function register |
| `level_reg` | register of the pin's level (`0xFE04`), a port bit of the SFR space (`SFR 0xB0.7`), `-` = none or not looked up |
| `pin` | the pin by its package number or its port name, as a board file writes it |
| `reset` | function register after a chip reset; `-` = not read |
| `job` | the job that is fixed in the chip (`edp_aux_p`, `hdmi_ddc_scl`); `-` = free for a board |
| `kind` | of a pin with a fixed job: `alt` = the firmware sets the function `fn`, `keep` = in use at its reset function, no image writes the register; `reg` = no pin, a register of another job in the same page |
| `fn` | code of the function register for `alt`; the chip's register table has to name it |

A free pin that a board uses as an output needs its level register here and both the function and the level in `regs.tsv`; the
generator stops with the name of the pin when one is missing.

| row of `boot.tsv` | what it says |
|---|---|
| `pins_first` | the one use whose level the first instruction after a reset sets, or `none` |
| `pins_restart` | uses made safe in the reset entry, before any C code: a restart by the programmer keeps the pins of the running image |
| `pins_start` | uses the safe set-up writes, or `all` |
| `pins_order` | `levels first` (every level, then every function in the order of the registers) or `pin by pin` |
| `pins_read` | what a read of a level register gives: `pins` or `latches` |

## Columns of `regs.tsv`

| column | content |
|---|---|
| `key` | unique row id: `SFR.<reg>.<field>`, `MCU.<addr>.<field>`, `P<page>.<reg>.<field>`; an index-port entry `P<page>.<port>[<index>].<field>`; a row without a field part describes the whole register (its reset and use; no field macros). Generated C names: the key in capitals, `.` -> `_`, `[nn]` -> `_Inn` (`P9D.63.psm` -> `P9D_63_PSM`); with a functional name: the name and the last part of the key (`P38.D5.ctl` -> `EDPTX_CMU_CTRL_CTL`) |
| `page` | `SFR`, `MCU` (XDATA FD00-FFFF), `XDATA` (RAM windows) or the scaler page (hex) |
| `addr` | SFR direct address, or XDATA address (scaler register = page << 8 \| register); for an index-port entry the data-port address |
| `port` | index of an index-port entry (empty for a directly addressed register) |
| `name` | functional name of the register (section "Functional names"; on any row of the register, the same on all of them; empty = none yet): `tools/gen_regs.py` generates every register and field macro under it (`EDPTX_CMU_CTRL_CTL_MASK`) and none under the address; gate `gen` checks the prefix, the form (no page, address or die), one name per register and one register per name |
| `field` | field name (empty: the whole-register row) |
| `bits` | field bits in one byte: `hi:lo`, a single bit, or a comma list of parts with one access (`7:5,3`) |
| `access` | `RW`, `RO`, `WO` (strobe or write-only), `W1C` (write 1 to clear), `RW4` (double-buffered: takes effect at its apply strobe), `RSV` (reserved), `-` (whole-register row). Spellings of the old tables: see the access table below |
| `reset` | field value after reset; `x` = undefined; `-` = not known and not relied on |
| `values` | named values `NAME=v;...` (field value, not shifted): generated as `<FIELD>_<NAME>` (shifted) |
| `write_value` | for an RO, RSV, W1C or WO field: the value a write of another field of the byte puts here; empty = 0 (no effect) |
| `apply` | RW4 only: the key of the apply strobe, or `unknown` |
| `side_effect` | `w0c` (a flag cleared by writing 0), `self-clearing`, `fifo`, `clear-on-read`, `indexed-data` |
| `meaning` | what the field does, in our own words (never a factory sentence) |
| `rules` | never-write rule keys that cover the register (`<chip>/never_write.tsv`, `spec/board/<board>_never_write.tsv`) |
| `decl` | core SFR rows: what `sfr.h` declares for the compiler, `sfr:NAME` and `sbit:NAME`, separated by `;` (empty: field macros only) |
| `use` | `m0`, `m1a`, `m1b` (comma list): which milestone's code uses the row; `vga`: the analog input's driver (`../vga/README.md`); `compile` in the table of a compile-check chip. Gate dbgallow: a scaler page without an `m0` row is behind a power-group gate (PK-GATE) |
| `use_note` | how the milestone uses the field (value, when, rule) |
| `notes` | layout agreement, open points, where a row came from |

Rows of the M0/M1a tables (`spec/regs/*.tsv` until S1) keep every fact and tag; their usage column is `use_note`.
Rows with `use` = `m1b` only come from the M1b register draft (prio `M1b`, `M1b-gen`, `M1b-safe`; registers that M1b
leaves untouched wait for the full map); where the draft describes a field the M0/M1a tables already have, the
draft's use and notes were merged into that row.

## Functional names (fixed prefix list)

Code names register fields by function, not by address (`docs/DECISIONS.md`, 2026-12-07); the functional name of a
row goes into the `name` column of `regs.tsv`. A register with a name has no macros under its address; a register
without one keeps the address name (`P9D_63_PSM_MASK`) and no code may use it (finding ADDRNAME of the gates): give it a
name first, or, while its function is not known, leave it alone.
Every functional name starts with one prefix of this fixed list, one per hardware block of the
chip's register map:

| prefix | block |
|---|---|
| `MCU_` | 8051 core peripherals, flash and XDATA control |
| `WDT_` | watchdog |
| `SYS_` | system control: reset, pin functions, chip-wide switches |
| `CLK_` | clock generation and dividers |
| `PWR_` | power domains and isolation |
| `DDC_` | DDC / I2C slaves (EDID, debug, programming) |
| `MEAS_` | input timing measurement |
| `SCALER_` | capture, scaling and frame-rate path |
| `DTG_` | display timing generator and display PLL |
| `COLOR_` | colour processing |
| `OSD_` | on-screen display |
| `MEM_` | external and frame memory control |
| `HDMIRX_` | HDMI receiver (MAC, detector, packets) |
| `RXPHY_` | receiver PHY shared by the inputs |
| `DPRX_` | DisplayPort receiver |
| `EDPTX_` | DisplayPort / eDP transmitter |
| `LVDS_` | LVDS transmitter |
| `HDMITX_` | HDMI transmitter |
| `HDCP_` | content protection |
| `AUDIO_` | audio path |
| `VGA_` | analog input |
| `TYPEC_` | USB-C and power delivery |
| `TEST_` | test and debug logic |
| `CEC_` | HDMI CEC |
| `CBUS_` | MHL control bus |
| `IR_` | infrared remote decoder |

Rules: sub-part words follow the prefix (`EDPTX_CMU_CTRL`, `EDPTX_AUX_...`, `DTG_DPLL_...`, `HDMIRX_DET_...`,
`SYS_PIN_...`). A name holds no die, page or address. The default prefix is the row's block; another prefix needs
a one-line reason in the change's report. A row whose block is not known gets no functional name until its function
is known. A new prefix is added only for a register family that fits none of the list, and then here first. Which
file may write a register is the ownership data of spec, not the prefix. A functional name is our own word: never
the name a register database gives and never a factory name.

## Access table (old spelling -> access)

| old spelling | rows | access | reason |
|---|---|---|---|
| `RW` | most | `RW` | |
| `R` | read-only fields | `RO` (`RSV` where the field is reserved) | |
| `W` | strobes, FIFO write ports | `WO` | written, reads back 0 or nothing |
| `R/W1C`, `RW1C`, `W1C` | P00.03.dvs, P9D.B1.ev, P9C.71.irq, M1b status flags | `W1C` | the meaning says write 1 to clear (tags of the rows) |
| `RW4` | M1b draft | `RW4` | double-buffered in the layout source; `apply` names the strobe |
| `RW` whose meaning says "write 1 to clear" | MCU.FFEB.ovf_flag, P9C.A4.st, MCU.FFB8.status, MCU.FFB9.status, MCU.FFE4/FFE5/FFE7/FE69 scl_irq_st and rd_st | `W1C` | the row's meaning and tag |
| `RW` of P01.C0-C3 (N.F code), P9C.A9-AB (Mvid), P9C.B7/B8/BF-C1 (MSA) | | `RW4` | double-buffered per the M1b draft layout source; apply P01.C0.apply, P9C.A8.mode.db, P9C.B4.db.msa |
| `W,W,RW,RW` (P24.A3.ctl), `RW/R` (P9C.70.hpd), `RW,W` (P9C.A8.mode), `W,RW` (P9C.B4.db), `RW/R1C` (P9D.F5.int, P9D.F7.err), `RW` over bits 7,6,5,0 (P9D.A3.ctl) | multi-field rows | one row per field (`<key>.<part>`), each with its own access; "write 1 to clear" parts `W1C` | the old row's text in `notes` |
| "write 0 to clear" flags (FF27, FF29, DDC channel status) | | `RW` with `side_effect` `w0c` | a plain write is how they are cleared |

## Generated names (`chip/<chip>/fields.h`, `sfr.h`)

Per register `R` (its functional name; SFR `SFR_<name>`; a register without a functional name: scaler `P<pg>_<reg>`, MCU
`MCU_<addr>`, index-port entry `..._I<nn>`):
`R_REG` (or `R_PORT_ADDR` + `R_INDEX`), `R_NOKEEP_MASK` (RO, RSV, W1C and WO bits: a field write does not read them
back), `R_NOWR_MASK` (RO and RSV bits), `R_W1C_MASK`, `R_FIXED` (write values of the no-keep bits), `R_ACKRB_OK`
(registers with W1C bits). Per field `F`: `F_REG`, `F_MASK`, `F_SHIFT` and `F_WIDTH` (contiguous fields), the access
tokens `F_WR_OK` (RW, WO, RW4) and `F_W1C_OK` (W1C), `F_KEEP` (the bits a write of F reads back and keeps), `F_FIXED`,
`F_CLEAR` (W1C), named values. Each field carries a comment with its key, access, bits, meaning and main tag.

The helpers of `hal/reg.h` paste the tokens: `reg_fwr(F, v)` (constant v, range-checked at compile time),
`reg_fwr_rt(F, v)` (run-time v, masked), `reg_frd(F)`, `reg_clear(F)` (the only W1C writer), `reg_ack_rb(R)`
(read-and-write-back clear), `reg_wr_byte(R, v)` (whole-byte composer: an RO or reserved bit in v does not compile).
An RO field written, a W1C field written through `reg_fwr`, a constant outside its field or an index-port field
written directly does not compile (proven on SDCC 4.6.5 by `tests/regmodel/test_regmodel.py`). Gate `access` checks
the generated code's writes against the access column: a write to a register whose specified bits are all RO or
reserved, or a known value with a 1 in an RO/reserved bit, fails; writes of registers with W1C bits and of RW4
fields are listed (a failure from refactor step S3 on, when the code uses the field helpers).

## Name table for the tools (`chip/<chip>/names.tsv`)

Generated with the headers (gate `gen` checks it): one line per register and per field row with its address key
(`P38.D5`), XDATA address, port, mask, access, address C name and functional name (`EDPTX_CMU_CTRL.SSC_EN`). It is the
one name table of the bench harness, emu2 and the trace decoders: `tools/regnames.py` reads it (`describe(0x38D5, v)` ->
`P38.D5 EDPTX_CMU_CTRL.SSC_EN=0`), `tools/regname` looks names up both ways. Logs keep printing the address first.
