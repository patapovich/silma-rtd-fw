# M1a: panel and eDP, no video input

M1a brings up the board's own panel (LG LP097QX1, 2048x1536, eDP) from Silma's own code: the scaler's display
power group, a free-running display timing at the panel's native rate, the eDP transmitter, the AUX channel, link
training, a black background picture and the backlight. There is no video input in M1a (HDMI stays as in M0,
HPD deasserted). The panel lights black; the bench proves the link through the panel's DPCD (read through Silma's
AUX) and the scaler's D-domain frame CRC.

Decision 2026-12-06 (`docs/DECISIONS.md`): every panel-specific value lives in the panel profile
(`hw/panels/lp097qx1.conf`, `spec/panel/lp097qx1.md`; formulas `spec/edp/panel_profile.tsv`; code `panel_profile.c` of the board). The M1a sequences name profile keys (`PANEL.x`) and give the
LP097QX1 value next to them; board facts (pins, lane wiring) are in `edp_phy.md` and `panel_power.md`.

## Files

| file | content |
|---|---|
| `README.md` | this file: scope, order, states, timing summary, conventions |
| `power_domain.md` | display power group A: power-up, isolation, the VCCK_OFF ready check (open fact OF-VCCKOFF settled as far as desk facts go) |
| `panel_power.md` | panel power-on and power-off sequences with times (datasheet T1-T15, factory order, Silma values), BL_EN, PWM, amplifier, warm restarts |
| `edp_phy.md` | eDP transmitter: link clock (CMU) N.F formula and lock poll, PHY bring-up, lane wiring, drive level and efuse, power-down |
| `aux.md` | AUX channel registers, one native transaction step by step, completion/error/timeout flags, retries, error codes |
| `panel_id.md` | is it the panel of this image: the read of the panel's own data before the training, what is compared, what follows, the record for `./silma status` |
| `panel_block.md` | the panel's data as one block in the image: its place, its parts, the check at start, what a bad one does |
| `link_training.md` | rate and lane choice (real caps against what the factory firmware and the reference build train), DPCD writes, TPS1/TPS2, adjust loop, eDP framing change and alternate scrambler reset, downspread, MSA ignore, retries, link monitor |
| `display_timing.md` | free-run display timing, DPLL, background colour, D-dither, MSA, transfer unit, Mvid/Nvid, video enable, D-domain frame CRC (page 36) |
| `debug_panel.md` | debug slave additions: deferred AUX read `A0`, DEBUG commands `C5 10/11/12`, M1a status block, peek/poke allowlist additions gated by the power group |
| `safety.md` | state-dependent safe outputs and never-write rules, failure handling and back-off, crash path, safe mode, warm restarts; changes M1a needs in M0 files |
| `open_facts.md` | open facts of M1a with the bench or emulator test that settles each; proposed M1a exit checks |
| `aux_cmu_findings.md` | round 3 (after the failed bench B1.1 of 2026-12-06): the AUX clock (GDI clock P80_06), the ADC bandgap, HPD as no readiness signal, the advisory CMU lock poll; facts and beliefs with the bench experiment that settles each |
| `lab.md`, `debug_lab_write_allow.tsv`, `debug_poke_allow_lab.tsv` | the LAB build (`SILMA_LAB=1`, DEBUG only, never a release image): options record, the parked panel state LAB_PARK, the commands `C5 20`-`C5 23` (park, AUX probe, CMU restart, deferred eDP register write), the LAB block, the LAB-dirty flag and the poke refusal of the LAB block |
| `../chip/rl6492/never_write.tsv` | the rows `M1A.*` (state-dependent); those of the pins are in `../board/pcb800869_never_write.tsv` |
| `../chip/rl6492/debug/edp/`: `debug_peek_allow_panel.tsv`, `debug_poke_allow_panel.tsv` | M1a rows for the debug slave allowlists, with the power-group gate |

Register rows: `spec/chip/rl6492/regs.tsv`, column `use` = `m1a` (scaler pages 00, 01, 10 (the eDP pins), 24, 36,
38, 39, 55, 9C, 9D; plus the power-group controls of pages 6F and 80 that M1a must not write, and the MCU pin
registers whose use changes in M1a: their keys end in `_m1a` because the M0 rows of the same registers stay). Until
refactor step S1 these were `scaler_m1a.tsv` and `xfr_m1a.tsv` (same facts, one row per field since S1).
`tools/gates/gate_speccov.py` reads the whole table, so each address M1a code names has a row of its own (multi-byte
fields: one row per byte). Sequences: the panel files listed in `spec/chip/seq.md`. Panel profile: `spec/panel/lp097qx1.md`.

These files only add to the M0 spec. The M1a implementer merges the allowlist and never-write rows into the
generated tables together with the code that needs them (`safety.md`, section "M0 files").

