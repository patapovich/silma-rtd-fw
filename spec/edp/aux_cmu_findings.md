# M1a round 3: AUX clock, HPD meaning, CMU lock policy

Round 2 (silma-rtd-fw b2ed5a8) passed every emulator check but failed bench check B1.1: no native AUX request ever
got a reply and the first CMU lock poll of every boot timed out. The
emulator passed because its AUX and CMU models were built from the same spec (circular). This file lists what the
desk comparison of the factory firmware trace (the factory firmware trace), the reference build (reference build on the board and in the emulator),
the register databases and the bench captures found, and what changes in the M1a spec because of it.

Every item is marked **fact** (seen, documented or measured) or **belief** (inferred). Each belief names the bench
experiment that settles it (section "Bench experiments"). The panel sequences in `spec/chip/rl6492/seq/` are the source for
the code; this file gives the reasons and the order of the work.

## Change list

| id | change | files | kind | settled by |
|---|---|---|---|---|
| R3.GDICLK | sysclk_txoff writes the GDI clock divider P80_06 bits 4:0 = 1 1101 (M2PLL / 13 = 26.98 MHz) after the internal clock select, as the factory firmware before its AUX initial | `seq/sysclk_txoff.tsv` step 14a; rule M1A.GDICLK | the write: fact (factory, reference build); that it is the cause of the missing AUX reply: belief | B-AUX-1, B-AUX-2 |
| R3.ADCBG | sysclk_txoff switches the ADC bandgap/MBIAS on (P0_C6 bit 3 = 1, P0_D4 bit 3 = 1), as the factory firmware at every power-up to normal | `seq/sysclk_txoff.tsv` steps 20a-20b; rule M1A.ADCBG | the write: fact; that AUX or the CMU need it: belief | B-AUX-2 (option bit 1), B-CMU-1 |
| R3.ORDER | dptx_init (AUX, HPD, MAC init) runs right after sysclk_txoff and before display_freerun (with dptx_cmu inside), as the factory firmware | `seq/dptx_init.tsv` step 1; `README.md` | choice (no known dependency; removes one difference) | E1a.3 |
| R3.CMU | the boot-time CMU lock poll becomes advisory, as the factory firmware: wait >= 2 ms, watchdog on, poll at most 3 ms, watchdog off, record; no CMU off and no E_CMU fault on a timeout. Panel VCC needs "CMU programmed", not "CMU locked". P38_D4 is read once more after the PHY settle at panel-on (status 0x5D), with the watchdog off | `seq/dptx_cmu.tsv`; `seq/panel_on.tsv` steps 1, 23b; `edp_phy.md`; rule M1A.VCC.ON | the factory firmware procedure and that the factory firmware ignores the result: fact; that the lock is reliable at panel-on: no evidence yet (open); whether the ready bit updates with the watchdog off: open (OF-CMUFLAG) | B-CMU-1, B-CMU-2 |
| R3.HPD | HPD is not a panel-ready signal on this board (it reads high with panel VCC off). Record the HPD state before VCC on (status 0x58), clear the HPD event flags and the AUX PHY flags right before FE21 = 1, record them after the first AUX transaction of the bring-up (0x59-0x5C), and keep the HPD poll only as information | `seq/panel_on.tsv` steps 2b-2f (2b: >= 60 ms after a transmitter clock restart), 25; `seq/link_training.tsv` step 2; `aux.md` | HPD reads high with VCC off: fact (one bench reading, pin register); that the panel's HPD output is not seen at all: belief | B-HPD-1 |
| R3.AUXWIN | the first 0x600 write of a bring-up is repeated every 5 ms until it gets a reply or 250 ms have passed since FE21 = 1 (datasheet T2 max 200 ms plus margin), before the bring-up counts as failed | `seq/link_training.tsv` step 2 | choice (HPD gives no readiness) | B1a.0 |
| R3.STATUS | status block layout 0x03: fields 0x58-0x5F (above), flag bit 7 = CMU programmed, E_CMU information only, FAULT no longer entered by E_CMU; review 2026-12-07: flags 2 (0x4D) bit 5 LAB-dirty, bit 6 GDI clock found kept and cleared before phase 08 | `debug_panel.md` | choice | - |
| R3.PEEK | the GDI and crystal control bytes P80_06, P80_0E, P80_0F become peekable (read only, no gate) | `debug_peek_allow_panel.tsv` row PK.P80.CLK | choice | - |
| R3.LAB | a LAB build (`SILMA_LAB=1`, never a release image) adds live experiment commands, a parked panel state and deferred writes of a short list of eDP transmitter registers | `lab.md`, `debug_lab_write_allow.tsv` | choice | used by B-AUX-2, B-CMU-2, B-HPD-1 |
| R3.EMU | the emulator models must encode what the bench found, with numbers fixed before the next E1a run; the round-2 image must fail E1a.2 against them | `open_facts.md` E1a.2; section R3.EMU | choice (anti-circular) | emulator |
| R3.GDIWARM | before M0 phase 08 powers the M2PLL down, display_power returns the GDI clock to the crystal when a warm restart kept it on the M2PLL (factory order) | `seq/display_power.tsv` steps 29-30; rule M1A.GDICLK; status 0x4D bit 6 | choice (factory order; whether the bit survives a restart is open, OF-GDIKEEP) | B1a.2 (bit 6 after warm restarts) |
| R3.LABFIX | review 2026-12-07: LAB options only at a `C5 03` boot and with the RUN clock; no CMU power or watchdog enable in the LAB write table; `C5 22` always ends with the watchdog off and CMU programmed = 0, new variant v 4; LAB-dirty flag; LAB block not pokeable in LAB builds; `C5 23` checked again on the service's own copy | `lab.md`, `debug_lab_write_allow.tsv`, `debug_poke_allow_lab.tsv`, `debug_panel.md`, rules M1A.LABOPT, M1A.LAB | choice | - |

## R3.GDICLK: the AUX clock

Facts:

