# LAB build: live eDP experiments (`SILMA_LAB=1`)

The LAB build lets the bench try the ranked hypotheses of `aux_cmu_findings.md` on a running board without a new
image per try: skip or add single factory steps at boot, keep the panel powered with the PHY up, send one AUX request
on command, restart the CMU lock poll on command, write a short list of eDP transmitter registers, and run the meter of the
instruction cache. Everything here is unless a row names another source.

## Build rules

| rule |
|---|
| `SILMA_LAB=1` is accepted only together with `DEBUG=1`; the build stops with an error for `SILMA_LAB=1 DEBUG=0` |
| A LAB image is never a release image: the release image is built with `DEBUG=0` and `SILMA_LAB=0`; the image gate refuses an image under the release name whose build flags have bit 2 (LAB) set or that holds any LAB code or table |
| Build flags (status block v1 offset 0x10): bit 2 = LAB (bit 0 DEBUG, bit 1 RUN clock as before) |
| Everything of the DEBUG build stays as it is; the LAB build only adds what this file lists. Recovery rule R1 and every never-write rule hold unchanged |

## Options record (no-init XDATA D753-D755)

| offset | content |
|---|---|
| D753 | magic 0x4C ('L') |
| D754 | options (below) |
| D755 | check byte: 0xA5 XOR D753 XOR D754 |

- The bench writes it with `3B` pokes (D700-D7FF is poke RAM, row PO.RAM.REC), then restarts with `C5 03`. XRAM
  keeps it over `C5 03`, the crash path and ISP halts; a reflash or a power cycle makes it invalid
  (XRAM not kept over a reflash).
- Read once per boot at sysclk_txoff entry (LAB builds only; other builds never read D753-D755; safe mode never reaches
  sysclk_txoff step 11, so no option takes effect there). Not valid (magic, check byte, or bit 7 set): options = 0x00, i.e.
  exactly the release sequence.
