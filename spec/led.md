# LED dimming

Requirements and register recipe for dimmed status LEDs (BL-155): what the chip and the board
allow, the PWM0 recipe for the red LED and the proof plan. Part 1 code: the driver `hal/led_pwm.c` (led_pwm_on,
led_pwm_off), linked in the core test images, whose test 10 (`core_test.md`) is its bench proof. The LED menu choice
Dim still equals On (`svc/svc_led.c`) until the LED menu (part 3); the green LED's software PWM is part 2.

## What the board allows (PCB800869)

| fact |
|---|
| LED1 (red) sits on package pin 45 and LED2 on pin 46, both lit by a low pin (`board/pcb800869.md`) |
| Pin 45 can carry the PWM0 output: pin function 0x05 (push-pull) or 0x06 (open drain) of P10.1E. Pin 80 is the only other PWM0 pin (`backlight.md`) |
| Pin 46 has no PWM function; its alternates are a timing-controller output (TCON2) and test outputs. A timing-controller output is one rectangle per frame and stops with the display timing (`backlight.md` OF-BL-TCON1), so it cannot dim an LED without flicker nor in power saving |
| The chip has one PWM0 channel. If a board ever routes the backlight to PWM0 (pin 80, the `hw-pwm` method of `backlight.md` BLD.METHOD), the red LED falls back to a software PWM like LED2 |
| The reference boot sets up PWM0 (8-bit duty, enable on) but keeps pin 45 a GPIO, so its PWM0 never reaches a pin; it writes the byte 0x01 to FF3A, which also turns watchdog enable 2 off |

## PWM0 register recipe (rows of `chip/rl6492/regs.tsv`)

| what | field | Silma value | reason |
|---|---|---|---|
| clock source | `MCU.FF3A.pwm0_src` | OSC (0) | the oscillator clock runs in every power state; the M2PLL may be off in power saving, where the default LED state is a lit red LED. Bit 6 of the byte (watchdog enable 2) is kept as read |
| first divider | `MCU.FF3B.pwm0_div1` | 0 (divide by 1) | the second divider alone reaches the target |
| second divider | `MCU.FF3D.pwm0_div2_hi`, `MCU.FF3E.pwm0_div2_lo` | 2 (divide by 3) | frequency below |
| counter clock | `MCU.FF49.pwm0_stage2` | DIV2 (1) | both dividers in use |
| duty width | `MCU.FF53.pwm0_duty_8bit` | BITS12 (0) | 4096 steps: the 10 % level and anything finer stay exact |
| output level | `MCU.FF46.pwm0_active_low` | LOW (1) | the duty becomes the LED on-time (the LED lights at a low pin) |
| frame restart | `MCU.FF47.pwm0_frame_rst` | OFF (0) | an LED needs no frame lock |
| duty load | `MCU.FF48.width_dbuf` | OFF (0) | write FF4C first, FF4A last: the FF4A write loads the duty |
| duty | `MCU.FF4C.pwm0_duty_lo`, `MCU.FF4A.pwm0_duty_hi` | level x 4096 / 100, 12 bits | levels below |
| output clock | `MCU.FFF2.pwm0_clk_stop` | RUN (0) | bits 7:6 of FFF2 stay 0 (rule R1.CLKSTOP); bits 5:1 (the other channels) are not touched |
| enable | `MCU.FF48.pwm0_en` | ON (1) | after the clock, the dividers and the duty |
| pin | `P10.1E.fn` | PWM0 (0x05) while dimmed; PUSH_PULL (0x01) for steady on and off | the pin is switched last when the dimming starts and first when it ends; FE0E holds the steady level before the switch back |

Frequency: f = f_src / (2^M x (N + 1) x P), with M the first divider, N the second divider and P the period in counts
(4096, or 256 in 8-bit mode). The power-of-two first divider and the source meanings come from sibling reference code;
the databases name the two divider stages only. With the oscillator source, M = 0, N = 2, P = 4096:
14.318 MHz / 12288 = 1165 Hz if the source is the crystal, 27 MHz / 12288 = 2197 Hz if it is the trimmed internal
oscillator (OF-LED-PWMCLK). Both are well above the 200 Hz floor of BL-155 and need no change between them.