## Order

M1a runs after M0 phase 07 (IOSC trim) and, for its first part, before M0 phase 08 (RUN clock): the factory firmware
powers the display group up while the MCU still runs from the crystal, and switches the MCU to the M2PLL only
afterwards (at 571-597 ms, M2PLL at 603 ms, MCU clock).
Whether the M2PLL (page 01) sits inside group A is not known, so Silma keeps the factory firmware order: display_power and its
one retry run before phase 08, and display_power never runs after it. Right after phase 08 the factory firmware selects the scaler's
internal clock (M2PLL / 13) and writes the eDP pins before its AUX and HPD initial (605 ms); Silma does that in sysclk_txoff.

| phase | file | when | time | needs |
|---|---|---|---|---|
| group A power-up | `seq/display_power.tsv` | after M0 phase 07, before phase 08; on failure once more after 1 s, still before phase 08; at its end (pass or fail) the GDI clock goes back to the crystal if a warm restart kept it on the M2PLL (steps 29-30) | 11-35 ms (+ 1 s on a retry) | XTAL clock profile, tick |
| (M0 phase 08) | `seq/clock_run.tsv` | after display_power's final result | ~1.2 ms | - |
| transmitter safe-off, internal clock, GDI clock, eDP pins, ADC bandgap | `seq/sysclk_txoff.tsv` | right after phase 08 | < 0.1 ms | GA up; RUN clock for the clock select (else E_CLK, M1a stops) |
| eDP Tx init (AUX, HPD, MAC, efuse) | `seq/dptx_init.tsv` | after sysclk_txoff (round 3: before display_freerun, as the factory firmware) | < 1 ms | GA up, RUN clock |
| display free-run, DPLL | `seq/display_freerun.tsv` | after dptx_init (round 3) | < 1 ms + 150 us | GA up, RUN clock |
| link clock (CMU) | `seq/dptx_cmu.tsv` | inside display_freerun, before the DPLL steps (factory order); again in state OFF before every power-on whose CMU-programmed flag is 0. Round 3: the lock poll is advisory | 4-6 ms | GA up |
| panel power-on | `seq/panel_on.tsv` | in OFF, not before 600 ms after the last FE21 = 0 | 20-220 ms | CMU programmed |
| link training | `seq/link_training.tsv` | after panel_on | 60-80 ms (one attempt) | HPD high or T2 over |
| video on | `seq/video_on.tsv` | after link_training passed | ~50 ms | link trained |
| backlight on | `seq/backlight_on.tsv` | >= 200 ms after video_on, then the check window | <= 70 ms | video pattern on |
| link monitor, D CRC copy | `seq/link_monitor.tsv` | every 1000 ms while lit; CRC copy whenever the DPLL runs; serves `A0` | - | - |
| panel power-off | `seq/panel_off.tsv` | on request (`C5 11 00`) | ~250 ms | - |
| fault paths | `seq/fault_paths.tsv` | failed bring-up, crash path, safe mode, warm restart | - | - |
| untouched | `seq/panel_untouched.tsv` | - | - | blocks M1a leaves alone |

Every wait longer than 50 us is a kernel timer in a step machine (coding rule 10, design:kernel): the panel service
never busy-waits more than 1 ms, so the watchdog check-in keeps running through the whole bring-up.

Order from round 3: display_power, phase 08, sysclk_txoff, dptx_init, display_freerun (with dptx_cmu inside), then the panel service (`aux_cmu_findings.md` R3.ORDER).

Cold boot, release build, panel present: group A up at about 40 ms, panel VCC at 600 ms (the T6 floor counted from
M0 phase 02), backlight at about 0.95-1.2 s. DEBUG builds add the 2 s hold-off (rule R5) before display_power.

## Panel states (exported in the M1a status block, `debug_panel.md`)