| fact |
|---|
| P80_06 (GDI clock divider): bit 4 = clock select (0 = crystal, 1 = crystal x M2PLL M / N / divider), bits 3:0 = divider (reset 1101 = 13), reset value 0x0D. Its description names the blocks it clocks, among them the DP transmitter AUX ("DP Tx Aux"), the DP receiver, the HDMI measurement, CBUS, the audio DAC and the GDI transmit and receive blocks; the same in all four databases |
| The factory firmware writes P80_06 = 0x1D (read-modify-write, mask 0x1F, value 0x10 \|  |
| At power saving the factory firmware returns all of them to the crystal in one step: P0_22 bit 2 = 0, P40_06 = 0D, P40_07 = 04, P80_06 = 0D, P0_0B bit 7 = 1 (10458 ms) |
| reference build writes P80_06 = 1D at 495 ms (row 16587), before its AUX initial (row 16626), and reads 1D while running |
| Silma round 2 never writes P80_06 (seq sysclk_txoff step 21, panel_untouched step 10), so it stays at the reset value 0x0D: the GDI clock is the 14.318 MHz crystal. Not read on the board under Silma (page 80 was outside the peek list) |
| P9D_F4 (AUX transmit clock counter, used while P9D_F1 bit 7 = 0) reads 0x1C = 28 under Silma and under reference build; nobody writes it. P9D_F1 = 0x00 in both |
| P9D_A1: the reply timeout is (count + 1) x 512 periods of a clock the database calls 27 MHz |
| With the panel on, a failed bring-up keeps VCC on 102-103 ms on the board (6 bring-ups) and 77.0 ms in the emulator, which runs the same DEBUG image with the AUX timeout counted at 28 MHz |

Derived: if P9D_F4 divides the GDI clock to the AUX 1 MHz base, the bit clock is 26.98 / 28 = 0.964 MHz
with P80_06 = 1D and 14.318 / 28 = 0.511 MHz with the reset value. The reply timeout is 22 x 512 / 26.98 MHz =
417 us or 22 x 512 / 14.318 MHz = 787 us. The board's extra 25 ms over 5 attempts of 11 hardware requests each is
about 0.45 ms per request, close to 787 - 417 us plus a doubled request time.

Beliefs:

- The DP Tx AUX block runs from the GDI clock, not from the internal clock of P0_22 (which round 2 set). Settles:
  B-AUX-3 (one request without hardware retry: about 0.5 ms with P80_06 = 1D, about 0.9-1.0 ms with 0x0D).
- At 0.51 Mb/s the panel ignores every request: the bit time is about twice the nominal 1 us, outside the AUX
  unit-interval tolerance. The exact limits are still unquoted: no copy of the standard text is at
  hand for this spec; the emulator window of R3.EMU is a until they are. This is the prime explanation of
  P9D_B1 = 03 on every request and P9D_F5 = 00. Settles: B-AUX-1, B-AUX-2.

Change: seq sysclk_txoff step 14a (read back by peek, row PK.P80.CLK). ISP safety: P80_06 is not on any never-write list; the database lists no DDC,
IIC or ISP block among its users; reference build runs with 1D and ISP works while it runs.
Rule M1A.GDICLK: set only in sysclk_txoff step 14a and only after M0 phase 08 passed (the M2PLL runs); cleared in M1a only
by display_power step 30, before phase 08's M2PLL power-down (section "Warm restarts" below); M2 clears it before any later
M2PLL change, as the factory firmware at power saving. LAB option bit 0 skips step 14a; the panel can still be powered then
(rule M1A.VCC.ON: the RUN-clock condition is P0_22 bit 2, with P80_06 bit 4 only when option bit 0 is not in
effect).

### Warm restarts (review 2026-12-07)

| fact |
|---|
| At power saving the factory firmware moves its clock selects to the crystal (P0_22 bit 2, P40_06/P40_07, P80_06 = 0D, P0_0B bit 7) and the MCU clock before it powers the M2PLL down |
| Page 80 is outside group A: the factory firmware writes P80_0B after its group isolation (P0_09, then P80_0B) |
| M0 phase 08 step 2 powers the M2PLL down at every boot that runs phase 08, warm restarts included (`C5 03`, crash path, ISP-halt restart, the flasher's or ISP host's FFEE = 02) |
| P0_22 reads 6B (bit 2 = 0) at sysclk_txoff entry after every restart kind tried (FFEE = 02, cause 1, 2, 3); nothing writes P0_22 between display_power and sysclk_txoff, so bit 2 is 0 at phase 08 step 2 as well |
| Whether P80_06 keeps bit 4 over a restart is not known: round 2 never wrote it and page 80 was not peekable |

Change (factory order): display_power steps 29-30 read P80_06 once after display_power's final result and clear bit 4 (mask
0x10, every boot: a no-op unless a restart kept it) before phase 08; status 0x4D bit 6 records that the read found
bit 4 = 1 (open fact OF-GDIKEEP). No GDI user runs
at that point, and the DDC and ISP slaves are not among the GDI clock's users, so this keeps the clock change clean
rather than protecting the recovery path; bit 4 = 0 is the reset state in which round 2 ran with ISP working.
P0_22 needs no step (fact above; QUESTIONS Q35 closed). P40_06/P40_07 (LAB option bit 2 only) are not cleared: page
40's power domain is not known (OF-P40DOMAIN), and no user of those clocks runs in M1a.

Not changed (input side, M1b): P40_06, P40_07 and P0_0B bit 7 of the same factory step (sync processor, measure and
SCDC clocks; their database descriptions name no DP transmitter block). The LAB option bit 2 adds the first two for
the bench (`lab.md`).

## R3.ADCBG: the ADC bandgap

| fact |
|---|
| P0_C6 bit 3 = ADC bandgap/MBIAS power (reset 0), bit 4 = LDO output pull-low; P0_D4 bit 3 = SOG bias current from the ADC (1) or from POR (0), bit 1 = low standby bias |
| The factory firmware switches the bandgap on in every power-up to normal, outside its VGA support: P0_C6 bits 4:3 = 01, then P0_D4 bits 3 and 1 = 1 and 0 (605 ms, before the CMU at 621 ms and before any AUX request); off at power saving in the reverse order |
| reference build: the same at 495 ms (rows 16660, 16661), 1 ms before its CMU power-up (row 17482); reads P0_C6 = 08, P0_D4 = 48 |
| Silma round 2 never writes them: P0_C6 = 00, P0_D4 = 40 in FAULT |

