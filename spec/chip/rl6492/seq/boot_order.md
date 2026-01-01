# M0 boot order

M0 brings up the MCU, the tick, the watchdog, the debug slave and the EDID, and keeps every output of the board in a
safe state. It does not touch the video path.

## Phases

| phase | file | when | time (XTAL) | notes |
|---|---|---|---|---|
| 00 crt0 | `crt0.tsv` | reset vector | < 1 ms | first write FFFF = 0, FF2E released, the watchdog clear FFEA = 0x47 within 500 ms of reset; calls phase 01 before its RAM clears; clears only the status block and the used linker XRAM |
| 01 clock XTAL | `clock_xtal.tsv` | inside crt0 (step 17) | < 0.1 ms | MCU and flash on the 14.318 MHz crystal, cache on, fast-read code fetch |
| 02 GPIO safe | `gpio_safe.tsv` | after 01 | < 0.1 ms | pin values first, then pin functions |
| 03 Timer2 | `timer2.tsv` | after 02 | < 0.1 ms | 1 ms tick, EA on |
| 04 DDC, ISP, EDID | `ddc_isp_edid.tsv` | after 03 | < 2 ms | EDID in DDC RAM 1, served on the HDMI DDC |
| 05 debug slave | `debug_slave.tsv` | after 04 | < 0.1 ms | 0x35 on the HDMI DDC; connected last |
| 06 watchdog | `watchdog.tsv` | after 05 | < 0.1 ms | timer mode, INT2, threshold 0xFFF, N = 8 |
| hold-off | - | DEBUG builds, cold boot | 2000 ms | only kernel, tick, 0x35 and ISP run (recovery rule R5) |
| 07 IOSC trim | `iosc_trim.tsv` | after 06 (+ hold-off) | 4-10 ms | kernel step machine on soft timers, not a busy wait |
| M1a display_power | `display_power.tsv` | after 07 | 11-35 ms (+ 1 s on its one retry) | display group A powered up on the crystal clock (panel service); then, pass or fail, the GDI clock P80_06 back to the crystal if a warm restart kept it on the M2PLL (factory order before an M2PLL power-down); phase 08 waits for its final result |
| 08 clock RUN | `clock_run.tsv` | after display_power's final result | ~1.2 ms | M2PLL 350.8 MHz, MCU 87.7 MHz; build option to skip |
| M1a sysclk_txoff, dptx_init, display_freerun (dptx_cmu inside) | `sysclk_txoff.tsv`, `dptx_init.tsv`, `display_freerun.tsv` | right after 08 | ~7 ms | transmitter safe-off, internal clock, GDI clock, eDP pins, ADC bandgap, AUX and HPD (round 3 order), display free run, link clock set-up; then the panel service's power-on (`spec/edp/README.md`) |
| main loop | - | after 08 | - | services; LED state RUN |
| reset paths | `reset_paths.tsv` | on demand | - | deliberate reset, INT2 crash path, safe mode |
| untouched | `boot_untouched.tsv` | - | - | blocks M0 leaves at reset values |

Safe mode (boot_count >= 4, or the next-boot-safe flag) runs phases 00-06 only, then a minimal main loop: tick, LED
blink, read-only debug slave, boot-count handling. It never runs 07 or 08. Of M1a it runs only display_power and, after a passed
display_power, the eDP transmitter off (`fault_paths.tsv` F), with every gate closed: a warm restart can enter safe mode
with the link of the previous boot still running.

M1a order (`spec/edp/README.md`, as the factory firmware): group A comes up while the MCU still runs from the crystal,
the MCU moves to the M2PLL only afterwards, and the panel service selects the internal clock and starts the panel
right after that. The phases of M0 keep their own content; crt0 (steps 10b-10e) and phase 02 write FE23 = 1 before
FE21 = 0, and both reset paths switch the backlight off but leave panel VCC to the chip reset and the next crt0 (rules
M1A.BL.FIRST, M1A.RST.VCC, M1A.CRT0.PINS; `crt0.tsv`, `gpio_safe.tsv`, `reset_paths.tsv`).

## Why this order

- **FFFF before anything.** The code bank register must point at bank 0 before code banking is switched on by FFFC
  (phase 00 writes FFFC/FFFD/FFFE after FFFF). The factory firmware does the same.
- **SCL released early.** A warm reset that interrupted a debug-slave reply may keep FF2E bit 0 (SCL of the whole
  HDMI DDC held, the ISP slave 0x4A included; open fact OF-SOFRST). crt0 records the value and writes 0x18 right
  after the bank set-up.
- **Watchdog clear early.** FFEA resets to 0x80: enabled with N = 1, which resets the chip one counter-3 wrap
  (585.9 ms) after reset. The crt0 write 0x47 sets N = 8 and clears the counters; the watchdog stays enabled through
  FFE9 bit 7 and FF3A bit 6.
- **Clock before GPIO.** The factory firmware sets the clock dividers before the GPIO init. The
  divider change takes the MCU from crystal/2 to crystal/1; the tick is not running yet, so nothing depends on it.