- A valid record takes effect only at a boot whose reset cause is 2 (deliberate reset, `C5 03`; boot record offset
  0x04, `spec/debug_slave.md`). At a boot with any other cause (1 or 4 crash path, 3 ISP restart, the flasher's or
  the ISP host's FFEE = 02, hardware watchdog) the firmware ignores it and invalidates it (D753 = 0x00) before any
  option step: an option that stalls or crashes the boot then costs one reset, not a loop. Without this
  rule the record would survive the crash path and the watchdog reset, take effect again at every restart, and end
  in safe mode, where pokes are refused (QUESTIONS Q6): only a reflash or a 5 V cycle would clear it. The bench
  writes the record again after such a reset.
- With E_CLK (no RUN clock, sysclk_txoff step 12) no option takes effect (rule M1A.LABOPT): options in effect = 0x00, the
  record is kept.
- The options in effect are copied to the LAB block offset 0x03 and the outcome to offset 0x09 (0 no valid record,
  1 in effect, 2 valid but ignored and invalidated: reset cause not 2, 3 valid but not applied: E_CLK). Options in
  effect other than 0x00 set the LAB-dirty flag (status M1a 0x4D bit 5, section "LAB-dirty").
- Each bit skips or adds one fixed step. No value comes from the host.

| bit | name | effect | values written |
|---|---|---|---|
| 0 | SKIP_GDICLK | skip sysclk_txoff step 14a (P80_06 stays at its reset 0x0D: the round-2 clock state) | none | - |
| 1 | SKIP_ADCBG | skip sysclk_txoff steps 20a-20b (ADC bandgap stays off) | none | - |
| 2 | ADD_CLKREST | after sysclk_txoff step 20b, only with the RUN clock: P40_06 RMW mask 0x1F value 0x1D, then P40_07 RMW mask 0x1F value 0x14 (the rest of the factory firmware's clock step) | 0x1D, 0x14 in bits 4:0 |  |
| 3 | ADD_AUXPSCLK | after sysclk_txoff step 20b, only with the RUN clock: P0_0B RMW mask 0x30 value 0x00 (DP-Rx AUX power-saving clock from the internal oscillator, as the factory firmware's DP-Rx AUX initial) | bits 5:4 = 00 | ; (0x00) |
| 4 | ADD_SBUIN | after sysclk_txoff step 20b, only with the RUN clock: P10_00 = 0x00, P10_01 = 0x00 (pins 7/8, Type-C SBU, from DP-Rx AUX0 to input) | 0x00, 0x00 |  |
| 5 | CMU_NOWD | dptx_cmu without steps 19 and 21: the advisory poll runs with the CMU watchdog off | none | - |
| 6 | PARK_ON_FAIL | a bring-up that fails with an AUX or training error (E_AUX_D0, E_AUX_CAPS, E_AUX_LT, E_AUX_STUCK, E_LT_CR, E_LT_EQ) goes to LAB_PARK instead of the fault power-off | none | - |
| 7 | - | must be 0 (a record with bit 7 set is not valid) | - | - |

Notes on the added steps:

- None of P40_06, P40_07, P0_0B, P10_00, P10_01 is on a never-write list, and none of their database descriptions
  names a DDC, IIC or ISP block; reference build runs with these values and ISP works.
- Bits 2 and 3 do write clock selects: P40_06/P40_07 bit 4 = 1 takes the sync processor and measure clocks from the
  M2PLL (sync_clk_sel, ms_clk_sel), and P0_0B bits 5:4 select the DP-Rx AUX power-saving clock.
  None of them is a system, MCU, DDC, ISP or flash clock; the P0_0B mask 0x30 keeps bit 7 (SCDC clock select). With
  the M2PLL down (E_CLK) bit 4 = 1 would select a stopped clock: that is why the option steps need the RUN clock
  (rule M1A.LABOPT).
- Bit 0 leaves the GDI clock at the crystal. The panel can still be powered: the RUN-clock condition of rule
  M1A.VCC.ON is P0_22 bit 2 (sysclk_txoff steps 12-14), with P80_06 bit 4 required only when option bit 0 is not in effect.
- Page 40 (sync processor and measure clocks): its power domain under Silma is not known (open fact OF-P40DOMAIN).
  A write to a page whose domain is off may stall like a read (open fact OF-VCCKOFF). Bit 2 is therefore the last
  one to try, and only after the bench has read P6F_26 (the HDMI-side analog group control, the likely domain:
  belief) through ISP in B-AUX-1 and seen it as under reference build (F0).

## Panel state LAB_PARK (12)

| item | definition |
|---|---|
| outputs | FE21 = 1, FE23 = 1 (backlight off), P9C_01 = 0x02 (idle pattern), PHY on as after panel_on step 24, TX_UP = 1 |
| entered | `C5 20 01` from OFF, OFF_WAIT, HELD_OFF or FAULT (not E_CLK), with GA_UP = 1: through OFF_WAIT (T6 floor, back-off) and OFF, dptx_cmu if the CMU-programmed flag is 0, then panel_on steps 1-25, then LAB_PARK (no link configuration). `C5 20 01` in VCC_ON or LINK_CONFIG: at the next step boundary (a running AUX transaction ends first); in TRAINING: after the training end steps (DPCD 0x102 = 00, idle). Option bit 6: in place of the fault power-off after the errors listed there |
| in the state | the panel service runs no bring-up step and no link monitor on its own; it serves `A0`, the LAB commands and the park timer. The watchdog check-in continues (main loop) |
| leaves | `C5 20 00` or `C5 11 00`: the normal off (`seq/panel_off.tsv` with its waits), then HELD_OFF. 120 s since the entry or since the last accepted LAB command: the same. `C5 20 02`: LINK_CONFIG, attempt counter 0, the AUX window of seq link_training step 2 counted from this moment (a normal bring-up from link configuration on, with whatever the LAB writes changed) |
| refused in it | `C5 12`, `C5 11 01` (ignored: already on), `C5 22` v 0-2 and 4 (panel VCC is on) |
| not counted | entering or leaving LAB_PARK is not a failed bring-up and starts no back-off |
| status | panel state 12; the LAB block offset 0x07 holds why it parked (the error code, or 0xFF for `C5 20 01`) and 0x08 the seconds left |

Why 120 s: the datasheet has no maximum for T3, T4, T5 (VCC on with no valid video); the bound only
limits how long a forgotten experiment keeps the panel powered without a picture.

## Commands (DEBUG and LAB builds only)

Common rules (as every `C5`, `debug_panel.md`): refused in builds without LAB (counted as an unknown command), in safe
mode, while `80 01` holds the main loop and while an earlier `C5` has not been taken (QUESTIONS Q26). The INT1
handler checks the argument count and ranges and, for `C5 23`, the address and value against the generated LAB
write table; it writes no register and nothing in the LAB block. It keeps the accepted command and its arguments in
the debug slave's own pending-command variables in the linker XRAM, which no `3B` poke reaches (row PO.NO.LINK).

The panel service takes the command in the main loop: with INT1 masked it copies the command and its arguments into
its own linker-XRAM variables and marks the pending command taken; from then on it uses only that copy. It checks
the copy again against the state at that moment: the panel state (the "allowed in" column below), GA_UP, and for
`C5 23` the table row (address, mask, mode, value) and the row's gate bit (TX_UP for pages 9C/9D, GA_UP for 38/55).
The state can change between the INT1 accept and this check (the 120 s park timeout, a fault off, a `C5 11 00`
taken earlier in the same pass), so the INT1 check alone never allows a write. The service writes the LAB
block: state 2 while it runs, then 3 (done), 4 (failed or no reply), 5 (not available in this panel state) or 6
(refused at the second check); seq + 1. The LAB block only exports copies: the service never reads a decision back
from it.

| command | meaning | allowed in |
|---|---|---|
| `C5 20 p` | park control: p = 01 park (power on and park, or stop the bring-up and park), 00 leave the park (normal off, HELD_OFF), 02 go on with link configuration (LINK_CONFIG) | 01: OFF, OFF_WAIT, HELD_OFF, FAULT (not E_CLK), VCC_ON, LINK_CONFIG, TRAINING; 00, 02: LAB_PARK |
| `C5 21 k` | AUX probe: one native AUX transaction, raw evidence in the LAB block. k bits 1:0: 0 = read DPCD 0x000, 1 byte; 1 = read DPCD 0x000, 16 bytes (the first 8 stored); 2 = write DPCD 0x600 = 01; 3 = read DPCD 0x600, 1 byte. k bit 7: 1 = no hardware retry (P9D_B0 = 0x00 instead of bits 7:3 = 10100): one request, one timeout. Bits 6:2 must be 0 | LAB_PARK |
| `C5 22 v` | CMU restart: v = 0 the release dptx_cmu (advisory poll with the watchdog); 1 no watchdog, poll up to 20 ms; 2 the round-2 poll (watchdog on up to 12 ms, then off); 3 read only (P38_D4 samples, no write); 4 late watchdog (no watchdog for the first 10 ms, then the watchdog on, one read at once, poll at most 3 ms, watchdog off). v 0-2 and 4 leave the CMU on, the watchdog off and the flag "CMU programmed" = 0 | v 0-2, 4: HELD_OFF or FAULT (not E_CLK), with GA_UP = 1 (panel VCC off); v 3: any panel state, with GA_UP = 1 |
| `C5 23 lo hi v` | deferred LAB register write of v at (hi << 8 \| lo), only rows of `debug_lab_write_allow.tsv` | LAB_PARK, HELD_OFF; plus the row's page gate (TX for pages 9C/9D, GA for 38/55) |

The AUX probe only sends the four fixed requests above: native reads and the one native write that rule M1A.DPCDW
allows (0x600 = 01). The raw `3B` poke never reaches the LAB write targets (the poke lists are unchanged), so no
interrupt handler writes pages 9C, 9D, 38 or 55 (rule M1A.ISR holds): every LAB register write is made by the panel
service in the main loop.

### AUX probe (`C5 21 k`), in the panel service

1. Read P9D_F5 and P9D_F7 into the LAB block (0x11, 0x12); write P9D_F5 = 0x40 and P9D_F7 = 0x0F (clear; bit 7 of
   each stays 0).
2. `aux.md` steps 1-4 with the request of k; with k bit 7 = 1, P9D_B0 = 0x00 after step 2 (no hardware retry).
3. Busy-read P9D_B1 every 10 us for at most 1 ms until bit 5 (done), bit 1 (retry limit) or, with k bit 7, bit 0
   (reply timeout) is set; after 1 ms read it on every panel-service pass (at most 1 ms apart) up to 30 ms after the
   start (holds 11 requests at the crystal clock with P9D_F4 doubled). Time from the start edge to that
   read in 10 us units (0x18; beyond 1 ms the pass resolution); the ending bit (0x1A: 1 done, 2 retry limit,
   3 timeout, 4 window over).
4. Done: read P9D_A9 once (0x14) and P9D_AE (0x15); read min(P9D_AE, 8) bytes from P9D_AA (0x20..0x27).
5. Window over: the abort of `aux.md` step 8.
6. Before the end of step 10: read P9D_B1 (0x13), P9D_AF (0x16), P9D_A2 (0x17), P9D_F5 (0x1B), P9D_F7 (0x1C),
   P9C_70 (0x1D), P9C_71 (0x1E).
7. `aux.md` step 10 (end: P9D_B0 = 00, P9D_B1 = 3F, FIFO reset). Error code of `aux.md` in 0x1F; LAB state 3 for an
   ACK, 4 for anything else.

### CMU restart (`C5 22 v`), in the panel service

1. Read P38_D4, P55_00, P55_73 into the LAB block (0x29-0x2B).
2. v 0-2 and 4: CMU off (P55_00 bit 3 = 0; the software flags CMU programmed and CMU locked = 0), wait >= 1 ms,
   read P38_D4 (0x33: the ready bit with the CMU off and the watchdog off), `seq/dptx_cmu.tsv` steps 2-17
   (program, CMU power on), then:
   - v 0: step 18 (>= 2 ms), steps 19-21 (watchdog on, poll at most 3 ms, watchdog off);
   - v 1: no watchdog; poll from 2 ms up to 20 ms after the power-on;
   - v 2: step 18, watchdog on, poll up to 12 ms, watchdog off;
   - v 4: no watchdog for >= 10 ms after the power-on; read P38_D4 (0x2E, watchdog still off), watchdog on, read
     P38_D4 once in the same busy loop, within 20 us of the watchdog write (0x34), poll at most 3 ms, watchdog off.

   Reads as in dptx_cmu step 20 (each pass a busy loop of at most 1 ms). Every variant ends with P38_D5 bit 7 = 0: the
   watchdog never stays on. The CMU stays on, and the flag CMU programmed stays 0: the next bring-up
   runs the release dptx_cmu, which switches the CMU off and programs it from off (dptx_cmu step 1), so a LAB variant never
   becomes the CMU state of a bring-up. LAB-dirty = 1. v 3: no write, no flag change.
3. Record: the first read with bit 7 = 1 in 100 us units (0x2C, 0xFF none; counted from the watchdog on, for v 1
   from 2 ms after the power-on), P38_D4 at the end of the window (0x2D), P38_D4 at 10 ms (v 4: right before the
   watchdog on), 100 ms and 1 s after the CMU power-on (v 3: after the command) with the watchdog off (0x2E, 0x2F,
   0x30), the number of reads with bit 7 = 1 and the number of reads in the window (0x31, 0x32, saturating).

Whether P38_D4 bit 7 follows the PLL while the watchdog is off is not known (open fact OF-CMUFLAG): in the register
database the bit is `pll_wd_ckrdy`, one of the watchdog fields (`pll_wd_base_time`, `pll_wd_time_rdy`,
`pll_wd_rst_wid`, with `pll_wd_en` in P38_D5), and the factory firmware always turns the watchdog on before it reads it
(. Every read with the watchdog off (0x2E-0x30, 0x33, status 0x5D) is
therefore only evidence once B-CMU-2 has settled OF-CMUFLAG: 0x33 bit 7 = 1 (CMU off) shows a kept value; v 4 with
0x2E bit 7 = 0 and ready at once after the late watchdog on (0x34 bit 7 = 1, or 0x2C <= 1) every time shows a flag
that only the watchdog logic updates (B-CMU-2).

### LAB register write (`C5 23 lo hi v`), in the panel service

From the service's own copy of the arguments (common rules above), after the second check: the row's mode decides
the write: `rmw`: target = (target & ~mask) | v, refused when v has a bit outside the mask; `w1c`: write v as it is
(bits outside the mask must be 0; writing 1 clears those flags). Read the target before and after (0x3B, 0x3C);
address (0x38, 0x39), v (0x3A), result (0x3D: 0 written, 1 refused at the second check, 2 not available in this
state). A written row sets LAB-dirty. The panel service runs nothing else in the same pass.

## LAB block (XDATA D8C0-D8FF, LAB builds only, cleared at boot)

Export only, as the M1a status block: the firmware never takes a decision from its content.

| offset | size | field |
|---|---|---|
| 0x00 | 2 | magic 0x4C 0x42 ('LB') |
| 0x02 | 1 | layout version 0x01 |
| 0x03 | 1 | options in effect this boot (0x00 when the record was not valid) |
| 0x04 | 1 | seq: + 1 for every LAB command the panel service took |
| 0x05 | 1 | that command (0x20-0x23) |
| 0x06 | 1 | state: 0 idle, 2 running, 3 done, 4 failed or no reply, 5 not available in this panel state, 6 refused at the second check |
| 0x07 | 1 | park reason: 0x00 not parked, the error code that parked (option bit 6), 0xFF parked by `C5 20 01` |
| 0x08 | 1 | park time left, s (copy of the park timer) |
| 0x09 | 1 | options record outcome this boot: 0 no valid record, 1 in effect, 2 valid but ignored and invalidated (reset cause not 2), 3 valid but not applied (E_CLK) |
| 0x0A | 6 | reserved, 0 |
| 0x10 | 1 | AUX probe: k |
| 0x11 | 1 | P9D_F5 before |
| 0x12 | 1 | P9D_F7 before |
| 0x13 | 1 | P9D_B1 at the end (before the end step) |
| 0x14 | 1 | P9D_A9 (only when done was set; else 0x00) |
| 0x15 | 1 | P9D_AE |
| 0x16 | 1 | P9D_AF |
| 0x17 | 1 | P9D_A2 |
| 0x18 | 2 | time from the start edge to the ending bit, 10 us units (0xFFFF: none in 30 ms) |
| 0x1A | 1 | what ended it: 1 done, 2 retry limit, 3 reply timeout (k bit 7), 4 window over (abort ran) |
| 0x1B | 1 | P9D_F5 after |
| 0x1C | 1 | P9D_F7 after |
| 0x1D | 1 | P9C_70 after |
| 0x1E | 1 | P9C_71 after |
| 0x1F | 1 | AUX error code (`aux.md`: 0 OK, 1 NACK, 2 DEFER, 3 TIMEOUT, 4 SHORT, 5 STUCK) |
| 0x20 | 8 | reply data bytes 0-7 (00 when none) |
| 0x28 | 1 | CMU restart: v |
| 0x29 | 1 | P38_D4 before |
| 0x2A | 1 | P55_00 before |
| 0x2B | 1 | P55_73 before |
| 0x2C | 1 | first read with P38_D4 bit 7 = 1, 100 us units after the watchdog on (v 1: after the 2 ms wait; v 4: after the late watchdog on); 0xFF none |
| 0x2D | 1 | P38_D4 at the end of the poll window |
| 0x2E | 1 | P38_D4 at 10 ms (watchdog off; v 4: right before the watchdog on) |
| 0x2F | 1 | P38_D4 at 100 ms |
| 0x30 | 1 | P38_D4 at 1 s |
| 0x31 | 1 | reads with bit 7 = 1 in the window (saturating) |
| 0x32 | 1 | reads in the window (saturating) |
| 0x33 | 1 | P38_D4 >= 1 ms after the CMU off, before the power-on (v 0-2, 4; watchdog off) |
| 0x34 | 1 | v 4: P38_D4 at the first read after the late watchdog on |
| 0x35 | 3 | reserved, 0 |
| 0x38 | 2 | LAB write: address high, low |
| 0x3A | 1 | v |
| 0x3B | 1 | target read before |
| 0x3C | 1 | target read after |
| 0x3D | 1 | result: 0 written, 1 refused at the second check, 2 not available |
| 0x3E | 2 | reserved, 0 |

## LAB write table (`debug_lab_write_allow.tsv`)

- Columns: key, target (one register), mask, mode (`rmw` or `w1c`), gate (`TX` or `GA`), reason. A
  generator turns it into the LAB table of the handler and the panel service; the gate `dbgallow` checks it on every
  LAB build.
- Only pages 9C, 9D, 38 and 55 (eDP MAC, AUX, transmitter PHY and CMU watchdog timing). Never: a target of
  `spec/never_write.tsv` or `never_write_panel.tsv` rules that refuse or restrict writes, any MCU register, any page
  00, 01, 10, 24, 36, 39, 6F or 80 register, the DDC/ISP registers, the flash port, a clock select, divider or PLL
  power or enable (system, MCU, DDC, flash and the eDP link PLL alike). The gate fails the build when a row breaks
  this. The eDP link PLL (CMU) power and its watchdog enable change only through `C5 22`, which runs fixed dptx_cmu steps
  and always ends with the watchdog off and the flag CMU programmed = 0.
- Excluded on pages 9C/9D on purpose: P9D_A3 (start control, rule M1A.AUXCTL), P9D_A4..P9D_AB (request and FIFO:
  the probe sets them), P9D_B0/B1 (set by every transaction), P9D_B2 and P9C_72 (interrupt enables: no handler
  serves them), the AUX swing P9D_61 bits 7:4 (equal to reference build already; a higher swing is not worth a risk
  to the panel's AUX input), P9D_F5 bit 7 and P9D_F7 bit 7, everything on page 9C outside the HPD block (pattern,
  stream, MSA: training is not a LAB subject).
- Excluded on pages 38/55: everything but the CMU watchdog timing (P38_D4 bits 6:0), the PHY bias (P55_00 bit 7)
  and the transmitter LDO (P55_73 bit 6); in particular the CMU power (P55_00 bit 3) and the watchdog enable
  (P38_D5 bit 7), which only `C5 22` changes, the pad power bits P55_00 bits 6:5, the lanes, the swing and
  pre-emphasis, the CMU N.F code and the SSC bits.

## LAB-dirty (status M1a 0x4D bit 5)

LAB writes and LAB CMU restarts persist into later bring-ups of the same boot: dptx_init runs once per boot, dptx_cmu does not
write the watchdog timing P38_D4 bits 6:0, and nothing rewrites P9D_F4 or the HPD timers before the next boot. The
flag LAB-dirty (status M1a 0x4D bit 5, a software flag in the linker XRAM with a copy in the status block) is set by
any option in effect, every written `C5 23` row and every `C5 22` with v 0-2 or 4; only a new boot clears it
(crt0's status clear). Measurement runs on a LAB image (B-CMU-1, B-HPD-1, B1a.x) count only bring-ups with LAB-dirty
= 0: the bench invalidates the options record (`3B` poke D753 = 00), sends `C5 03` and checks the bit.

## Poke range in LAB builds

D8C0-D8FF holds the LAB block, so LAB builds refuse `3B` pokes there (row PO.NO.LABBLK of `debug_poke_allow_lab.tsv`,
a file the table generator reads only for LAB builds and merges with the M0 and M1a poke rows); their poke scratch is
DB50-DD27 and DF00-DFFF. Other builds keep D8C0-D8FF as poke scratch. The firmware takes no decision from the LAB
block either way.

## Cache meter

The instruction cache counts its own work (regs.tsv MCU.FDB3 - MCU.FDC4): program fetches,
fetches that missed the cache and restarts of the flash read, 32 bits each. A LAB build lets the bench run it with
`3B` pokes of FDB3 (row PO.CACHEMETER) and the normal peek (row PK.XFR). No firmware code takes part, and no other
build has the poke.

1. Poke FDB3 = 02, then 00: all counters 0.
2. Poke FDB3 = 01: the counters run. Wait for the window (a fixed time, or an action such as a menu redraw).
3. Poke FDB3 = 00: the counters stand still. Peek FDB9-FDC4 (12 bytes, high byte first). A read while they run
   can mix two counts.

The window includes the debug slave's own handler at both ends. The overflow interrupts (FDB4) and the address
range and content registers of the cache stay never-write (rule R1.CACHE).

Board result (LAB image 0x90DB7F43, MCU clock 87.70 MHz = 21.9 M machine cycles per second).
All meter bytes read 00 after the boot, a stopped meter stands still, and the D CRC of the picture is the same with
the meter running.

| window | fetches per second | misses | flash restarts per miss |
|---|---|---|---|
| picture shown, no input: 3 x 2 s, 1 x 5 s | 17.8-17.9 M | 3.27-3.29 % | 0.07 |
| OSD page shown, 2 s, twice | 18.1-18.3 M | 3.36-3.57 % | 0.07 |
| OSD page hidden, 2 s, twice | 18.3 M | 3.36 % | 0.07 |
| power saving, 2 s | 20.0 M | 0.62 % | 0.08 |
| wake to the picture and 2 s of it (4.2 s) | 17.3 M | 4.03 % | 0.07 |

With the picture shown the core fetches in 82 % of the machine cycles. If every other cycle were a wait for the flash,
a miss would cost 6.8 machine cycles; the true cost is lower, since some instructions have cycles without a fetch.
So the cache misses take at most 18 % of the main loop's time there. The emulator has no cache model: its
times are lower bounds by up to that share.

## Last display line

In frame sync the last display line takes the rest of the input frame. The fine tune aims it at the display H total
less 150 clocks (design:display-path). The scaler measures it, but the firmware keeps the measure select on the
display V total, so no HR field shows the last line. A LAB build lets the bench read it (row PO.LASTLINE):

1. Poke P00_44 = 00, wait a few frames.
2. Peek P00_44-P00_46 several times: length = P00_44 bits 4:0, then P00_45 (display clocks). Take the majority: the
   three bytes are read one by one.
3. Poke P00_44 = 80: the bytes show the display V total again.

A length that moves with the time is the drift between the source clock and the display clock: 1 ppm is
(display H total x display V total) / 1000000 clocks per frame, 3.6 clocks at N30.

Result at N30: 2195 to 2199 clocks in every read, 2197 in most, against the target of
2198 (2348 - 150). Over 15 min it does not drift (within 2 clocks, 0.6 ppm), and it is 2197 again after a source off /
on without a new tune. The last line is 151 clocks short of a whole line, so the two clocks may move 41 ppm apart
before it reaches one. The D CRC is the same with either select. So the HR block needs no last-line
field: the tune result (fine_*) and the N.F code say the same, and this read is there for a doubtful mode. Not read
at N60.

## Key form test

LAB builds let the bench load the HDCP 1.4 key memory with the public test keys of the standard and compare R0'
(rows PO.HDCP.*, rule M1B.LAB.HDCP; steps and the reason: `../hdcp/README.md` "Form test"). The loads replace the
board's keys in the chip's key memory only, until the next receiver init. Flash is not written.

## Safety summary

| item | why it is safe |
|---|---|
| VCC on without a picture in LAB_PARK | no datasheet maximum for T3-T5; bounded to 120 s; backlight off (FE23 = 1) all the time; the normal off with its waits ends it |
| AUX probe | the four requests of the menu only (reads, and 0x600 = 01); `aux.md` steps with the abort and the end; at most 30 ms per probe, the main loop keeps checking in |
| CMU restart | v 0-2 and 4 only with panel VCC off (HELD_OFF or FAULT, with GA_UP = 1); the watchdog is always switched off at the end of every variant; the CMU stays on, as in the release path, but the flag CMU programmed stays 0, so the next bring-up reprograms the CMU from off with the release dptx_cmu |
| LAB writes | the generated table only, with masks; only in LAB_PARK and HELD_OFF, with the row's gate bit, checked again by the panel service on its own copy of the arguments; made by the panel service, not by an interrupt handler; never a never-write target, never a clock select, divider or PLL power or enable (the CMU power and watchdog enable only through `C5 22`), never a DDC, ISP, flash or MCU register; each write sets LAB-dirty |
| options | each bit skips a round-3 step or adds a factory step with the factory firmware's value; none touches a never-write register; the added clock selects (bits 2, 3) are not system, MCU, DDC, ISP or flash clocks and run only with the RUN clock; a record takes effect only at a `C5 03` boot and is invalidated at any other restart, so a bad option cannot loop (crash, watchdog reset or safe mode) |
| cache meter | FDB3 only, values 00-03: it gates and clears counters, no cache setting changes; the trigger, CRC and interrupt bits stay 0 |
| last-line select | P00_44 only, values 00 and 80: it selects what three read-back bytes show; no timing, clock or output bit |
| key form test | five bytes of the content protection block, each under the mask of the values the key loader writes; no register of the block can be read; the KSV port and the slave address can not be poked; at worst HDCP does not authenticate until the next receiver init |
| recovery | R1 unchanged: the LAB build writes nothing that the ISP slave 0x4A depends on; crash path, deliberate reset, safe mode and ISP halts behave as in the DEBUG build |

## Bench findings (2026-12-07)

LAB image 0x58DBE2A0 on the bench board. Two defects of the LAB
command handling; the release and DEBUG builds do not have `lab_service` and are not affected.

| id | defect | effect on the bench | what a fix has to give |
|---|---|---|---|
| LAB-D1 livelock | `C5 21` (and `C5 23`) wait for "no side job" by posting EV_CMD again on every pass. The kernel runs the lowest pending event bit of a service first (`kernel/sched.c`), so a side job that was mid-way when the command was taken (the 1 s D CRC copy job, or `A0`) never gets EV_JOB (bit 7) again | LAB state 2 for minutes, every later `C5` refused, the park timer stopped (it does not count while a LAB command runs), panel VCC on with the backlight off; only an ISP halt or a 5 V cycle ends it. One case in 3 unguarded commands | the waiting command must let EV_JOB run (for example: the job's end posts EV_CMD instead of a busy re-post), and the 120 s park bound must hold whatever a LAB command does (Q41 and QUESTIONS Q43) |
| LAB-D2 lost wake-up | in `lab_cmu_run` a phase that wakes from TMR_PNL_LAB returns LAB_BUSY when `el(c_t)` is still below its bound, without a new timer or event; `c_t` is taken mid-pass, so the timer can fire one tick before the bound | 3 of 21 `C5 22` did not end until the next `C5` arrived; no hardware effect (CMU off or on with the watchdog off) | a phase that is woken early arms the timer again for the rest of its wait |

Bench workaround used until the fix: send `C5 21` and `C5 23` only about 0.3 s after a completed D CRC copy (status
M1a 0x4F moved and even), never while an `A0` runs; 8 commands sent this way all ended normally.
