# Init sequences

One TSV per sequence in the folder of its chip, `<chip>/seq/`; the rows of a file run in file order. The file name says what
the sequence does; the order of the sequences is in `rl6492/seq/boot_order.md` (boot) and `../edp/README.md` (panel), with
the timing and the reasons. Comments in the code name a sequence `seq/<name>.tsv`: they hold for every chip. The files of
the RL6492:

| area | files |
|---|---|
| boot (milestone M0) | `crt0`, `clock_xtal`, `gpio_safe`, `timer2`, `ddc_isp_edid`, `debug_slave`, `watchdog`, `iosc_trim`, `clock_run`, `clock_save` (power saving), `reset_paths`, `boot_untouched` |
| panel and eDP (M1a) | `display_power`, `sysclk_txoff`, `dptx_init`, `display_freerun`, `dptx_cmu`, `panel_on`, `link_training`, `video_on`, `backlight_on`, `link_monitor`, `panel_off`, `fault_paths`, `panel_untouched` |
| LVDS output (no image has it) | `lvds_tx` (spec/lvds/README.md) |
| HDMI receiver (M1b) | `rx_power`, `rx_phy_init`, `rx_clkdet`, `rx_mac_init`, `rx_phy_lock`, `rx_mac_verify`, `rx_deep` (DEBUG images: 10 and 12 bits per component), `rx_measure`, `rx_irq_route`, `rx_mac_lq`, `rx_phy_errcnt`, `rx_pkt_watch`, `rx_phy_retrig`; DEBUG builds: `rx_audio`, `rx_audio_play` (spec/audio/README.md); LAB builds only: `rx_tmds_crc` (spec/video/lab_tmds_crc.md) |
| backlight dimming (DEBUG builds) | `bl_pwm` |
| audio output (DEBUG builds) | `audio_out` (spec/audio/README.md S3, S9); `audio_linein` (S13, no board has it); DEBUG DP builds: `dprx_audio` (S11) |
| analog input (`make trial VGA=1`, emulator only) | `vga_sync`, `vga_adc`, `vga_pll`, `vga_cap` (spec/vga/README.md) |
| picture path (M1b) | `disp_capture`, `disp_bypass`, `disp_scale`, `disp_sync_delay`, `disp_timing`, `dpll_plan`, `disp_fsync`, `edptx_stream`, `disp_stream_update`, `disp_glitch`, `meas_watch`, `meas_region`; blocks it leaves alone: `panel_untouched` steps 14-21 (step 16: the receiver's audio path; 17: HDCP key path; 18: SCDC block; 19: Type-C DP lane mapping; 20: analog input sampling PLL; 21: DP digital PHY control of the combo port) |

In the text of the spec a sequence is named by its file (`panel_off` step 7 = step 7 of `panel_off.tsv`).

## Columns

| column | content |
|---|---|
| `step` | step number inside the file |
| `op` | operation (below) |
| `target` | `MCU:0xFFxx` (XDATA MCU register), `P<page>:0x<pprr>` (scaler register, XDATA page << 8 \| register), `SFR (0xNN)`, an SFR bit, or a memory range |
| `mask` | for `RMW` and `POLL`: the bits involved |
| `value` | value written, expected, or the source of a copy |
| `wait` | minimum wait, or the timeout of a `POLL` |
| `value_kind` | `const`, `derived` (formula in the note), `calibrated` (found by a procedure at run time) |
| `name` | what the step does |
| `note` | formula, order reason, timeout action; never a register access of its own (each access is a step) and never a timing bound (the three columns below) |
| `atomic_group` | `-`, or a name shared by consecutive steps that must run back to back, with no sequencer boundary between them (for example inside an `IE.EA = 0` or `ET2 = 0` window) |
| `max_gap_us` | `-`, or an upper bound in microseconds on the time from this step to the next one of its file (where the source only gave words: `clock_run` steps 14-21, 5 us each, was "a few microseconds" for the whole interrupts-off window) |
| `ctx` | where the step runs: `main` (main loop or start-up), `isr` (an interrupt handler), `any` (both, e.g. `reset_paths` steps 3-8, also called from the INT2 crash path) |
| `key` | the register's key in `spec/chip/rl6492/regs.tsv`: the field key where an `RMW` or `POLL` mask is exactly one field, else the register key (`P9D.A0`, the key prefix of its fields); `-` where the target is not one register. `target` stays as the checked address: `tools/gen_seq.py` refuses a key whose address is not the target's |
| `param` | `-`, or the parameter slot a step in a step table reads its value or wait from (`profile`, `calibrated`, or a `derived` value without a number) |
| `err` | `-`, or for a `POLL` in a step table the error code (one byte) the sequencer returns on timeout |

Lettered steps (`46a`, `48a`-`48d`) are inserted without renumbering: the spec player and the cross-references
address steps by number. `tools/gates/gate_seqlint.py` checks these rules.

## Operations

| op | meaning |
|---|---|
| `W` | write the whole byte |
| `RMW` | target = (target & ~mask) \| value; one read and one write |
| `SFR` | write an SFR byte |
| `SFRBIT` | set or clear one SFR bit (bit instruction) |
| `R` | read and keep the value (name says where) |
| `POLL` | read until (target & mask) == value or the timeout passes; the note says what happens on timeout |
| `WAIT` | wait at least the given time (busy-wait below 50 us, kernel timer above) |
| `FILL` | fill a memory range with a byte |
| `COPY` | copy a block into the target range |
| `CHECK` | read back and compare; the note says what happens on a mismatch |
| `CAL` | run a calibration procedure |
| `LOOP` | repeat the following steps as described in the note |
| `CALL` | run another sequence |
| `NOTE` | no register access; a fact or rule that belongs to this place in the order |

Values are hexadecimal bytes. Multi-byte values are never written as words: each byte has its own step.

## Step tables

`tables.tsv` (columns `table`, `file`, `steps`, `note`) names the runs of steps that the sequencer plays from a
generated table instead of C: `steps` is a step range in file order (`13-20`, lettered steps included) or several
ranges separated by commas. `tools/gen_seq.py` (`make seq`) writes `chip/rl6492/seq_tables.c` and `.h` (committed;
the build fails when they are stale) and `build/<v>/gen/seq_tables.json` (every table row with key, address, op,
value or parameter slot, mask) for the gates and the spec player.

`tables_dp.tsv` (same columns) names the tables of the DP receiver (`spec/dp/README.md`): they go into
`chip/rl6492/seq_tables_dp.c` and `.h`, which only the DP build (`make DEBUG=1 DP=1`) links, so every other image
keeps its bytes. Both sets are generated and checked in every build; the JSON carries the DP tables only in the DP
build (`gen_seq.py --with dp`). `tables_vga.tsv` does the same for the driver of the analog input (`spec/vga/README.md`,
`seq_tables_vga.c` and `.h`, `--with vga`), for the emulator only, and
`tables_mem.tsv` for the frame memory of the RTD2556T (images with `FRAMEMEM=1`, `seq_tables_mem.c` and `.h`, `--with mem`): its steps
write registers that only the rules of that switch open. A table name is unique over all of them.

**What a value means.** Every number a step gives a field is one of three things, and `spec/chip/<chip>/field_values.tsv` says
which, one row per field, value and (column `tables`) table:

| class | meaning | in the generated C |
|---|---|---|
| `named` | the value picks one of several settings; its name is in the column `values` of `regs.tsv` | `SEQ_FN(field, field_NAME)` |
| `computed` | an amount: a formula (column `expr`) of the quantities of `field_inputs.tsv`, each with its unit and source | `SEQ_FV(field, formula)`, the quantities as `#define` lines above the tables |
| `open` | nobody knows what the number means: it gets no name; `basis` tells what is known and what would settle it | the number |

A formula may use `+ - * / >> << &`, the quantities, the byte masks and numbers up to 8; a division has to leave no rest. A quantity may be a
formula itself. Column `right` says why the value is the right one: `factory` (equal to the factory firmware in the same state),
`standard` (inside the limits of a public standard), `measured`, `differs` (a source says something else: `basis` tells which one and why the
value stays) or `unproven`. `gen_seq.py` stops at a row whose formula does not give the value, at a row no table uses, at a name that is not
the one of `regs.tsv`, and, for the manifests in its list `DONE` (now `tables_dp.tsv` of the RL6492), at a value above 1 without a row
(`SEQ-VALUES`). The other manifests follow.

Another chip: `tables.tsv` in its folder (same columns) names the tables its images use. A file that is not in its folder is
taken from the first board's chip, and the generator carries every step over by the functional name of its register
(without a name: by its key). Name, place and access of each field under the mask have to be the same in both
`regs.tsv` files; otherwise the step is refused (`SEQ-CARRY`) and has to leave the table's `steps`, with the reason in
its `note`. A value carried over is a belief on the new chip, whatever proved it on the first one: the generated comment
says. `rl6432/seq/tables.tsv` is the example. A sequence that differs has a file of its own in the chip's folder,
`tx_off_rl6432.tsv`, its rows written with the keys of that chip: nothing is carried over, so its values keep their
evidence. A name may stand in one folder only. The receiver PHY of the RL6432 is `rx_phy_rl6432.tsv` (its slots get the values of
`spec/chip/rl6432/rxphy_rows.tsv`), its capture front `rx_front_rl6432.tsv`.

Step stream: one opcode byte, then its operands; `END` closes a table. `W` and `RMW` with a number, `WP` and `RMWP`
with a parameter slot, `POLL` (mask, value, timeout in us, error code), `WAIT_US` (busy wait, at most 50 us),
`WAIT_MS` and `WAIT_MSP` (the sequencer returns the wait to its service, which arms its own timer). `NOTE` adds no
step. A step with no table form stops the build with the file, the step and the rule; it stays C (or the table is
split around it):

| rule | refused step |
|---|---|
| `SEQ-OP` | an op other than `W`, `RMW`, `POLL`, `WAIT`, `NOTE` (reads, checks, loops, calls, AUX transactions, copies) |
| `SEQ-CORE` | `SFR`, `SFRBIT`, `CAL` |
| `SEQ-CTX` | `ctx` other than `main` |
| `SEQ-TIMING` | an `atomic_group` or a `max_gap_us` (a table gives no bound on the time between steps) |
| `SEQ-KIND` | `value_kind` `read-derived` or unknown |
| `SEQ-PARAM` | a value or wait that is only known at run time, without a `param` slot |
| `SEQ-TARGET` | a target that is not one register |
| `SEQ-KEY` | no `key`, a key not in `regs.tsv`, a key at another address, an address without a `regs.tsv` row |
| `SEQ-ACCESS` | a written bit of a `W1C` field (only through the clear helper) or of an `RO` field (allowed only in a whole-byte write that gives the RO bits their write value) |
| `SEQ-FLASH` | the flash controller 0xFF60-0xFF7F or the code bank register 0xFFFF |
| `SEQ-CLK` | an MCU clock, cache, flash read mode or flash divider register (0xFDA0, 0xFDA1, 0xFF6C, 0xFFE9, 0xFFED, 0xFFEE) or an M2PLL control |
| `SEQ-NW` | a register with a never-write rule of any kind (`<chip>/never_write.tsv`, `../board/<board>_never_write.tsv`): the gate checks those rules at the writing function, which a table would hide. Exception: an `RMW` step with exactly a mask and value pair of the register's own read-modify-write rule (HPDSENSE); gate_neverwrite checks that every function that runs the table is one the rule gives this pair to |
| `SEQ-ISR` | a register an interrupt handler also writes (`kernel/isr_*.c`, `kernel/tick.s`) |
| `SEQ-WAIT` | a wait or poll timeout that is not a number of us or ms, a wait above 50 us that is not whole ms, a `POLL` without `err` |
| `SEQ-VALUE` | a mask, value or error code that is not one byte |
| `SEQ-VALUES` | a field value above 1 without its row in `field_values.tsv` (manifests in `DONE`), or a row that disagrees with `regs.tsv` |
| `SEQ-CARRY` | on another chip: no row for the register there, or other fields under the mask |

`tests/host/test_gen_seq.py` plants one step per rule and checks the refusal, and some steps for the second chip.

The gates see a table row as a write of every C function that passes the table to `seq_run` (`tools/gates/
seqsites.py`: call-site scan on the typed ASTs of the build's own compile; the first argument of a `seq_run` call must
name exactly one `seq_<table>`). gate_neverwrite (values, function-scoped rules, order, hold and reset rules),
gate_speccov, gate_access, gate_maskwin (no RAM) and threads.py (no register an interrupt handler writes, no caller
reached from a handler) check these rows. A missing or stale `seq_tables.json` (its recorded input hashes differ from
the tree) fails each of them, and the `_seq_run` entry of `tools/gates/neverwrite.allow` (the sequencer's write through
a table address) counts only while this table check passes.
