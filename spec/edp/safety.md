# M1a safety: outputs per state, never-write rules, failures, resets

Panel VCC (FE21) and the backlight enable (FE23) become firmware-controlled in M1a. Recovery rule R1 (the DDC ISP
slave 0x4A keeps working in every state) is unchanged: M1a writes none of the R1 registers and adds none to the
ISR paths except the gate tests (`GA`, `TX`, `DCLK`) and the `A0` state write. The one clock M1a changes that ISP
could depend on, the internal clock select P0_22 bit 2, is the factory firmware's state at every boot and the reference
build's running state, in which ISP works. Round 3 adds the GDI clock P80_06 = 0x1D and
the ADC bandgap (P0_C6/P0_D4): the same argument holds (factory and reference build state, ISP works; the database
names no DDC, IIC or ISP block among their users), and none of them is on a never-write list. Before M0 phase 08 powers the M2PLL down, display_power steps 29-30 return the GDI clock to the crystal if a warm restart kept it
on the M2PLL (the reset state, in which round 2 ran with ISP working). The crystal gain
P80_0F, which the factory firmware also writes, is not written: it changes the crystal that the DDC and ISP slaves run on
(open fact OF-XTALGAIN).

## Allowed outputs per panel state

| state (README) | FE21 | FE23 | P9C_01 | group-A access |
|---|---|---|---|---|
| boot until display_power | 0 (crt0 step 10c, phase 02) | 1 (crt0 step 10b, phase 02) | not touched | none (display_power's ready check is the first) |
| safe mode | 0 (crt0, phase 02) | 1 (crt0, phase 02) | 0x02 by the safe-mode transmitter off (seq fault_paths F) after a passed display_power; else not touched | display_power, then the transmitter off only; GA_UP, TX_UP, DCLK_UP stay 0 (no peek of group A) |
| GA_DOWN | 0 | 1 | not touched | none |
| OFF, OFF_WAIT, HELD_OFF, FAULT | 0 | 1 | 0x02 (sysclk_txoff safe-off, any power-off) | allowed (GA_UP) |
| VCC_ON, LINK_CONFIG, TRAINING | 1 | 1 | 0x02 (idle) or training patterns through P38 | allowed |
| VIDEO, RETRAIN | 1 | 1 | 0x42 (VIDEO) / 0x02 (RETRAIN) | allowed |
| LIT | 1 | 0 | 0x42 | allowed |
| POWERING_OFF | 1 then 0 (last step) | 1 (first step) | 0x02 after 200 ms (normal off) or at once (fault off) | allowed |
| LAB_PARK (LAB builds) | 1 | 1 | 0x02 (idle) | allowed; LAB writes of `debug_lab_write_allow.tsv` only (`lab.md`) |

## Rules (rows `M1A.*` of `never_write.tsv`, static and emulator checks)

| key | rule | reason |
|---|---|---|
| M1A.BL.ON | FE23 = 0 only at the end of the backlight check window (VIDEO -> LIT): FE21 = 1, P9C_01 written 0x42 >= 200 ms earlier and reading 0x42, HPD high, timing generator and DPLL running, a D V sync event seen, no eDP FIFO error flag, DPCD 0x202-0x204 trained, all within <= 70 ms | datasheet T8; a lit backlight without a valid picture shows garbage, and P9C_01 alone reads 0x42 even when no frame is sent |
| M1A.BL.FIRST | every path that writes FE21 = 0 writes FE23 = 1 first (crt0 steps 10b-10c, M0 phase 02, normal off, fault off); the crash path and the deliberate reset write FE23 = 1 and never FE21 (rule M1A.RST.VCC), so the backlight is off there before VCC goes off at the chip reset or in the next crt0 | the backlight must never be on without panel VCC; datasheet T9 |
| M1A.VCC.ON | FE21 = 1 only from OFF, with GA_UP, the RUN clock (sysclk_txoff step 12 found it and step 14 set P0_22 bit 2; P80_06 bit 4 set by step 14a, except when LAB option bit 0 skipped that step), the CMU programmed by dptx_cmu since the last CMU off or LAB CMU restart (`C5 22` leaves the flag 0) (round 3: its lock poll is advisory), no hold (HELD_OFF), the back-off over and >= 600 ms since the last FE21 = 0 (M0 phase 02 counts). FAULT, HELD_OFF, OFF_WAIT and LAB_PARK never go to VCC_ON directly | datasheet T6; the link clock runs before the PHY needs it (the factory firmware and reference build give VCC without a lock check) |
| M1A.RST.VCC | the crash path and the deliberate reset (the functions that write the soft reset, FFEE bit 1) never write FE21 | a chip reset returns FE21 to 1 and page 10 to 00 (pin 78 an input on the board's unknown pull of Panel_ON); a FE21 = 0 before the reset gave off, on again during the restart (pull-up, or page 10 kept), then off in crt0: a VCC dip shorter than T7 and a broken T6 (OF-VCCGLITCH, hardware review 2026-12-06). Without it every reset gives one VCC-off edge |
| M1A.CRT0.PINS | crt0 writes FE23 = 0x01, FE21 = 0x00, P10_33 = 0x02, P10_31 = 0x01 in this order right after its snapshot (seq crt0 steps 10b-10e), before its first call (phase 01) | the panel pins are safe a few microseconds after any reset instead of 3.85 ms later in phase 02: after an ISP-halt restart of a lit panel (pins kept) and after a chip reset (pin 78 an input) |
| M1A.PIN78 | P10_31 (pin 78 function) stays 0x01 (push-pull) | as M0 |
| M1A.PIN79 | P10_33 stays 0x02 (open drain); never 0x01 or an alternate function | the pin drives a transistor base; the test bus toggles BL_EN |
| M1A.EDPPINS | P10_20..P10_29 only 0x04, P10_36..P10_38 only 0x03, written only in sysclk_txoff | main-link, AUX and HPD functions of the eDP pins |
| M1A.AMP | FE24 and P10_34 not written by M1a | the amplifier stays muted |
| M1A.XTALSEL | P0_09 bit 3 never changed: every P0_09 write is a read-modify-write whose mask excludes bit 3 | bit 3 moves the crystal clock between the external crystal and the internal oscillator: the clock that the DDC debounce, watchdog and ISP use |
| M1A.GAOFF | P0_09 bits 5:4 never 0, P0_09 bit 1 never 1, P0_F0 bits 5:4 never 0 in M1a (no group-A power-down or isolation) | power saving is M2 |
| M1A.OTHERGROUPS | P0_F0 bits 2:0, P0_F1, P6F_26..P6F_29, P80_0B not written | Type-C, USB3, DP PHY, HDMI (ADI) and HDCP 2.2 groups are not M1a's |
| M1A.DISPTYPE | P39_00 bits 2:0 only 001 (ready check) or 100 (eDP, read-modify-write with mask 0x07 that keeps bits 7:3); never 010 (Hi-Z) or reserved codes | the transmitter output mode |
| M1A.SYSCLK | P0_22 bits 6:3 only 1101; bit 2 never cleared in M1a (seq sysclk_txoff step 13 keeps it as found, step 14 sets it); written only in sysclk_txoff and only after M0 phase 08 passed; bits 1:0 never written. Bit 2 read 0 at sysclk_txoff entry after every restart kind tried, so phase 08 never powers the M2PLL down under it (QUESTIONS Q35 closed) | the internal clock comes from the M2PLL while bit 2 = 1 (round 3: the AUX block runs from the GDI clock, M1A.GDICLK; which clock the HPD timers count is open, OF-AUXCLK) |
| M1A.GDICLK | two writers: sysclk_txoff step 14a sets bits 4:0 = 0x1D (read-modify-write, mask 0x1F) after M0 phase 08 passed, unless LAB option bit 0; display_power step 30 clears bit 4 (mask 0x10) once per boot before phase 08, a no-op unless a warm restart kept it set (then status 0x4D bit 6, open fact OF-GDIKEEP). No other write in M1a | the DP Tx AUX clock (round 3). Phase 08 powers the M2PLL down at every boot, so the GDI clock goes to the crystal first, in the factory firmware's order (P80_06 = 0D before the M2PLL power-down); M2 clears bit 4 before any later M2PLL change, as the factory firmware at power saving |
| M1A.ADCBG | P0_C6 bits 4:3 only 01 and P0_D4 bits 3,1 only 10, only in sysclk_txoff; the ADC channel, clock, SOG and LDO powers never written | the bandgap reference only (round 3) |
| M1A.LABOPT, M1A.LAB | LAB builds only (`SILMA_LAB=1`, DEBUG): the option steps write P40_06/P40_07/P0_0B/P10_00/P10_01 with the factory firmware values only, only with the RUN clock, and only from an options record read at a `C5 03` boot (invalidated at any other restart); LAB register writes only the rows of `debug_lab_write_allow.tsv` (pages 9C, 9D, 38, 55; no clock select, divider or PLL power or enable: the eDP link PLL power and its watchdog enable only through `C5 22`, which ends with the watchdog off and CMU programmed = 0), in LAB_PARK or HELD_OFF, from the main loop, checked again on the service's own copy; every LAB state change sets LAB-dirty (status 0x4D bit 5); release images hold no LAB code | live experiments must not reach the recovery path or the panel power sequence (`lab.md`) |
| M1A.M2PLL | P01_E0..P01_E5 not written by M1a | the RUN MCU clock and the internal clock come from it; it sits next to the DPLL registers M1a writes |
| M1A.EFUSE.LOCK,.PROG,.ADDR | P24_A0 never written; P24_A3 bit 7 never 1 (bits 7:5 only 010); P24_A1/A2 only inside the dptx_init read; P24_A4..P24_B5 never written | the unlock code and program enable burn efuse bits for good |
| M1A.AUXCTL | P9D_A3 bits 7:6 never 1; bit 0 written 1 only as the start edge after a 0, with the request set | a stray start resends the previous request |
| M1A.DPCDW | AUX native writes only to 0x600 (value 01), 0x100 (0A), 0x101 (04, or lanes \| EF << 7), 0x102-0x106, 0x107, 0x10A (02, 03); I2C-over-AUX only to read the EDID at 0x50: reads, and a write of the one address byte 00 that says more is to come (`panel_id.md`); `A0` reads only |  |
| M1A.PWM | FF3A-FF53, FF48 not written; FFF2 stays as M0 | the board routes no PWM output to the backlight adapter; FFF2 bits 7:6 are an R1 rule |
| M1A.ISR | no ISR writes FE21, FE23, a page M1a uses or the eDP pin functions, with these exceptions: the edges of the software PWM on FE23 (`bl_edge_at`, `bl_edge_now`), the INT2 crash path's FE23 = 1 (never FE21, rule M1A.RST.VCC), and the INT1 debug slave's DEBUG poke of P36_2C (values 0x00, 0x08, 0x88, row PO.P36.DCRC, `DCLK` gate). INT1 also writes the `A0` request block, which is RAM | one owner (the panel service); the crash path only switches outputs off; the P36_2C poke only selects which CRC the result registers show |

## Failure handling

All waits are kernel timers; the panel service never blocks the main loop for more than 1 ms, so the watchdog keeps
being kicked through every failure path.

| failure | action | then |
|---|---|---|
| display_power power flag missing (E_GA_FLAG) | no ready check, no group-A access; GA_DOWN | display_power again after 1 s once, before M0 phase 08; then GA_DOWN for the boot |
| ready check failed (E_VCCK) | no further group-A access; GA_DOWN | display_power again after 1 s once, before M0 phase 08; then GA_DOWN for the boot |
| display_power breadcrumb open from two boots in a row (E_GA_STALE) | skip display_power this boot (two earlier boots hung in a group-A access between the ready check and OFF); GA_DOWN | the stale boot closes it: the next boot (any reset) runs display_power again |
| no RUN clock (E_CLK) | sysclk_txoff safe-off and pins only; FAULT | the next boot with the RUN clock |
| CMU lock not seen (E_CMU) | round 3: information only. Raised only at panel-on (panel_on step 23b, watchdog off): the bring-up goes on. The dptx_cmu poll (watchdog on) records 0x0A / 0x0B and raises nothing: the bit always reads 0 there (Q44); watchdog off after it, the CMU stays on | a dead link clock fails clock recovery (E_LT_CR): a failed bring-up, whose fault off switches the CMU off; the next bring-up runs dptx_cmu again |
| PHY read-back differs (E_PHY_RB) | fault power-off | counted as a failed bring-up (back-off) |
| HPD timeout (E_HPD) | go on with the AUX power-up (as the factory firmware) | - |
| no AUX reply to the first 0x600 write of a bring-up | repeat it every 5 ms (not an attempt) until a reply or 250 ms after FE21 = 1 (round 3, R3.AUXWIN: HPD gives no readiness on this board) | then E_AUX_D0 as below |
| AUX failure in link configuration (E_AUX_D0, E_AUX_CAPS) | the attempt fails without training-end steps | next attempt after 5 ms (up to 5) |
| AUX failure in training (E_AUX_LT), training failure (E_LT_CR, E_LT_EQ) | end steps (0x102 = 00 once, idle, BIST off; no scrambler change) | next attempt after 5 ms (up to 5) |
| the panel's data in the image are damaged or out of bounds (E_PANEL_DATA, `panel_block.md`) | sysclk_txoff safe-off and pins only; the supply never on | FAULT at once; only another image ends it |
| the panel's own data name another panel, in two reads (E_PANEL_ID, `panel_id.md`) | fault power-off, the backlight never on | FAULT at once: no back-off, no wake from power saving |
| the panel's own data cannot be read | go on: a good pair never goes dark for a failed read | - |
| AUX engine stuck after an abort, twice (E_AUX_STUCK) | fault power-off | counted as a failed bring-up |
| AUX or training failure with LAB option bit 6 (LAB builds) | LAB_PARK instead of the fault power-off (`lab.md`) | ends in the normal off after 120 s without a LAB command |
| 5 attempts failed | fault power-off (POWERING_OFF without waits): FE23 = 1, idle pattern, transmitter off, FE21 = 0 | OFF_WAIT with the back-off 1 s, 2 s, 4 s before bring-up 2, 3, 4 (each >= T6); the 4th failed bring-up: FAULT |
| backlight check: no D V sync, timing generator or DPLL stopped (E_DVS) | no backlight; fault power-off | counted as a failed bring-up |
| backlight check: FIFO error flag (E_FIFO), lane status bad, P9C_01 or HPD wrong | no backlight; retrain path | retrain limits below |
| link lost while LIT (E_LINK_LOST) | FE23 = 1 first, idle pattern, retrain (with the HPD wait and T3 when HPD was low) | at most 3 retrains in any 60 s window; the 4th link loss within it, or 5 failed attempts of one retrain: fault power-off counted as a failed bring-up |
| FAULT | FE21 = 0, FE23 = 1, LED state unchanged (RUN; the fault blink with E_CLK and E_PANEL_DATA), status error E_RETRY_LIMIT, E_PANEL_ID, E_PANEL_DATA or E_CLK (round 3: not E_CMU) | `C5 11 01` (DEBUG; not for E_CLK or E_PANEL_DATA) goes to OFF_WAIT, or a new boot |

The failed-bring-up counter (status M1a 0x40) is cleared after 60 s spent in LIT without a break and by `C5 11 01`
(isolated link losses hours apart never add up to FAULT). The retrain window is a sliding 60 s window, cleared at every VCC on (seq panel_on step 3): each bring-up gets up to
3 retrains of its own (a new bring-up starts from a powered-off panel). With no HPD a bring-up then takes about
2.1 s (one training plus three retrains), and the board reaches FAULT about 17.5-19.5 s after the first VCC on
(emulator, E1a.6).

The firmware never resets itself because of a panel failure: the panel is an output, and the recovery path does not
depend on it.

## Crash path, deliberate reset, safe mode

| path | M1a addition |
|---|---|
| INT2 crash path | right after its first write (FF2E = 0x18, SCL release), and before the crash record: FE23 = 0x01 only. MCU pin register only: no scaler page (group A may be the cause of the hang), no wait. FE21 is not written (rule M1A.RST.VCC): panel VCC stays on with the backlight off until the chip reset about 5 ms later, then goes off once, at the reset (pin 78 an input, if the board pulls Panel_ON low) or in the next crt0 |
| deliberate reset (`C5 03`, safe-mode request) | before the debug slave is parked: FE23 = 0x01 only; FE21 is not written (as the crash path) |
| hardware watchdog reset, power loss | no firmware action possible: the chip resets FE21 and FE23 to 1 and the page-10 pin functions to 00: pin 79 is high impedance (backlight off) and pin 78 follows the board's pull of Panel_ON until crt0 drives it 0 (seq crt0 steps 10b-10e, a few microseconds after the code starts). With a pull-up a panel that was off gets VCC for that restart window (about 1.5 ms, belief); the pull is not known (open fact OF-VCCGLITCH) |
| warm restart (ISP halt) with the panel lit | the pins and their functions survive the halt; crt0 writes FE23 = 0x01 then FE21 = 0x00 a few microseconds after the restart (seq crt0 steps 10b-10e), phase 02 writes them again; sysclk_txoff switches the transmitter off about 15-40 ms later (`seq/sysclk_txoff.tsv`) |
| safe mode | no bring-up: display_power runs right after M0 phase 06 and, if it passed, the safe-mode transmitter off (seq fault_paths F: sysclk_txoff steps 3-10, panel_off steps 7-12, breadcrumb closed), because a warm restart can enter safe mode with the link of the previous boot still running (ISP review 2026-12-06); GA_UP, TX_UP, DCLK_UP and `PS_A0` stay 0; FE21 = 0, FE23 = 1 from crt0 and phase 02; `A0` answered with state 5 by the INT1 handler; `C5 10/11/12` refused. display_power failed or skipped: group A untouched |

The crash path writes nothing else of M1a. It does not idle the link first: a VCC cut with the link running is
what a power loss does as well, and the panel tolerates it (the reference build's off/on cycles;
open fact OF-PANELLINK-WARM).

## M0 files that M1a needs changed (owned by M0 close / the M1a implementer)

Still open after the M0 close commits of 2026-12-06 (the M0 code writes FE21 before FE23 in phase 02).

| file | change | reason |
|---|---|---|
| `seq/gpio_safe.tsv` | write FE23 = 0x01 (step 8) before FE21 = 0x00 (step 7) | an ISP-halt restart keeps a lit panel's FE21 = 1 / FE23 = 0; rule M1A.BL.FIRST |
| `seq/reset_paths.tsv` | add FE23 = 0x01 to the crash path (after FF2E) and to the deliberate reset (before the park); FE21 is not written there (2026-12-06, OF-VCCGLITCH, rule M1A.RST.VCC) | rule M1A.BL.FIRST; this section |
| `seq/boot_order.md` | M1a display_power (and its retry) runs between phase 07 and phase 08, phase 08 waits for its result; sysclk_txoff runs right after phase 08; the panel service starts after sysclk_txoff | `power_domain.md` (factory order: group A on the crystal clock) |
| crt0 snapshot | add FE21, P10_31 and P10_33 to the snapshot (OF-VCCGLITCH, OF-SCALER-RESET); crt0 clears GA_UP, TX_UP, DCLK_UP and PS_A0; then (2026-12-06) crt0 writes FE23 = 0x01, FE21 = 0x00, P10_33 = 0x02, P10_31 = 0x01 (seq crt0 steps 10b-10e, rule M1A.CRT0.PINS) | open facts; `debug_panel.md`; hardware review 2026-12-06 |
| `debug_slave.md` | status block 0x30-0x3F stays reserved; M1a block at D840-D89F, AUX block at D8A0-D8BF; poke scratch D8C0-D8FF, DA00-DFFF; display_power breadcrumb D750-D752 in the no-init list; command `A0`; `C5 10/11/12` | `debug_panel.md`; `power_domain.md` |
| `debug_peek_allow.tsv`, `debug_poke_allow.tsv` | merge the M1a rows with the `gate` column (generator and gate `dbgallow` learn the gates GA, TX, DCLK) | `debug_panel.md` |
| `never_write.tsv` | rows PANEL and BL become the state rules M1A.VCC.ON / M1A.BL.ON / M1A.BL.FIRST; add the other M1A rows | `never_write.tsv` |
| `irq.tsv` | no new interrupt in M1a: P9C_72 (HPD IRQ enables) = 0x00, P9D_B2 (AUX IRQ enables) = 0x00, INT0 stays off | `seq/dptx_init.tsv` |
