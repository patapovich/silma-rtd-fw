# eDP transmitter: link clock, PHY, lanes

The RL6492 drives the eDP panel through its combined LVDS/eDP transmitter (pages 38, 39, 55) and the eDP MAC
(pages 9C, 9D). All of it is in group A (`power_domain.md`).

## Link clock (CMU), `seq/dptx_cmu.tsv`

The link clock PLL ("CMU", page 55 analog + page 38 control) runs at the link bit rate from the crystal.

| fact |
|---|
| The factory firmware programs the CMU as the first part of setting the display clock in its free-run set-up (621-624 ms), long before panel VCC; the same function skips the CMU when it is already powered (P55_00 bit 3 = 1) |
| P55_73: bit 0 = DP mode of the CMU (1), bit 7 = reference clock (0 = crystal), bit 6 = transmitter LDO power, bits 5:4 = LDO voltage (11 = 2.0 V, reset) |
| P38_D6 bit 5 = N.F set by firmware (manual) for debug; 0 for normal use |
| P38_D5: bit 7 = CMU watchdog enable, bit 6 = centre spread, bit 5 = SSC enable, bit 4 = SDM order, bit 3 = SSC wave |
| P38_D4 bit 7 = CMU clock ready (read only); bits 6:0 watchdog timing (reset 0x11) |
| Settings: P55_72 bits 3:0 = 0 (pre and feedback dividers /1); P55_0E bits 7:2 = 111111 (both LDOs 2.0 V); P55_5D bits 7:3 = 11111 (clock duty 4/6), bits 1:0 = 00 (1.5-3 GHz output range); P55_03 bits 2:1 = 10 (large Kvco, CCO); P55_0D bit 4 = 1 (4 pF), bits 7:5 = 111 (17 kOhm), bits 3:0 = 1110 (charge pump); P55_0F bit 0 = 1 (2nd-order filter); P55_70 bits 3:0 = 0011 (use the PI, PI current 3) |
| N.F code: N = f / (2 x f_xtal) - 4 (integer part), F = (f mod (2 x f_xtal)) x 4096 / (2 x f_xtal), f_xtal = 14 318 kHz, f = link bit rate in kHz. Registers: P38_DF = F[7:0]; P38_DE = N[3:0] << 4 \| N[8:4] (bit 7 written 1, reads 0) |  |
| HBR (2 700 000 kHz): N = 94 - 4 = 90 (0x5A), F = 8216 x 4096 / 28636 = 1175 (0x497): DD DE DF = 85 A4 97 |
| RBR (1 620 000 kHz, not used in M1a): N = 56 - 4 = 52 (0x34), F = 16384 x 4096 / 28636 = 2343 (0x927): DD DE DF = 83 49 27 |
| Lock: CMU power on (P55_00 bit 3 = 1), wait 2 ticks (1-2 ms), watchdog on (P38_D5 bit 7 = 1), poll P38_D4 bit 7 until the 3rd tick edge after the poll started (the helper loops while the counted edges are <= its timeout 2: 2-3 ms), watchdog off; the result is not used |

The factory firmware does not use the result of its lock poll: no retry, no CMU off, no error; the CMU stays powered
. The factory firmware polls only at boot and resume, about 1 s (reference build) to 4.3 s (the factory firmware trace) before panel
VCC, and at panel on it only sets P55_00 bit 3 again after the PHY bias and LDO went on, with no watchdog and no poll.
No reference run shows the boot-time poll passing on
hardware: both emulators answered it. On the board, round 2's poll never saw ready at the first poll
of a boot. The CMU read 0x91 (ready) in the held panel-on state with the watchdog off,
but the dptx_cmu poll of that same bring-up had already seen ready at its first read, in OFF,
with the watchdog on and the PHY bias and LDO still off (status 0x0A = 91, 0x0B = 00): the 0x91
is that lock, or a kept flag, and says nothing about the bias or the LDO.

P38_D4 bit 7 is `pll_wd_ckrdy`, one of the CMU watchdog fields (`pll_wd_base_time`, `pll_wd_time_rdy`,
`pll_wd_rst_wid` in P38_D4, `pll_wd_en` in P38_D5), and the factory firmware reads it only with the watchdog
on. Whether it follows the PLL with the watchdog off is open fact OF-CMUFLAG (LAB `C5 22 04` and the CMU-off read,
B-CMU-2).