Brightness levels (the USER's example in BL-155): 100 % = steady on (pin function GPIO, no PWM), 50 % =
duty 2048, 25 % = 1024, 10 % = 410 counts; Off = steady off (GPIO). The steady ends never use the PWM, so 0 % and
100 % are exact.

## What the driver writes (part 1 code)

The source (FF3A bit 0), the first divider (FF3B), the frame restart (FF47), the duty width (FF53), the duty load
mode (FF48 bit 7) and the output clock (FFF2 bit 0) have the recipe's value at reset, and Silma writes none of them:
FF3A is never written (watchdog enable 2, bit 6, keeps its value), R1.CLKSTOP stays as it is. Test 10 of the core
test reads every PWM0 register back on the board, so the reset values are checked where they matter. The driver
writes FF3D bits 3:0, FF3E, FF49 bit 0, FF46 bit 0, FF4C bits 3:0, FF4A, FF48 bit 0 and the pin function P10.1E,
each a read-modify-write of its own bits where the byte holds other channels' bits.

## Rule changes

| rule | before | part 1 code |
|---|---|---|
| M1A.PWM (`edp/never_write_panel.tsv`, gate table `tools/gen_never_write.py`) | FF3A-FF53 never written: no PWM output reaches the backlight adapter | written only by led_pwm_on / led_pwm_off and only in the PWM0 fields above (the gate proves the read-modify-write masks); every other PWM register and pin 80's function P10:0x1032 never, so PWM0 can reach pin 45 only and the backlight reason holds |
| R1.CLKSTOP (`never_write.tsv`) | FFF2 never written, bits 7:6 never 1 | unchanged: bit 0 is RUN at reset |
| debug poke allowlist | the PWM block is refused | unchanged: the proof is core test 10, not a poke |

## Proof plan

1. Host test (`tests/host/test_led_pwm.c`): the duty of every level against the formula, the register writes and
   their order (pin last on start, latch first and enable last on stop), no write to FF3A, FF3B, FF47, FF53, FFF2,
   pin 80 or the other channels' bits.
2. Emulator: a PWM0 model of the rows above drives the pin 45 level when P10.1E selects PWM0; test 10 on it checks the
   period and the on-fraction per level (done in bl-155: 1151-1164 Hz from the crystal belief, lit time fractions
   0.0996 / 0.2501 / 0.4991 for 10 / 25 / 50 %).
3. Bench (DEBUG image, bench gate): test 10 for every level: the rows read back; the lit time fraction (lit and dark
   reads weighted by the read times of the steady ends, `core_test.md` test 10) = duty / 4096 within the read error
   (OF-LED-PINREAD: FE0E reads the pin with the PWM0 function); dark to lit
   changes / milliseconds = the frequency (OF-LED-PWMCLK); no change of the 0x35 slave, the picture CRC or the lock
   while the LED dims. No photo, no eyes.

## Board result (bl-155)

Test 10 on the DEBUG image of main e447a144 (emulator leg first, then the board, LIT before
and after):

| level | duty | lit reads of 49152 | lit time fraction | dark to lit changes / ms | frequency |
|---|---|---|---|---|---|
| steady on (a = 4) | - | 49152 | 1 | 0 / 141 | - |
| steady off (a = 0) | - | 0 | 0 | 0 / 82 | - |
| 10 % | 410 | 2960 | 0.0993 (0.1001) | 99 / 86 | 1151 Hz |
| 25 % | 1024 | 7961 | 0.2494 (0.2500) | 106 / 92 | 1152 Hz |
| 50 % | 2048 | 18153 | 0.5017 (0.5000) | 121 / 104 | 1164 Hz |
| duty 0 | 0 | 76 | 0.0027 | 0 / 82 | - |
| duty 4095 | 4095 | 48824 | 0.9961 (0.9998) | 1 / 141 | - |

- Every PWM0 register reads back the recipe (`chip/rl6492/regs.tsv` seen column): FF3A 40 and FF3B..FF53, FFF2 00
  after the boot; FF3D 0, FF3E 02, FF46 1, FF49 1, FF48 bit 0 as written, FF4A / FF4C the duty, P10.1E 05 / 01.
- OF-LED-PWMCLK (source 0) and OF-LED-PINREAD are answered (table below). The frequency is the crystal's 1165 Hz
  within the 1 ms tick of the sampling time.
- A duty written while the PWM runs takes effect at the end of the running period (FF48 bit 7, the duty load mode,
  is OFF): duty 0 written in the lit part of 50 % read lit for 218 us more and then never; duty 4095 after duty 0
  read dark for 549 us and then lit, one change each. A level change of the LED therefore shows at most one period
  (0.86 ms) late; nothing else depends on it.
- A lit read of the sampling loop takes 2.87 us and a dark read 1.67 us (the steady ends), the same on the emulator;
  test 10 therefore weighs the reads by these times (`core_test.md` test 10).
- The emulator's PWM0 model follows the board: the frequency, the lit time fractions and the period-end duty load.

## Open facts

| id | question | belief now | test |
|---|---|---|---|
| OF-LED-PWMCLK | Which clock does source 0 of FF3A bit 0 select (crystal 14.318 MHz or the trimmed internal oscillator), and does the M2PLL source stop in power saving | source 0 answered: the crystal, 1151-1164 Hz measured for 1165 Hz; open: whether the M2PLL source stops in power saving (Silma does not use it) | the period measured by pin sampling against the tick with source 0 and with source 1 (M2PLL, 350.8 MHz: N = 27 gives 3059 Hz) |
| OF-LED-PINREAD | Does FE0E return the pin 45 level while the pin function is PWM0 | answered yes: the lit time fractions follow the duty within 0.001 | the bench sampling above at duty 0 %, 50 % and 100 % of the PWM (not the GPIO ends) |
| OF-LED-DIV1 | Is the first divider a power of two (1, 2, 4, 8) | yes | one period read with M = 1 against M = 0 |
