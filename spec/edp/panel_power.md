# Panel power-on and power-off

The panel needs VCC (pin 78), an eDP link and, last, the backlight enable (pin 79 through the board's inverting
transistor to the adapter's BL_EN). The order and the minimum times come from the panel datasheet; the factory firmware's
order (the factory firmware trace) agrees with it; Silma keeps the factory firmware order with the datasheet times (`spec/panel/lp097qx1.md`).

## Board facts used here

| item | fact |
|---|---|
| panel VCC | pin 78, FE21, function 0x1031 = 0x01 push-pull, 1 = VCC on |
| backlight | pin 79, FE23, function 0x1033 = 0x02 open drain, never push-pull; FE23 = 0 drives the pin low: transistor off, BL_EN high, backlight on; FE23 = 1 releases the pin: transistor on, BL_EN low (0.18 V), backlight off. A read of FE23 returns 0 in both states |
| backlight adapter | the boost converter follows BL_EN only because R4 of the YKLZJB-V2 adapter is bridged on the bench board; with the factory fit the backlight is always on |
| dimming | no scaler PWM output reaches the adapter on this board; only on/off through BL_EN |
| audio amplifier | pin 81, FE24 = 1 (muted), never written by M1a |
| eDP HPD | the panel's HPD reaches the transmitter: P9C_70 bit 2 reads 1 while the reference build drives the panel |

## Factory order (the factory firmware trace, panel-on at 4891 ms, panel-off at 10214 ms)

| ms | step |
|---|---|
| 4891 | FE21 = 1 (VCC on) |
| 4891-4901 | wait 10 ms (T1) |
| 4901 | transmitter PHY init: P39_00 = 04 (eDP), analog power, link PLL, digital PHY, Z0, lane skew; wait 10 ms |
| 4911 | HPD wait (T2, poll of P9C_70 bit 2, at most 200 ms; immediate in the emulator); DPCD 0x600 = 01; wait 10 ms |
| 4922-4932 | caps read, link configuration, TPS1, TPS2, end of training |
| 4932 | wait 5 ms (after each training attempt) |
| 4938-4989 | video stream set-up (Mvid, MSA, TU; 45 ms frame wait); main link to the video pattern (P9C_01 = 42) |
| 4989-5189 | wait 200 ms (T3 of the board's firmware = datasheet T8) |
| 5189 | FE23 = 0 (backlight on); a 60 s timer starts (factory's "panel used" timer, no output effect) |
| 10214 | FE23 = 1 (backlight off) |
| 10214-10414 | wait 200 ms (T4 of the board's firmware = datasheet T9) |
| 10414 | main link to the idle pattern (P9C_01 = 02) |
| 10414-10454 | wait 40 ms (T5) |
| 10454 | transmitter SSC off, analog power off, link PLL off, digital PHY off |
| 10454 | FE21 = 0 (VCC off); a 600 ms timer blocks the next VCC on (T6) |

VCC on to backlight on: 298 ms in the factory firmware trace (HPD immediate). The unpatched factory values were longer for T1, T3, T6 and
shorter for T4; the factory firmware trace runs with the board's datasheet-based patch (README, "What the factory firmware trace is").

## Datasheet times (power sequence table, `spec/panel/lp097qx1.md`)

| item | datasheet | factory (the factory firmware trace) | Silma |
|---|---|---|---|
| VCC on -> transmitter start | T1 rise <= 10 ms | 10 ms | `PANEL.t_vcc_settle` = 10 ms |
| PHY settle | - | 10 ms | 10 ms |
| VCC on -> HPD high | T2 <= 200 ms | poll <= 200 ms | poll <= `PANEL.t_hpd_timeout` = 200 ms, then go on |
| HPD high -> link training | T3 >= 50 ms (typ 75) | about 16 ms after the first AUX write | >= `PANEL.t_lt_after_hpd` = 50 ms |
| video valid -> backlight on | T8 >= 200 ms | 200 ms | >= `PANEL.t_bl_after_video` = 200 ms |
| backlight off -> video off | T9 >= 200 ms | 200 ms | >= `PANEL.t_video_after_bl_off` = 200 ms |
| video off -> VCC off | T10/T11 >= 0 | 40 ms | >= `PANEL.t_vcc_after_idle` = 40 ms |
| VCC off -> VCC on | T6 >= 500 ms | 600 ms | >= `PANEL.t_vcc_off_min` = 600 ms |
| PWM before/after LED_EN | T14/T15 >= 10 ms | PWM0 frequency/duty writes at backlight on (unrouted) | not applicable: no PWM |

## Power-on (Silma, `seq/panel_on.tsv` .. `seq/backlight_on.tsv`)

Preconditions (state OFF, rule M1A.VCC.ON): group A up (`GA_UP`), the RUN clock with the internal clock selected
(sysclk_txoff), display timing free-running with the DPLL at `PANEL.dclk_freerun`, eDP transmitter initialised (dptx_init: AUX,
HPD detection), link clock (CMU) programmed by dptx_cmu since the last CMU off or LAB CMU restart (`C5 22` leaves the flag 0) (in OFF the panel service runs dptx_cmu first when
its CMU-programmed flag is 0; round 3: its lock poll is advisory, `edp_phy.md`), not held off by `C5 11 00`, any back-off over, FE23 = 1, FE21 = 0 for at least 600 ms.
The 600 ms are counted from the last FE21 = 0 write, including M0 phase 02 of this boot (a warm restart may have cut
VCC just before; the firmware cannot know how long the panel was off). The T6 and back-off timers are
variables of their own in the linker XRAM; the status block only exports a copy.

1. FE21 = 1. Wait >= 10 ms.
2. Transmitter PHY on (`edp_phy.md`). Wait >= 10 ms. Read the PHY bytes back (E_PHY_RB on a difference).
3. Poll the HPD level (P9C_70 bit 2) up to 200 ms after step 2; record the time. On timeout go on (the AUX
   power-up write decides whether a panel is there). Round 3: on this board HPD reads high with VCC off,
   so this poll is information only; panel readiness comes from the AUX retry window of
   step 4.
4. AUX: DPCD 0x600 = 01 (sink in D0), wait >= 10 ms, read 0x600 back (must be 01), read the caps 0x000-0x00F.
   Round 3: the first 0x600 write of a bring-up is repeated every 5 ms until it gets a reply or 250 ms have passed
   since FE21 = 1 (T2 <= 200 ms; `seq/link_training.tsv` step 2).
5. Wait until 50 ms have passed since HPD high (or since the timeout), then train (`link_training.md`).
6. Video stream on (`display_timing.md`): Mvid/Nvid, MSA, transfer unit, 45 ms frame wait, P9C_01 = 0x42.
7. Wait >= 200 ms with the video pattern on. Then the backlight check, all within one window of at most 70 ms: the
   timing generator runs and the DPLL is powered (P0_28 bit 0, P1_D1 bit 0); a D V sync event comes within 50 ms
   (P0_03 bit 3: P9C_01 alone would read 0x42 even with no frame sent); the eDP FIFO error flags P9C_A4 bits 7:2
   are 0; DPCD 0x202-0x204 read now show the link trained; P9C_01 reads 0x42; HPD is high; FE21 = 1.
8. FE23 = 0 (backlight on), in the pass that ends the check. A failed check: no backlight; E_DVS gives a fault
   power-off, the link items the retrain path.

Expected time from FE21 = 1 to FE23 = 0: 10 + 10 + HPD time + max(10 ms AUX, 50 ms T3) + about 10 ms training +
5 + about 50 ms video + 200 + about 20 ms check = about 370 ms plus the panel's HPD time (unknown, open fact
OF-HPDTIME).

The amplifier mute (FE24) and the pin functions other than the eDP pins are not written. The scaler PWM block
(FF3A-FF53, FF48) stays at its reset values: the factory firmware's PWM writes at backlight-on
set an unrouted PWM0 and the board's own software-dimming state, which have no output on this board.

## Power-off (Silma, `seq/panel_off.tsv`)

1. FE23 = 1 (backlight off) first.
2. Wait >= 200 ms.
3. Main link to the idle pattern (P9C_01 = 0x02).
4. Wait >= 40 ms.
5. Transmitter off (`edp_phy.md`, power-down): SSC off, LDO and analog power off, pull-down on, link PLL off,
   eDP clock gate off, lanes disabled, digital PHY in reset.
6. FE21 = 0 (VCC off); record the tick (T6 counts from here). State HELD_OFF after `C5 11 00` (the only normal off in
   M1a), OFF_WAIT after a fault off.

The factory firmware does not write DPCD 0x600 = 02 (sink power-down) before VCC off; neither does Silma (VCC off
makes it moot).

## Warm restarts and resets (facts that bind M1a)

| fact | consequence |
|---|---|
| An ISP-halt restart keeps the MCU registers and the page-10 pin functions: FE21 and FE23 keep their values, so a lit panel stays powered and lit through the halt and until the new boot's crt0 | crt0 writes FE23 = 1 before FE21 = 0 right after its snapshot, a few microseconds after the restart (seq crt0 steps 10b-10e); phase 02 writes them again in the same order (rule M1A.BL.FIRST) |
| A chip reset (watchdog, FFEE bit 1 from the firmware or the ISP host) returns the pin registers to 1 (FE21 = 1 is the VCC-on value, FE23 = 1 backlight off) and the page-10 pin functions to 00 (input): pins 78 and 79 float until the firmware writes them. Pin 79 high impedance is the released (off) state; pin 78 follows the board's pull of Panel_ON (not known) | crt0 makes pin 78 an output driving 0 a few microseconds after the code starts (seq crt0 steps 10b-10e); the reset paths switch only the backlight off and leave FE21 alone, so a lit panel sees one VCC-off edge per reset (rule M1A.RST.VCC, open fact OF-VCCGLITCH). A pull-up on Panel_ON would give a panel that is off VCC for the restart window, which no firmware can prevent |
| After any reset, the panel may have lost VCC only a few ms before phase 02 (at the chip reset or in crt0) | the T6 floor of 600 ms counts from phase 02 (later than either, so the wait is only longer) |