Silma, round 3 (`aux_cmu_findings.md` R3.CMU; unless marked):

- dptx_cmu always programs the CMU from off. The factory firmware's skip when P55_00 bit 3 is already 1 is not used: after a warm
  restart that bit can be left over from the earlier boot (rule R6). The sysclk_txoff safe-off and every power-off switch
  the CMU off first; if dptx_cmu still finds bit 3 = 1, it switches it off before it programs.
- The lock poll is advisory, as the factory firmware: CMU power on, wait >= 2 ms, watchdog on, read P38_D4 bit 7 for at most
  3 ms, watchdog off; record P38_D4 (status 0x0A) and the first-ready time (0x0B). Not ready: no error code (Q44,
  with the watchdog on the bit always reads 0) and the CMU stays on.
- Software flag "CMU programmed": set when dptx_cmu has run, cleared by every CMU off (sysclk_txoff safe-off, panel_off step 11, the
  fault off) and by every LAB CMU restart (`C5 22`, `lab.md`: it leaves the CMU on but the flag 0, so the next
  bring-up reprograms the CMU with the release dptx_cmu). Panel VCC needs it (rule M1A.VCC.ON). When it is 0 in state OFF, the panel service runs dptx_cmu before
  panel_on, so every power-on after a power-off reprograms the CMU.
- Flag "CMU locked" (status 0x3F bit 1): bit 7 of the last P38_D4 read, information only.
- After the PHY settle at panel-on (`seq/panel_on.tsv` step 23b), P38_D4 is read once with the watchdog off
  (status 0x5D). Bit 7 = 0 there: E_CMU recorded, the bring-up goes on; a dead link clock fails clock recovery
  (E_LT_CR), a failed bring-up whose fault off switches the CMU off. OF-CMUFLAG is settled (
  with the watchdog off the bit follows the PLL), so 0x5D = 91 is a real lock; this read is the
  only source of E_CMU.
- Belief (B-CMU-2): a watchdog enabled before the PLL is up keeps resetting it (base time 200 crystal cycles, reset
  pulse 4 cycles); round 2 kept it on for up to 12 ms and switched the CMU off on a timeout. LAB
  option bit 5 runs the poll without the watchdog (`lab.md`).

## Transmitter PHY on (panel-on step 2, `seq/panel_on.tsv`)

Order as the factory firmware trace (4901 ms) and the factory firmware's PHY init; values are chip values.

| register | write | meaning |
|---|---|---|
| P39_00 bits 2:0 | 100 (0x04) | output type eDP |
| P38_88 bits 4, 0 | 1, 1 | scrambler seed 0xFFFF (for now), 8-bit interface |
| P55_01 bits 4:0 | 00010 | transmitter common-mode voltage 1.000 V |
| P55_57, P55_58 | 0x44, 0x44 | lane current selects (four 4-bit fields) |
| P55_56 | 0xFF | pre-driver double current, lane current 2x |
| P55_26 bit 7 | 0 | weak pull-down of port A off |
| P55_00 bits 7:6 | 11 | bias generator and port A power on (bit 5 port B stays on from the pad power-up, bit 3 CMU stays on) |
| P55_73 bit 6 | 1 | transmitter LDO on |
| P1_C8 bit 1 | 1 | eDP transmitter clock enabled (D-clock gate); already 1 after sysclk_txoff at boot, set again after a power-off |
| P55_00 bit 3 | 1 | CMU power (already on) |
| P38_91 bit 0 | 1 | digital PHY out of reset |
| P38_8E bits 3:0 | 1111 | lanes 0-3 enabled |
| P55_61 bits 3:0, P55_62, P55_63 | 1111, 0x88, 0x88 | lane termination (Z0) selections |
| P38_85 bits 5:0 | 000 010 | lane 0 delay stages 0, lane 1 delay 2 |
| P38_86 bits 7:2 | 100 110 | lane 2 delay 4, lane 3 delay 6 |
| wait | >= 10 ms | PHY settle |
| read-back | P39_00 & 0x07 = 04, P55_00 & 0xE8 = E8, P55_73 & 0x41 = 41, P01_C8 bit 1 = 1, P38_91 bit 0 = 1, P38_8E & 0x0F = 0F, P55_56 = FF, P55_62 = P55_63 = 88 | the writes above took effect; any difference: E_PHY_RB, fault power-off (`seq/panel_on.tsv` step 24) |