| state | value | outputs | entered | leaves to |
|---|---|---|---|---|
| OFF | 0 | FE21 = 0, FE23 = 1 | after display_freerun at boot (round 3 order sysclk_txoff, dptx_init, display_freerun); from OFF_WAIT | VCC_ON (panel_on) when GA up, RUN clock, CMU programmed (dptx_cmu runs here first when the flag is 0; its lock poll is advisory), T6 and back-off over |
| GA_DOWN | 1 | FE21 = 0, FE23 = 1 | display_power failed (E_GA_FLAG, E_VCCK) or skipped (E_GA_STALE) | OFF via sysclk_txoff to display_freerun when the display_power retry (before phase 08) passes; else none for the rest of the boot |
| OFF_WAIT | 2 | FE21 = 0, FE23 = 1 | any power-off (normal or fault); `C5 11 01` from HELD_OFF or FAULT | OFF when 600 ms passed since the last FE21 = 0 and the back-off (if any) is over |
| VCC_ON | 3 | FE21 = 1, FE23 = 1 | from OFF | LINK_CONFIG after the PHY on, its read-back and the HPD poll; POWERING_OFF (fault off) on E_PHY_RB |
| LINK_CONFIG | 4 | FE21 = 1, FE23 = 1 | start of each attempt | TRAINING; on an AUX failure (E_AUX_D0, E_AUX_CAPS): 5 ms, next attempt (LINK_CONFIG); after 5 failed attempts POWERING_OFF (fault off) |
| TRAINING | 5 | FE21 = 1, FE23 = 1 | link configuration done | VIDEO on a pass; on a failure: 5 ms, next attempt (LINK_CONFIG); after 5 failed attempts POWERING_OFF (fault off) |
| VIDEO | 6 | FE21 = 1, FE23 = 1, P9C_01 = 0x42 | training passed, video on | LIT after >= 200 ms and a passed backlight check; RETRAIN on a link item of the check; POWERING_OFF (fault off) on E_DVS |
| LIT | 7 | FE21 = 1, FE23 = 0 | backlight on | RETRAIN on a link loss or `C5 12`; POWERING_OFF (normal off) on `C5 11 00` |
| RETRAIN | 8 | FE21 = 1, FE23 = 1 | link loss, `C5 12`, failed link check before the backlight | VIDEO; POWERING_OFF (fault off) on the 4th link loss within 60 s or after 5 failed attempts |
| POWERING_OFF | 9 | FE23 = 1 first, FE21 = 0 last | normal off (panel_off, with its waits; `C5 11 00`) or fault off (fault_paths A, no waits) | HELD_OFF after `C5 11 00`; FAULT after the 4th failed bring-up; else OFF_WAIT (with the back-off after a fault off) |
| FAULT | 10 | FE21 = 0, FE23 = 1 | 4th failed bring-up (E_RETRY_LIMIT), E_CLK (round 3: no longer E_CMU), E_PANEL_DATA | OFF_WAIT only by `C5 11 01` (not for E_CLK or E_PANEL_DATA) or a new boot; never VCC_ON directly |
| HELD_OFF | 11 | FE21 = 0, FE23 = 1 | `C5 11 00`; the end of LAB_PARK | OFF_WAIT by `C5 11 01` |
| LAB_PARK | 12 | FE21 = 1, FE23 = 1, P9C_01 = 0x02, PHY on | LAB builds only (`lab.md`): `C5 20 01`, or LAB option bit 6 at an AUX or training failure | normal off (panel_off) to HELD_OFF on `C5 20 00`, `C5 11 00` or 120 s without a LAB command; LINK_CONFIG on `C5 20 02` |

Safe mode (rule R3) stays in GA_DOWN with every gate closed: it runs display_power right after M0 phase 06 and, after a passed
display_power, only the eDP transmitter off (`seq/fault_paths.tsv` F: a warm restart can enter safe mode with the link of
the previous boot still running). The `C5 11` commands per state are in
`debug_panel.md`.

## What the factory firmware trace is for the panel path

- the factory firmware trace runs the bench board's firmware as it was on 2026-12-03: the factory firmware with the user's own byte
  patches. Two of them touch the panel path: the panel delays (T2, T3, T4 = 200 ms, T1 = 10 ms) and the eDP MSA
  ignore enable (DPCD 0x107 bit 7). the factory firmware trace's panel delays are therefore datasheet values, not the unpatched factory
  values (the patch list of the bench board's firmware project).
- the factory firmware trace's fake sink had invented caps (0x001 = 0A, 0x00D = 00). It trained with 0x101 = 84 and no 0x10A write.
  the factory firmware trace repeats the run with the real caps: 0x101 = 04, 0x10A = 02 then 03, alternate scrambler seed. The
  reference build on the real panel reads 0x101 = 04, so the eDP branch is what the hardware
  sees.
- the factory firmware trace registers start at zero: values written by read-modify-write show only the bits the firmware set. Where it
  matters the M1a files give the chip value from the reference build or derive it.
- Polled flags that the emulator does not set (CMU lock P38_D4 bit 7, VCCK ready) end in the factory firmware trace's poll breaker.

## Conventions added for M1a

- `value_kind` `profile`: the value comes from the panel profile; the note names the key and the LP097QX1 value
  is in the `value` column.
- Operation `PORT`: an indexed register port. `target` = `P00:0x002A/0x002B[ii]`: write ii to the address port,
  then the value to the data port. Silma writes the index before every data byte and never relies on the port's
  auto-increment (the factory firmware mixes both).
- Operation `AUXW` / `AUXR`: one native AUX write or read (`aux.md`); `target` is the DPCD address, `value` the
  bytes written or the expected bytes read.
- Times are minimums (kernel timers, design:hal). A `POLL` gives its timeout and what happens on timeout.