Belief: the AUX analog or the CMU take a reference current from this bandgap (the AUX block has a separate
switch that lets the power-on-reset logic set its current in power-saving mode, P9D_63 bit 7 = 0 in both builds,
which suggests its normal-mode bias comes from elsewhere). Settles: B-AUX-2 with LAB option bit 1 (skip), B-CMU-1.

Change: seq sysclk_txoff steps 20a-20b, after the eDP pins (the factory firmware writes them after its AUX initial; no dependency
is known in either direction, both come long before the first CMU use and the first AUX request). Rule M1A.ADCBG:
only these bits, only in sysclk_txoff; the ADC channel powers (P0_C6 bits 2:0) and the other P0_D4 bits are never written.

## Other differences on the AUX path (not changed in the release path)

All facts below are register readings or trace writes; whether any of them matters is a belief, ranked by how much
of the failure it could explain.

| rank | difference | Silma | reference build / factory | how it is tested |
|---|---|---|---|---|
| 3 | P40_06, P40_07 (rest of the factory firmware's clock step) | 0D, 0D (reset, not read) | 1D, 14 | LAB option bit 2; B-AUX-1 group c |
| 4 | P10_00, P10_01 (pins 7/8, Type-C SBU): function 03 = DP-Rx AUX0 (reset) | 03, 03 | 00, 00 (input), written at 10 ms | LAB option bit 4; B-AUX-1 group d |
| 5 | P0_0B bits 5:4: clock of the DP-Rx AUX power-saving block ("DP RX AUX" in the database) | 10 (reset) | 00, written by the factory firmware's DP-Rx AUX initial | LAB option bit 3; B-AUX-1 group e |
| 6 | P80_0F bits 4:3 (crystal gain) | reset 07 (not read) | 18, written at 603 ms before the M2PLL | B-AUX-1 group f, only with the user's word: it changes the crystal that the DDC and ISP slaves run on |
| - | P1D_14/15 (GDI bandgap), P6F_26..2A (power groups) | not read | 9E B9; F0 F0 F0 F0 30 | read only in B-AUX-1 (page 6F); page 1D not read (its power group may be off: a stalled read) |

Equal on both sides, so not a cause: every
static register of pages 9C and 9D, among them the AUX enable P9D_A0, the AUX reset control P9D_65 (0x80: bit 7 = 1,
not in reset), the power-saving bias switch P9D_63 (01), the PN swap P9D_F0 bit 0 (0); P0_22 =
6F; P01_C8; the AUX and HPD pin functions P10_36..P10_38 (03); the pin levels FE26/FE27 (00). Silma's transaction
writes equal the factory firmware's in values and order (rows 134304-134316 against the emulator log of the round-2
DEBUG image).

## Status registers, not causes

| register | meaning | Silma (held) |
|---|---|---|
| P9D_F5 | bit 7 AUX PHY interrupt enable (keep 0); bit 6 (read only, write 1 to clear) set when the AUX PHY saw the AUX signal toggle; nobody writes it | 00 |
| P9D_F7 | bit 7 single-ended receive mode (keep 0); bits 3:0 (write 1 to clear) Manchester, stop pattern, sync-end pattern and not-8x data errors | 00 |
| P9D_AF | bits 3:0 retry limit (written 0x0A); bit 5 retrying, bit 4 retry counter reached the limit (both read only) | 3A |
| P38_D8 | bits 7:4 phase computed by the sigma-delta modulator, bits 3:0 F code bits 11:8 as the SSC block reports them (both read only); D8 bits 3:0 = 4 in both, with D9 and DA/DB equal (N.F = 90 / 0x497) | 74 |
| P9C_71, P9C_7A/7B | HPD event flags (write 1 to clear) and the low time of the last HPD pulse (section R3.HPD) | C2, 04 FB |

- P9D_AF = 3A is the frozen state of a request that ran into the retry limit (the held capture stopped the main loop
  before aux.md step 10 wrote P9D_B0 = 00): a symptom.
- P9D_F5 = 00 means the AUX PHY saw no toggle since the chip reset. Whether Silma's own transmit sets it is not
  known (belief: it does not). The LAB AUX probe clears it before a request and reads it after (`lab.md`): bit 6
  still 0 after a request with the panel on means nothing toggled the line at all.
- P38_D8 differs because the phase readback moves; it is not a lead.

## R3.HPD: HPD is no readiness signal

| fact |
|---|
| P9C_70 bit 7 HPD detection enable, bits 6:5 clock divider (01 = /16), bits 4:3 debounce, bit 2 debounced HPD level (read only) |
| P9C_71, write 1 to clear: bit 7 plug seen at once, bit 6 short low pulse (between the 0.5 ms and the 1 ms timer), bit 5 long low pulse (2-10 ms), bit 4 unplug (low > 10 ms), bit 3 low pulse 1-2 ms, bit 2 replug (low > 10 ms, then high), bit 1 first 0 -> 1 after HPD_EN (also cleared by HPD_EN = 0) |
| P9C_7A/7B: low time of the last HPD pulse in HPD timer counts (read only) |
| The factory firmware writes P9C_71 = FE only in its HPD initial (at boot, at resume); reference build at 495 ms (row 16648), 1 s before its VCC on. No AUX code of the factory firmware reads or clears these flags; the HPD interrupt enables P9C_72 stay 00 in all three |
| The factory firmware polls no HPD before its first AUX request: VCC on (4891 ms), PHY on at 4901 ms, first request at 4911 ms (VCC + 20 ms); reference build the same (rows 134146 and 134304, 1503 and 1523 ms) |
| FE28 (pin 85, the eDP HPD input reads 01 under Silma in FAULT with FE21 = 00 for about 97 s, as under reference build with the panel on |
| Held capture: P9C_71 = C2 (bits 7, 6, 1) and P9C_7A/7B = 04 FB (1275 counts), although the panel had been off for minutes in the same boot without unplug (bit 4) or replug (bit 2) flags. Weak evidence: while the panel was off the eDP transmitter clock was gated (panel_off step 12; P01_C8 = 7D in the FAULT sweep), and whether the HPD detector runs without that clock is not known, so the missing flags may only mean that nobody was counting. FE28 (a pin-level read, with FE26/FE27 reading 00) is the stronger evidence |
| Silma's first HPD poll comes 10 ms (VCC settle) + PHY on + 10 ms (PHY settle) after FE21 = 1: the 22 ms of status 0x0C in all 17 bring-ups is that schedule, not a measured HPD time |

Beliefs:

- The HPD input of this board reads high whether or not the panel has VCC (a pull-up or back-feed on the board), so
  P9C_70 bit 2 says nothing about the panel's AUX readiness. Settles: B-HPD-1 (status 0x58 with VCC off, and the
  flags after a VCC on).