- **Clock before the RAM clears (review 2026-12-06).** Phase 01 uses no RAM, so crt0 calls it before its
  clears; they then run at crystal / 1 from the cache. Together with clearing only what is used (the status block and
  the linker XRAM the build uses) crt0 takes well under 1 ms instead of 35-40 ms, and the debug slave answers that
  much sooner after any reset (bench B0.4).
- **Pin values before pin functions.** Every FExx pin register and P3 reset to 1. A pin function write that makes a
  pin an output drives the latch value at once, so the latch must already hold the safe value: panel VCC, VBUS
  source switch and /WP would otherwise be switched on for a moment.
- **Panel pins in crt0 (hardware review 2026-12-06).** A chip reset returns the page-10 pin functions to 00:
  pin 78 (panel VCC) floats on the board's pull until it is made an output again; an ISP-halt
  restart keeps a lit panel's pins. crt0 therefore writes the backlight and VCC latches and
  the two pin functions right after its snapshot (`crt0.tsv` steps 10b-10e), a few microseconds after the
  reset instead of 3.85 ms later in phase 02, and the reset paths leave FE21 alone (one VCC-off edge per reset,
  open fact OF-VCCGLITCH). Phase 02 writes all of them again in its own order.
- **Tick before DDC.** The EDID check and the 0x35 handler need no tick, but the IOSC trim, the watchdog check-in and
  every later wait do. The tick is the first interrupt enabled.
- **EDID before the debug slave.** Both live on the HDMI DDC. The EDID load needs about 1 ms of copying; the debug
  slave is connected after it so that the first 0x35 command never meets a half-loaded EDID.
- **Debug slave connected last (R4).** The slave address FF23 = 0x6A is written last, after its interrupt routing
  (FFC4), its enables (FF28), EA and FF22 = 0x02 are live; until then the address is parked at 0x7F (FF23 = 0xFE).
  FF22 alone does not keep the slave off the HDMI DDC (`debug_slave_park.md`, open fact OF-PARK).
- **Watchdog after the debug slave.** The threshold match must find its INT2 handler and the crash path (which turns
  the debug slave off) ready.
- **IOSC trim and RUN clock last.** Neither is needed for recovery. If the M2PLL reports abnormal, M0 stays on the
  crystal and reports it.

## Timing facts used by the sequences

| item | value |
|---|---|
| crystal | 14.318 MHz |
| power-on reset hold | 65536 x 16 x 2 crystal cycles = 146.5 ms |
| reset pulse | 16 crystal cycles = 1.12 us |
| MCU clock after reset | crystal / 2 = 7.16 MHz (FFED[5:2] resets to 2) |
| MCU clock, profile XTAL | 14.318 MHz |
| MCU clock, profile RUN | 350.79 MHz / 4 = 87.70 MHz |
| machine cycle | 4 clocks; Timer2 counts every 12 clocks (CKCON T2M = 0) |
| Timer2 reload XTAL | 0xFB56 (1194 counts, 1.00070 ms) |
| Timer2 reload RUN | 0xE373 (7309 counts, 1.00012 ms) |
| watchdog counter 3 step | 2048 crystal cycles = 143.0 us |
| watchdog threshold 0xFFF | 4095 x 143.0 us = 585.7 ms |
| watchdog hardware reset, N = 8 | 8 x 585.9 ms = 4687 ms after the last clear |
| ISP re-entry after FFEE = 02 | 1.4 ms |
| IOSC auto trim | about 3.4 ms, timeout 10 ms |
| IOSC refinement step | about 0.44 ms each, 3 steps |
| M2PLL power-up | 150 us + 5 us pulse + 1 ms settle |

## Values that differ from the factory firmware trace on purpose

| register | the factory firmware trace | M0 | why |
|---|---|---|---|
| FE04 (HPD) | 0x00 at boot (HPD asserted) | 0x01 (HPD deasserted) | M0 shows no picture; the source should not start a link |
| EIP | 0x02 (INT3 high) | 0x01 (INT2 high) | INT3 is not used; the watchdog warning must preempt a stuck INT1 handler |
| FF22/FF23 order | channel set before the interrupt enables, address early | address parked while configuring, channel then address last | recovery rule R4; FF22 does not park the slave (OF-PARK) |
| FFEE | 0x04, then 0x44 | 0x44 once | the timers must run during flash waits from the start |
| FF1B/FF1E/FE64 | 0x03 (served; VGA and DDC2 stay NACKed, DDC0 serves the Type-C EDID from 341 ms) | 0x02 (not served, NACKed) | M0 loads no EDID for those channels |
| watchdog kick | INT2 handler clears; tick clears only when counter 1 > 4 | tick writes FFEA = 0xC7 while main checks in | detects a stuck main loop (watchdog.md) |
| pin functions | all 66 pins | 10 M0 pins | the other pins stay at reset until their milestone |
| RMW results | zero-based | chip values | the factory firmware trace's register model starts at 0x00 |
