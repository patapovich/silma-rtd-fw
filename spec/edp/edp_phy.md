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