- The pending flags do not gate the AUX engine (the factory firmware never checks them). Not tested separately: R3.HPD clears
  them before every VCC on anyway.
- The 1275-count low pulse is a short HPD dip at a VCC on (0.76 ms at 26.98 MHz / 16, 1.42 ms at the crystal / 16;
  the classification as "short" uses the programmed timer counts, so it does not tell the clock).

Changes:

1. panel_on steps 2b-2f (before FE21 = 1, TX_UP = 1): when step 2a had to switch the transmitter clock on (every
   bring-up after a power-off), wait >= 60 ms (2b: longer than the HPD debounce and the longest HPD timer at either
   clock, so a stale level or a flag caused by the clock restart is gone); read P9C_70 into status 0x58 (2c); write
   P9C_71 = FE, P9D_F5 = 40 and P9D_F7 = 0F (2d-2f; write-1-to-clear; bit 7 of each stays 0). each
   bring-up starts with clean event flags, so the record after its first transaction belongs to it.
2. link_training step 2: after the first 0x600 transaction of the bring-up ends (reply or not), read P9C_71, P9C_7A, P9C_7B
   and P9D_F5 into status 0x59-0x5C.
3. panel_on step 25 keeps the poll (it costs nothing and records the level) but no longer stands for the panel's HPD
   time; status 0x0C is "the first poll that read 1". OF-HPDTIME is reopened.
4. R3.AUXWIN: HPD gives no readiness, and the datasheet allows the panel 200 ms from VCC on to HPD (
   T2), so the first 0x600 write of a bring-up is repeated every 5 ms until it gets a reply or 250 ms have passed
   since FE21 = 1. Status 0x5E/0x5F: ms from FE21 = 1 to the end of the first transaction that got any
   reply (ACK, NACK or DEFER). The factory firmware's first request at VCC + 20 ms stays the lower bound (Silma: about 22 ms).

## R3.CMU: the lock poll is advisory

| fact |
|---|
| The factory firmware's CMU procedure: program (621-622 ms), CMU power on (622 ms), wait 2 ticks (1-2 ms), watchdog on (624 ms), poll P38_D4 bit 7, watchdog off (624 ms) |
| The factory firmware's poll is a tight read loop that gives up at the 3rd Timer2 tick edge after its start (its helper counts tick edges and loops while the count is <= the timeout 2): 2-3 ms; the CMU procedure does not use its result: no retry, no CMU off, no error. The CMU stays powered |
| The factory firmware runs the poll only at boot and resume (at 624 ms and at 10521 ms) and only when the CMU is off. At panel on it only sets P01_C8 bit 1 and P55_00 bit 3 (already 1) after the PHY bias (P55_00 bit 7) and LDO (P55_73 bit 6) went on: no watchdog, no poll (rows 134220-134225) |
| From CMU programming to panel VCC: 1.0 s in reference build (rows 17482 to 134146), 4.27 s in the factory firmware trace |
| Both emulators answered the poll as locked (the factory firmware trace's poll breaker; the emu2 model locks after 50 us). No run shows that the factory firmware's poll ever sees bit 7 = 1 on hardware |
| P38_D4: bit 7 clock ready (read only); bits 6:4 watchdog base time in crystal cycles (001 = 200); bits 3:2 ready time (00 = 3 cycles); bits 1:0 reset pulse width (01 = 4 cycles). P38_D5 bit 7 = watchdog enable. The ready bit is named `pll_wd_ckrdy`: it belongs to the watchdog field group (`pll_wd_base_time`, `pll_wd_time_rdy`, `pll_wd_rst_wid`, `pll_wd_en`) |
| The factory firmware turns the watchdog on before every read of the ready bit, and reads it nowhere else |
| On the board, round 2: the first poll of every boot timed out (15 of 15, P38_D4 = 11); later polls either saw ready at the first read or never within 12 ms (about 17 of 45) |
| Held capture (round 2, LINK_CONFIG, PHY up, watchdog off P38_D5 = 00): P38_D4 = 91. The dptx_cmu poll of the same bring-up, in OFF before VCC on (watchdog on, PHY bias and LDO still off), had seen ready at its first read: status 0x0A = 91, 0x0B = 00. The 91 in LINK_CONFIG is that lock, or a value the flag kept; it says nothing about the bias or the LDO. shows only reference build's bias write at its panel-on, no lock read |
| The CMU settings are byte-equal to reference build (P55_03/0D/0E/0F/5D/70/72/73, P38_D4..D6, DD..DF) |

Beliefs:

- A watchdog enabled before the PLL is up keeps resetting it (the base time is 200 crystal cycles, about 14 us);
  the factory firmware's short window (at most 3 ms) limits the damage and its result does not matter. Round 2 held the
  watchdog up to 12 ms and switched the CMU off on a timeout, so the next try started from zero. Settles: B-CMU-2
  (LAB variants with and without the watchdog).
- Open, no evidence either way: whether the CMU lock is reliable at panel-on (the round-3 hope). The held 0x91 does
  not show it (fact above). Settles: B-CMU-1 (training on every bring-up; status 0x5D once OF-CMUFLAG is settled).
- Open (OF-CMUFLAG): whether P38_D4 bit 7 follows the PLL while the watchdog is off. It is a watchdog field and the
  factory firmware always reads it with the watchdog on, so every read with the watchdog off (panel_on step 23b, the LAB samples at
  10 ms, 100 ms and 1 s, the held 0x91) may show a kept value. Without this, B-CMU-2 cannot tell "no lock without the
  watchdog" from "no flag without the watchdog". Settles: B-CMU-2 (the CMU-off read 0x33 and the late-watchdog
  variant `C5 22 04`).

Changes (`seq/dptx_cmu.tsv`, `seq/panel_on.tsv`, `edp_phy.md`):