The eDP pads were powered when group A came up: P55_26 and P55_36 bits 7:6 = 0 (pull-downs off), P55_00 bits 6:5
= 11 (at 597 ms. Silma does this at the end of display_power.

## Lane wiring and level (board and panel), set at the start of link training

| register | value | meaning |
|---|---|---|
| P38_80 bits 3:0 | 1111 | P/N swap on all four lanes (board wiring) |
| P38_83, P38_84 | 0x32, 0x10 | lane 3 <- lane 3, lane 2 <- lane 2, lane 1 <- lane 1, lane 0 <- lane 0 (no lane swap) |
| P9C_13 | 0x1B | MAC lane order, no swap |
| P55_52, P55_53, P55_50, P55_51 bits 4:0 | 0x04 each | pre-emphasis of logical lanes 0, 1, 2, 3 (analog lanes TXB3, TXB4, TXA0, TXA1) for the fixed level |
| P55_0C | 0xC0, scaled by the efuse | drive current, shared by the lanes: 0xC0 for the fixed level, scaled by the chip's efuse (below) |

Fixed level (`PANEL.swing_level`, `PANEL.preemph_level`): the factory firmware sets the transmitter level from a table at
swing index 2, pre-emphasis index 0 whatever the sink asks for, and it writes the sink-side level bytes 0x103-0x106
from the sink's requests (starting at 00). Table entry for that level at 2.7 Gb/s: drive 0xC0, pre-emphasis 0x04
(manual mode). Silma keeps the fixed level.

### Drive current from the efuse

| fact |
|---|
| Drive = table drive x e / 98 (capped at 0xFF) when the efuse byte e is not 0, else the table drive |
| Efuse read: P24_A3 bit 0 = 0 (efuse clock on); P24_A2 bit 7 = 1 (address type 1); P24_A1 = efuse address - 0xA6 = 0x1A for the drive byte at 0xC0; P24_A3 bits 7:5 = 010 (read); wait >= 10 us; read P24_A6; P24_A2 bit 7 = 0; P24_A3 bit 0 = 1 (clock off) |
| P24_A3: bit 7 program enable and bit 6 read enable, each cleared by the hardware when done; bit 5 read select (0 = 16 bytes into P24_A6..B5). P24_A0: lock code; writing 6, 4, 3, 2 in order unlocks programming (then the block cannot be read), 7 locks |
| On this chip: drive 0xBE (reference build), so e is about 97 (0x61): 97 x 192 / 98 = 190 |

Silma reads the efuse byte once per boot (in dptx_init) and stores it in the status block, with three additions:
after the 10 us it polls P24_A3 bit 6 until 0 (at most 1 ms); it takes e only when 78 <= e <= 118
(98 +- 20 %; this chip about 97); e = 0 keeps the factory firmware rule (table drive). A read that does not finish or an e
outside the window gives the table drive 0xC0 and E_EFUSE (information only, status M1a 0x45): a blank or corrupt
byte must not set an extreme drive (0xFF would give 0xFF). Programming is impossible by rule: P24_A0 is never
written and P24_A3 bit 7 never 1 (`never_write_panel.tsv`, M1A.EFUSE.*).

## Transmitter power-down (panel-off step 5, `seq/panel_off.tsv`)

| register | write |
|---|---|
| P38_D5 bit 5 | 0 (SSC off) |
| P55_73 bit 6 | 0 (LDO off) |
| P55_00 bits 7:6 | 00 (bias and port A off; bit 5 stays) |
| P55_26 bit 7 | 1 (weak pull-down on) |
| P55_00 bit 3 | 0 (CMU off) |
| P1_C8 bit 1 | 0 (eDP clock off) |
| P38_8E | 0x00 (lanes off) |
| P38_91 bit 0 | 0 (digital PHY reset) |

Step P55_00 bit 3 = 0 clears the CMU-programmed flag, so the next power-on runs dptx_cmu first (in state OFF). P39_00 stays
0x04 (the factory firmware writes 0x01 only in its ready check when it leaves power saving). The factory firmware reads P38_91 (its
read-modify-write) right after the eDP clock is gated: page 38 answers reads with P01_C8 bit 1 = 0.

## Transmitter safe-off at boot (`seq/sysclk_txoff.tsv`)

Right after M0 phase 08, sysclk_txoff sets the eDP clock gate on (P01_C8 bit 1 = 1), puts the main link to idle and switches
off SSC, the transmitter LDO, the bias generator, the CMU, the lanes and the digital PHY (the power-down values above,
no waits). The port A pad power and the pull-downs keep the state display_power gave them (the factory firmware's boot state). Reason:
an ISP-halt or soft restart can keep scaler registers, so a link that ran in the earlier boot could
otherwise go on driving the panel through the whole T6 wait after M0 phase 02 cut its VCC. The eDP clock is set on,
not off, so that every access of pages 9C and 9D by the firmware runs with it on (the factory firmware never accesses those
pages with the clock gated by its own write; at boot it accesses them with the gate at its reset value, open fact
OF-EDPCLK). With the lanes off, the digital PHY in reset and the analog parts off, the clock drives no pin.

Then sysclk_txoff writes the eDP pin functions: P10_20..P10_29 = 0x04 (pins 58-67, main-link lanes; power-cut off region,
written again after every group-A power-up by the factory firmware and the factory firmware) and P10_36..P10_38 = 0x03 (pins 83-85, AUX P,
AUX N, HPD).
Their reset values are open fact OF-EDPPINS; the M0 image never writes them.

## Spread spectrum (EMI option, off)

Spread spectrum clocking (SSC) moves a clock down and back in a slow triangle so that its emission spreads over a band
instead of one line. Neither reference uses it: the factory firmware keeps P38_D5 bit 5 = 0 (
) and writes DPCD 0x107 = 0x80 (bit 4 = 0); reference build reads P01_CA = 00 and 0x107 = 0x80.
Silma does the same today: the transmitter SSC is off in every path above, the
display PLL spread byte is written 00 (`seq/dpll_plan.tsv`), and the panel option `ssc` is 0 on LP097QX1. The panel
accepts 0.5 % down-spread (0x003 = 0x41, bit 0). Turning SSC on is a DEBUG test target first
(poke rows PO.P38.SSC, PO.P38.SSCCTL, PO.P01.SSC); a release option comes only after the bench proof below.

The transmitter SSC code is in place behind the panel option: with `ssc` = 1 and a sink that sets 0x003 bit 0, link
training writes 0x107 bit 4 = 1 and then, right before pattern 1 (`seq/link_training.tsv` rows 29-30; the CMU is
locked, the sink has not started its clock recovery), P38_E1-E4 = the profile bytes `ssc_set` while SSC is off, then
P38_D5 bit 6 = 0 (down-spread) and bit 5 = 1 (bits 4:3 keep their reset 0: first order, triangle, as measured
below). A retraining keeps a running spread; every power-down path turns it off. The profile derives
`ssc_set` from the link clock N.F (`spec/edp/panel_profile.tsv` rows ssc_*): tbase = crystal / 32 kHz rounded to a
multiple of 4 = 448, step = N.F x 16 x 0.5 % / tbase rounded = 69 at HBR (the measured unit below), bytes 01 C0 00 45
(host test test_panel_profile). The display PLL spread has no code; if
it gets any, it is centre spread (OF-EDP-DPLLSSC, closed).

Transmitter (link clock CMU, page 38):

| fact |
|---|
| P38_D5 bits 5:3 = 100: SSC on, 1st-order modulator, triangle; bit 6 = 0 down-spread. SSC off = bit 5 cleared, then 2 ms before the next CMU change |
| P38_E1 bits 3:0 / P38_E2 = tbase (12 bits, a multiple of 4): modulation frequency = SSC timer clock / tbase. Reset 0x384 = 900 |
| P38_E3 / P38_E4 = step (16 bits): N.F step of the triangle; with tbase it sets the depth. Reset 0x0012 |
| P38_D8 bits 3:0 / P38_D9 = F, P38_DA bits 4:0 / P38_DB bits 7:4 = N: the N.F the CMU runs NOW (read only). With SSC off they equal P38_DD-DF (N.F = 90 / 0x497); with SSC on their minimum and maximum over many reads are the absolute check of the depth |
| tbase = (f_xtal / 32 kHz + 2) rounded down to a multiple of 4 = 448 (0x1C0: E1 01, E2 C0). The SSC timer counts the crystal (next row): 448 gives 31.96 kHz, inside the 30-33 kHz DP range; the reset 900 would give 15.9 kHz |
| MEASURED modulation frequency (sampler `C5 4E 00`): tbase 448 gave 32.03 and 32.02 kHz, tbase 896 (step 35) 16.02 kHz: the timer clock is the crystal, not the 2 x crystal CMU reference (that would be 63.9 kHz) |
| 0.5 % down-spread at HBR: divider 94.2869 (N + 4 + F / 4096) x 0.995 = 93.8154 -> lowest N.F = 89 / 0xD0C; highest = 90 / 0x497 |
| step: the vendor formula truncates in integer steps and gives 20 (0x0014) for HBR at tbase 448; the same formula without the truncation gives 23 (0x0017). Its unit cannot be derived, so the step is set from the formula and the depth MEASURED at P38_D8-DB |
| MEASURED step unit: peak-to-peak spread = step x tbase / 16 F codes (F / 4096 of the divider). Step 23 at tbase 448 gave 627 +- 62 codes = 0.16 % (predicted 644), step 69 (0x0045) gave 1986 +- 130 codes = 0.51 % +- 0.03 (predicted 1932); with step 69 the spread runs from 90 / 0x497 down to 89 / 0xD04 (+- 0x20). So the 0.5 % step at HBR is 69, not the vendor formula's 20 / 23 |
| The live N.F bytes P38_D8-DB are not latched: at a ~32 kHz modulation one 4-byte DEBUG read is torn (the low F byte and N do not belong to the F digit read first). Only the most significant changing digit of each read is a clean sample; the depth comes from the share of reads per digit (uniform phase), not from min / max |
| With SSC on (step 23 and 69, 60 s each): link status DPCD 0x202-0x205 stays 77 77 01 01, the symbol error counts 0x210-0x217 read 0 on all four lanes (valid bit set; they clear on read, the first read before the test holds the counts since link training), LIT; SSC off gives back the set N.F at once |
| The firmware path with `ssc` = 1 (a DEBUG build with only that profile change): after boot DPCD 0x107 = 0x90 (bit 4 down-spread + bit 7 MSA ignore), P38_D5 = 0x20, P38_E1-E4 = 01 C0 00 45, link status 77 77 01 01, LIT; the same after 5 panel cycles (each a fresh training while SSC runs); 60 s LIT after a fresh training: no retraining, symbol error counts 0 on all four lanes. Depth from 300 live N.F reads 0.48 % +- 0.03 |

Display PLL (page 01; the D domain and the stream clock, not the link symbols):

| fact |
|---|
| P01_CA bit 7 = spread on, bit 3 = down-spread mode, bit 2 = automatic tbase, bit 1 = modulation rate select, bit 0 = automatic tbase done (read only) |
| P01_CB = step (unit 2^8, scaled by the weight); P01_CC bits 7:5 = weight (000 = step / 8, each code doubles), bits 3:0 = tbase bits 11:8; P01_CD = tbase bits 7:0; P01_CE-CF = automatic tbase (read only); P01_DB-DE = the N.F the DPLL runs NOW, spread included (read only) |
| f_ref = crystal if P01_D0 bit 4 = 1, else crystal / (P01_C9 + 2). Silma writes bit 4 = 1 at every plan (`seq/dpll_plan.tsv`), so f_ref = 14318 kHz; tbase = f_ref / 33 kHz rounded to a multiple of 4 = 432 (0x1B0, 33.1 kHz), manual (bit 2 = 0) |
| MEASURED modulation frequency (sampler `C5 4E 01`, P01_D0 read back 0x38): tbase 432 gave 33.19 and 33.17 kHz, tbase 216 gave 66.4 kHz: f_ref is the whole crystal. The tests by poke of 2026-12-21 (next rows) ran at tbase 216, so at 66 kHz |
| D CRC with the spread at 33.2 kHz: step 22 (0.5 % by the formula) reads 00 in all six bytes, 100 of 100, as step 43 at tbase 216 does; step 16 keeps the value from before, 100 of 100. After step 22 off, 18 of 100 reads were still not the value from before, after the other two none. The depth decides, not the modulation frequency |
| step = ((NF28 >> 5) x 5 x range x 2 / 1000 + tbase / 2) / tbase, NF28 = P01_C0-C3 & 0x0FFFFFFF, range in 0.5 % units; weight = the smallest w with (step >> 8) < 2^w; P01_CB = step >> w, P01_CC = w << 5 \|  |
| MEASURED (bench source mode, P01_C0-C3 = 61 C6 6C 84 / 85, N.F 28.4015): weight 0, tbase 216, step 32 gave 0.42 % +- 0.04 peak-to-peak, step 43 (the formula's value for 0.5 %) gave 0.50 % +- 0.05; the formula holds. Live N.F P01_DB-DE reads are torn like the transmitter's (depth from the digit shares) |
| D CRC with the display PLL spread at step 43: the high half of the D CRC (bits 47:24) reads 00 00 00 in every read while the spread is on, the low half keeps its two dither values in most reads (11-13 other values in 200 reads); after off the exact values before come back. At step 32 (under a C5 10 background, where only the high half is non-zero) the D CRC stayed the same. Explained by the next rows: the picture was black, the low half is the D-dither over black |
| WHY the D CRC reads 0: the picture is black. The CRC starts from 0 at each frame, so a black frame with the dither off gives 0. A down-spread lowers the MEAN display clock by half its depth, and frame sync does not make up for it: P00_44-46 count 1541 display lines per input frame in place of 1544 (computed: 3.9 lines fewer at 0.5 %). The display falls behind the input during the picture, the line buffer runs over (P00_02 bit 1, seen at steps 19, 20, 21 and 22 on every try), and the firmware parks the picture and tries again for as long as the spread is on; 0.3-0.6 s after the spread goes off the picture is set up again |
| Down-spread at step 16 (1542 lines per input frame) is on the edge: the D CRC kept its value on 2026-12-23, but on 2026-12-24 it read three other, non-zero values with no fault flag at all: a damaged picture that nothing reports. Which pixels were wrong was not looked at. So a clean fault byte does not prove a down-spread |
| Centre spread (P01_CA = 0x80: bit 7 on, bit 3 = 0) with the same step and tbase has the same measured depth and frequency but keeps the mean clock: 1544 lines per input frame, no fault, no glitch, and the D CRC equal to the picture's computed value in every read, at step 22 (0.5 %, 60 s) and at step 44 (1.0 %). Link status 77 77 01 01, symbol error counts 0. Measured at 2048x1536 30 Hz 1:1 only |
| A display PLL spread moves the stream clock while Mvid stays fixed (`display_timing.md`): the transmitter's stream FIFO must absorb it. Down-spread only lowers the clock, so the panel line-rate limit stays on the safe side, but it cannot be used with frame sync (rows above); centre spread raises the clock by half its depth at the peak, which the line-rate limit must allow for |

Proof before any release option (bench, DEBUG image, transmitter first, display PLL second): with SSC on, the live N.F
minimum / maximum give 0.5 % +- 10 %; the modulation frequency 30-33 kHz (OF-EDP-SSCFREQ); DPCD 0x202-0x205 and the
symbol error counts 0x210-0x217 unchanged, LIT kept over 60 s; for the display PLL also the D CRC unchanged; then
the off path. The D CRC is taken before the transmitter, so it cannot see a transmitter-side fault.
Done by poke: transmitter depth 0.51 % at step 69 and the link items pass; the modulation
frequency is 32.0 kHz (OF-EDP-SSCFREQ closed). The firmware path (`ssc` = 1) passes the
same link items after boot, after retrainings and over 60 s; the release default stays 0
(an EMI option, its benefit is not measured). The display PLL depth matches its formula,
its D CRC item fails with down-spread and passes with centre spread (OF-EDP-DPLLSSC closed).