1. dptx_cmu steps 17-21 as the factory firmware: CMU power on; wait >= 2 ms (kernel timer); watchdog on; poll P38_D4 bit 7 for at
   most 3 ms (reads on every panel-service pass, each pass a busy read loop of at most 1 ms, as close to the factory firmware's
   continuous read as the 1 ms busy-wait limit allows); watchdog off. Record P38_D4 (status 0x0A) and the time of the first ready read (0x0B, 100 us units,
   0xFF = not seen). The result is information only: the CMU stays powered, the software flag "CMU programmed" = 1. The flag
   "CMU locked" (status 0x3F bit 1) only reports the last P38_D4 bit 7 read.
2. E_CMU stays an error code (status 0x04, error count 0x05) but is information only: it is not a failed bring-up,
   causes no back-off and no FAULT. Since Q44 only item 3 raises it: the poll of item 1 runs with
   the watchdog on, where the ready bit always reads 0.
3. panel_on step 23b, after the PHY settle: read P38_D4 into status 0x5D with the watchdog off (information only until
   OF-CMUFLAG is settled; if B-CMU-2 shows a flag that only the watchdog updates, this read gets a short watchdog
   window like dptx_cmu's, as a later spec change). Bit 7 = 0: record E_CMU (information) and go on; a dead link clock
   shows as a clock-recovery failure in training (E_LT_CR), which is a
   failed bring-up, and its fault power-off switches the CMU off, so the next bring-up runs dptx_cmu again.
4. Rule M1A.VCC.ON: "CMU programmed by dptx_cmu since the last CMU off" replaces "CMU locked". Reason: the factory firmware and
   reference build give panel VCC without a lock check, and the panel has no requirement on the link clock before training
   (no maximum for T3, T4, T5).

## Bench experiments

Bench rules as in `spec/open_facts.md` and `open_facts.md` (one tool on the bus; no 0x35 traffic while ISP holds the
MCU; ISP halts restart the firmware, so ISP steps come last; halts >= 1.5 s apart; repeated errno 110: stop and
ask for the 5 V cycle). The LAB commands are in `lab.md`. A LAB option takes effect only at the boot after a `C5 03`
(any other restart invalidates the record: write it again), and measurement runs need LAB-dirty = 0 (status 0x4D
bit 5): invalidate the record (`3B` poke D753 = 00) and send `C5 03` after any LAB command that changed state.

| id | settles | image | steps | result that decides |
|---|---|---|---|---|
| B-AUX-1 | which configuration difference stops the AUX reply, without new firmware | round 2 DEBUG (0xF8602678) or LAB with option bit 0 (GDI clock step skipped; record written, then `C5 03`, LAB block 0x09 = 1) | 1. Panel on and held: round 2 `C5 11 01`, then `80 01` while LINK_CONFIG; LAB `C5 20 01`. 2. Read the status blocks over 0x35, then stop all 0x35 traffic. 3. ONE ISP session (one halt, the firmware restarts at its end): read P6F_26..P6F_2A first (power-group controls), then P80_06, P80_0E, P80_0F, P0_0B, P0_C6, P0_D4, P10_00, P10_01; P40_06/P40_07 only if P6F_26 reads as under reference build (F0), since the power domain of page 40 is not known (OF-P40DOMAIN); never page 1D; native AUX read of DPCD 0x000 (1 byte) with the transaction registers only (as the existing ISP DPCD reader); if it fails, change one group, read again, in this order: a) P80_06 = (P80_06 & E0) \| 1D; b) P0_C6 bits 4:3 = 01, P0_D4 bits 3,1 = 10; c) P40_06/P40_07 bits 4:0 = 1D/14 (only under the page-40 condition above); d) P10_00 = P10_01 = 00; e) P0_0B bits 5:4 = 00; f) P80_0F bits 4:3 = 11 only with the user's word. Stop at the first group that gives a reply | the first group after which the read returns 11 is the cause; none: the cause is outside these registers |
| B-AUX-2 | the round-3 fix on its own image; whether the AUX block depends on P80_06; whether P9D_F4 divides the AUX clock; whether R3.ADCBG is needed | LAB | Every option step: write the options record (`3B` pokes D753-D755), `C5 03` (the record takes effect only at a cause-2 boot), check LAB block 0x03 and 0x09 = 1. 1. Options record invalid (all release steps): `C5 20 01`, then `C5 21 02` and `C5 21 01`. 2. Option bit 0 (P80_06 stays 0x0D, nothing else changes): `C5 20 01`, `C5 21 01`. 3. The same boot, in LAB_PARK: `C5 23 F4 9D 0E` (P9D_F4 = 0x0E), then `C5 21 01`. 4. Option bit 1: as step 1 | Steps 1 and 2 together: a reply in step 1 and none in step 2, with only P80_06 bit 4 different, show that the AUX block runs from the GDI clock (OF-AUXCLK, first half) and that R3.GDICLK fixes OF-AUX-NOREPLY. Step 3 runs with option bit 0, where the GDI clock is the crystal, so a reply shows only that the transmit bit clock is (crystal or GDI clock, here the same clock) / P9D_F4 and that the 0.51 MHz bit rate alone stopped the replies; it cannot tell the crystal from the GDI clock. No reply in step 3 refutes neither: the receive side counts AUX-clock cycles (P9D_F0 bits 7:3 average start position, P9D_F1 bit 7 receive clock select), so decoding with a clock about half as fast may fail on its own; then read LAB 0x1B (P9D_F5 bit 6: the line toggled) and 0x1C (P9D_F7: decode errors): a toggle with decode errors means the panel answered and the decode failed. Step 4 replies: the bandgap is not needed for AUX (OF-ADCBG) |
| B-AUX-3 | the clock of the AUX reply timeout | LAB | `C5 21 80` (one 1-byte read, no hardware retry) with the options record invalid, and again after option bit 0 (record, `C5 03`, `C5 20 01`); LAB block 0x18 | about 0.5 ms with P80_06 = 1D and about 0.9-1.0 ms with 0x0D: the timeout counts the GDI clock; equal times: it counts another clock |
| B-CMU-1 | the advisory poll and the lock at panel-on | round 3 DEBUG, or LAB with LAB-dirty = 0 (status 0x4D bit 5; options record invalid, then `C5 03`) | at least 10 boots (cold after the ISP host's restart, `C5 03`, `C5 01`, ISP halt): status 0x0A/0x0B, 0x5D, 0x4D bits 5-6, the training result | every bring-up trains without E_LT_CR and reaches LIT: the advisory policy holds. 0x5D = 91 counts as a lock at panel-on only after B-CMU-2 has shown that the ready bit updates with the watchdog off (OF-CMUFLAG); until then 0x5D is information |
| B-CMU-2 | whether the watchdog causes the bimodal lock (OF-CMU-LOCK), and whether P38_D4 bit 7 updates with the watchdog off (OF-CMUFLAG) | LAB | in HELD_OFF: `C5 22 00`, `C5 22 01`, `C5 22 02`, `C5 22 04`, five times each; LAB block 0x28-0x34 | First OF-CMUFLAG: 0x33 bit 7 = 1 (CMU off for >= 1 ms): the bit keeps an old value. v 4 with 0x2E bit 7 = 0 (10 ms, no watchdog) and ready at once after the late watchdog on (0x34 bit 7 = 1 or 0x2C <= 1) every time: the bit is updated only by the watchdog logic; reads with the watchdog off (panel_on step 23b, 0x2E-0x30) are then no evidence, and step 23b gets a short watchdog window in a later spec change. 0x2E bit 7 = 1 in v 4: the bit follows the PLL with the watchdog off. Then the watchdog belief, only when the bit follows the PLL: v 1 ready within a few ms every time and v 2 bimodal: the watchdog keeps resetting a PLL that is not yet locked |
| B-HPD-1 | whether the eDP HPD input follows panel VCC | round 3 DEBUG, or LAB with LAB-dirty = 0 | FE28 peeks (pin level; FE26/FE27 for comparison) in HELD_OFF, OFF_WAIT and LAB_PARK; status 0x58 (P9C_70 before FE21 = 1, read >= 60 ms after any transmitter clock restart, panel_on step 2b) and 0x59-0x5B (after the first transaction) on every bring-up; optional, user: the HPD pin at the panel connector on a meter with VCC off | FE28 = 01 with VCC off is the main evidence, 0x58 bit 2 = 1 with VCC off agrees: HPD is no readiness signal on this board (OF-HPDLEVEL). The flags (0x59) are weaker evidence: whether the HPD detector runs while the transmitter clock is gated is not known |
| B-HPD-2 | why reference build reads P9C_71 = 00 | reference build (reference, read only) | 0x35 polls of P9C_70, 71, 7A, 7B and P38_D4, D5 during its first 2 s after a restart | information only. It cannot show whether reference build's boot-time CMU poll sees ready: that poll lasts 2-3 ms (rows 17482-17500, 496-498 ms), shorter than the 0x35 poll interval, so the polls see only the state after it |

Order: B-AUX-2 first (it needs the round-3 LAB image anyway; step 1 may already give the first reply), B-AUX-3 and
B-CMU-1 in the same session, B-AUX-1 only if B-AUX-2 step 1 fails, B-CMU-2 and B-HPD-1 after that, B-HPD-2 any time
the reference build runs.

## Bench results (2026-12-07)

Images: round-3 DEBUG 0x70C33044, release 0x23A34D87 and LAB 0x58DBE2A0. The open facts they settle are marked in `open_facts.md`.

| id | result |
|---|---|
| B-AUX-1 | not run: not needed (B-AUX-2 step 1 got replies) |
| B-AUX-2 | step 1 replies; step 2 (only P80_06 left at 0D) no reply, exactly as round 2 (P9D_B1 03, P9D_F5 00); step 3 (P80_06 0D, P9D_F4 0x0E) replies; step 4 (ADC bandgap steps skipped) reaches LIT at the first attempt. R3.GDICLK is the fix of OF-AUX-NOREPLY; R3.ADCBG is not needed for AUX, training or the CMU |
| B-AUX-3 | partly: with the crystal GDI clock one request without hardware retry ends with the reply-timeout bit 480-490 us after the first busy read (plus one main-loop pass, not measured), and the retry limit of 10 comes about 10 ms after the start (desk value for 14.318 MHz: 10.3 ms). With P80_06 = 1D the panel replies, so no timeout can be timed there |
| B-CMU-1 | PASS: 31 bring-ups, every one trained at the first attempt; the advisory poll always ended with 0x0B = FF; 0x5D = 91 every time |
| B-CMU-2 | the ready bit follows the PLL while the watchdog is off (OF-CMUFLAG settled), and the watchdog on clears it at once and keeps it 0 for the whole window, also for a PLL that read ready just before; it reads 1 again within 5 ms of the watchdog off. Whether the watchdog also resets the PLL is not known; it does not matter, since nothing reads the bit with the watchdog on in a way that decides anything |
| B-HPD-1 | HPD reads high with VCC off (FE28 01, 0x58 bit 2 = 1) and no HPD event follows the VCC on (0x59 00): OF-HPDLEVEL settled |
| B-HPD-2 | not run |

Bench facts for the emulator models (R3.EMU), all `BENCH:B-M1A3-*`:
- AUX: a reply only when GDI clock / P9D_F4 is about 1 MHz (0.96 and 1.02 MHz reply, 0.51 MHz never); the first
  reply 23 ms after FE21 = 1; replies come within the first busy reads (tens of us); without a reply the reply
  timeout and the retry count run on the GDI clock (retry limit about 10 ms at the crystal clock); P9D_F5 bit 6 set
  by a received reply only; P9C_71 stays 00 after the clear before VCC on.
- CMU: P38_D4 bit 7 = 0 while P38_D5 bit 7 (watchdog) = 1, whatever the PLL does; with the watchdog off it follows
  the PLL, which is ready within 2 ms of the CMU power-on and reads 0 with the CMU off.
- HPD: the HPD level reads high with panel VCC off and on (FE28 01, P9C_70 bit 2 = 1).
- D CRC: one value per frame per background: black 00 00 00 00 00 00, red 0D 6B B3 00 00 00, green 51 0D 6B 00 00 00,
  blue 99 C8 C5 00 00 00; DPCD 0x200-0x207 01 00 77 77 01 01 00 00 in LIT, 00 00 77 77 01 00 00 00 at the training end
  before video; 0x210-0x217 cleared by a read.
- Reset: P80_06 bit 4 cleared by the firmware's own FFEE bit 1, kept over an ISP halt.

Open for the spec owner (not changed here):
- Answered (Q44): the dptx_cmu advisory poll with the watchdog on (steps 19-21) can never see ready on
  this board. It stays as the factory firmware's procedure and records 0x0A / 0x0B, but raises no E_CMU; E_CMU comes only
  from the watchdog-off read at panel-on (status 0x5D). Before, every wake from dark logged one E_CMU.
- R3.ADCBG stays a factory step that M1a does not need; keep it or move it to the input side (M1b).
- The two LAB defects of `lab.md` "Bench findings".

## R3.EMU: emulator models

The AUX, CMU and HPD models of the emulator were built from the round-2 spec and passed a firmware that fails on the
board. Required before the next E1a run (`open_facts.md` E1a.2). The numbers below are CHOICEs fixed now, from the
round-2 bench pattern, before any round-3 result: they must not be tuned after a run (anti-circular). After
B-AUX-1/2/3 and B-CMU-2 they are replaced by the found values, in a spec change of their own.

AUX:

- AUX clock f_aux = the GDI clock: 26.98 MHz with P80_06 bits 4:0 = 1D and the M2PLL running, 14.318 MHz with bit 4 =
  0. Bit clock f_bit = f_aux / P9D_F4 (with P9D_F1 bit 7 = 0).
- The sink answers only when 0.83 MHz <= f_bit <= 1.25 MHz (bit time 0.8-1.2 us, a unit interval of 0.4-0.6 us) and
  the AUX block is set up as dptx_init. The window is the model's until the VESA-DP limits are quoted. Round
  2 (0x0D, P9D_F4 = 0x1C: 0.511 MHz) gets no reply; round 3 (0x1D: 0.964 MHz) and B-AUX-2 step 3 (0x0D, P9D_F4 =
  0x0E: 1.023 MHz) get replies. The receive decoding is not modelled (a reply inside the window always decodes), so
  the model cannot show the step-3 decoding risk.
- Reply timeout = 22 x 512 / f_aux (P9D_A1 = 0x95); the request time follows f_bit (request bits / f_bit). With a
  reply, the sink answers the way the real-caps DPCD sink does.

CMU (lock model; follows the round-2 pattern, 15 of 15 first polls of a boot timed out, and about
one in three later polls locked at the first read on the board; the model, which must be deterministic, locks every
second one):

- Power-on count k: 1 for the first CMU power-on (P55_00 bit 3, 0 -> 1) after a chip reset, + 1 at every later one.
- Lock time t_L, counted from the power-on: 5.0 ms for every odd k (k = 1 included), 1.5 ms for every even k. With
  the 2 ms wait before the watchdog, the first poll of a boot never locks and every second later one does.
- Watchdog: while P38_D5 bit 7 = 1 and the PLL is not locked, the watchdog resets the PLL every base time (P38_D4
  bits 6:4; 001 = 200 crystal cycles, 14 us): the lock time starts again, so the PLL does not lock while the
  watchdog stays on. When the watchdog goes off, t_L starts again from that moment. A watchdog switched on after the
  lock leaves the lock alone. CMU off: the PLL unlocks at once.
- No dependence on the PHY bias or the LDO (no evidence for one).
- Ready bit P38_D4 bit 7, two variants; E1a.2 runs both: A ("live", default) = the PLL lock state at every read; B
  ("watchdog only", OF-CMUFLAG) = updated only while the watchdog is on, otherwise the last value, kept also over a
  CMU off.
- Link training's clock recovery passes only with the PLL locked (the lock, not the ready bit).
- Round 2 under this model: the boot poll (k = 1) times out (E_CMU, CMU off); the retry 1 s later (k = 2, t_L 1.5 ms
  < 2 ms) locks before the watchdog goes on and sees ready at its first read; VCC comes on and every bring-up fails
  on AUX (no reply at 0.511 MHz); each fault off and its next dptx_cmu count k on. Round 3: the boot poll (k = 1) times
  out (information only); the PLL locks 5 ms after the watchdog off, long before VCC on; with variant B status 0x5D
  shows the kept 0 (E_CMU, information) and training still passes, because it needs the lock, not the bit.

HPD:

- P9C_70 bit 2 = 1 whether or not VCC is on; flags.
- to reproduce the held capture (P9C_71 = C2, P9C_7A/7B = 04 FB): HPD detection on (P9C_70 bit 7, 0 -> 1)
  with HPD high sets bits 7 and 1; every FE21 0 -> 1 gives one low pulse of 1275 HPD-timer counts (bit 6, P9C_7A/7B
  = 04 FB). Whether that pulse comes from the VCC on or from the clock restart is what B-HPD-1 looks at.
- The HPD detector runs only while P01_C8 bit 1 = 1 (the more hostile reading; then panel_on step 2b matters).

Check: the round-2 DEBUG image (b2ed5a8) must FAIL E1a.2 with these models (in both ready-bit variants), and the
round-3 image must pass in both. The models count as valid only when the round-2 image shows its bench pattern in
them: status 0x0B = FF after the boot poll of every boot, a retry 1 s later that locks (about half of them did on the
board; the model makes it every one), P9D_B1 = 03 on every
transaction, and VCC on for 102 +- 5 ms per failed bring-up (102-103 ms on the board; the
tolerance is a).

## Implementation notes (for the implementer; no new facts)

- `tools/gen_never_write.py` needs rules for the new keys before it accepts the spec (it stops with "spec key ...
  has no rule" otherwise):
  - M1A.GDICLK (0x8006): two writer functions only, the sysclk_txoff clock function (mask 0x1F, value 0x1D, after the RUN
    check, skipped by LAB option bit 0) and the display_power end step (mask 0x10, value 0x00, before phase 08);
  - M1A.ADCBG (0x00C6, 0x00D4): sysclk_txoff only, with the masks of the rule;
  - M1A.LABOPT (0x4006, 0x4007, 0x000B, 0x1000, 0x1001): the LAB option functions only, compiled only with
    `SILMA_LAB=1`, called only after the RUN check and only when the options record took effect;
  - M1A.LAB (structure rule): the LAB table rows only, from the panel service, never from an ISR; no row on P38_D5 or
    P55_00 bit 3 (the gate below checks this).
- `tools/gates/gate_dbgallow.py`: P80_06, P80_0E, P80_0F (row PK.P80.CLK) go into its `GATE_FREE` list, like the
  page 00 power controls (page 80 now appears only in `spec/chip/rl6492/regs.tsv`, so check PK-GATE fails without
  them). The LAB write table needs a generator of its own and an image check, as the gate does for the poke table:
  rows only on pages 9C, 9D, 38, 55; no never-write target; no P38_D5 bit 7 and no P55_00 bit 3 in any mask.
  `tools/gen_debug_tables.py` reads `spec/chip/rl6492/debug/edp/debug_poke_allow_lab.tsv` (row PO.NO.LABBLK) only for LAB builds.
- Build: `SILMA_LAB=1` only with `DEBUG=1` (the build stops otherwise); build flags bit 2; the image gate refuses LAB
  content under the release name (`lab.md`, "Build rules"). `docs/DECISIONS.md` needs a row for the LAB build
  (decision owner; `docs/` is outside this spec).
- Status block layout 0x03 (`debug_panel.md`): the bench reader must learn 0x58-0x5F, flag bit 7, 0x4D bits 5 and 6;
  the LAB block D8C0-D8FF with 0x09 and 0x33-0x34 (`lab.md`).
- LAB options record: take effect only at reset cause 2 and with the RUN clock; invalidate (D753 = 0x00) at any other
  cause; LAB block 0x03 and 0x09 (`lab.md`).
- `C5 23`: the INT1 handler keeps the arguments in the debug slave's linker-XRAM variables; the panel service copies
  them with INT1 masked and checks the copy again (state, GA_UP, row, row gate) before the write (`lab.md`).
- panel_on step 2b: the 60 ms wait after a transmitter clock restart (kernel timer, state OFF).
- display_power steps 29-30: one read and one read-modify-write of P80_06 (mask 0x10, value 0x00) per boot, after display_power's final
  result and before phase 08, never in safe mode; the flag of 0x4D bit 6 when the read found bit 4 = 1.
- Order: sysclk_txoff, dptx_init, display_freerun (dptx_cmu inside). dptx_init's efuse read stays in dptx_init.
- Emulator: the models of R3.EMU before the next E1a run; keep the golden tests intact.

### Emulator allowlist rows (emu2 `reference run/allow/m1a_vs_ora.tsv` and `m1a_vs_ven.tsv`)

The round-3 writes before panel VCC differ from both references, and neither allowlist has rows for them yet. reference build
writes P9C_71 = FE once, in its HPD initial at 495 ms, and never writes P9D_F5 or P9D_F7;
the factory firmware (`VEN-M1`, the factory firmware trace) writes P9C_71 = FE in its HPD initial and never writes P9D_F5
or P9D_F7. Silma writes P9C_71 = FE in dptx_init (step 21) and again in panel_on step 2d: in the first bring-up both land in
segment `panel_on`, so the merged sequence equals the reference and needs no row; later bring-ups repeat it. Rows to
add to both files (columns kind, segment, key, ref, test, reason, tag), each citing the spec:

| kind | segment | key | ref | test | reason |
|---|---|---|---|---|---|
| extra | panel_on | 9DF5 | - | 40 | panel_on step 2e clears the AUX PHY toggle flag before FE21 = 1 (write 1 to clear, bit 7 = 0), so the record after the first transaction belongs to this bring-up; neither reference writes the register |
| extra | panel_on | 9DF7 | - | 0F | panel_on step 2f clears the AUX PHY receive error flags before FE21 = 1 (as 9DF5) |
| seq | * | 9C71 | FE | FE | panel_on step 2d clears the HPD event flags before every FE21 = 1; the references clear them only in their HPD initial (one write per boot) |
| aux | trained | DPCD:00600 | - | * | R3.AUXWIN: the first 0x600 = 01 write of a bring-up is repeated every 5 ms until a reply or 250 ms after FE21 = 1; the references send it once |

The rows are written for a run whose first bring-up passes (the E1a.2 case); a run with failed bring-ups adds
milestones of its own and is judged on its failure path (E1a.4), not on these rows. The 9C71 and aux rows stay
unused when the first request gets a reply (specdiff lists unused rows; it does not fail on them). Pages 00, 01 and 80 (P0_22, P0_C6/P0_D4, P01_C8, P80_06) are in the system, input and display
blocks, where the references write the same values. One more row for the
system block, since display_power step 30 rewrites P80_06 before sysclk_txoff step 14a (the spec player's log shows 0D, then 1D, on
a cold boot):

| kind | segment | key | ref | test | reason |
|---|---|---|---|---|---|
| seq | * | 8006 | 1D | 1D | display_power step 30 clears the GDI clock select once per boot before M0 phase 08 (factory order before an M2PLL power-down; a rewrite of the reset state on a cold boot); sysclk_txoff step 14a then writes 1D as the references do |

Checked 2026-12-07 with the spec player's log of this spec against in the M1a scope (P36, P38, P39, P55,
P9C, P9D, FE21, FE23, aux): without new rows 11 differences are not allowed; the two `extra` rows above remove the
two round-3 ones (P9D_F5, P9D_F7, segment `panel:panel_on`). The other nine come from the one link-monitor pass the
spec player plays after the backlight (link_monitor: DPCD 0x200-0x207 read once per second while lit), which the reference
log, ending 2 ms after its backlight on, does not have; they were there before round 3 (the same nine with the spec
of eed1019) and need these rows (both files):

| kind | segment | key | ref | test | reason |
|---|---|---|---|---|---|
| * | tail | 9DA3-9DB1 | - | * | the link monitor (link_monitor) reads DPCD 0x200-0x207 once per second while lit; the reference log ends 2 ms after its backlight on |
| aux | tail | DPCD:00200 | - | * | the link monitor's lane-status read (link_monitor), as above |

With all seven rows the spec player's log passes against in that scope (unused: the 9C71, 0x600 and 8006
rows, as expected for a first bring-up that passes and for a scope without page 80). Against `VEN-M1` (information only in
E1.1) one older difference stays: the factory firmware trace's tail toggles FE23 1342 times after its backlight on, Silma leaves it 0; it
is not a round-3 matter.
