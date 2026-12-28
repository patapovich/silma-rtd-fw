# LED dimming

Requirements and register recipe for dimmed status LEDs (BL-155): what the chip and the board
allow, the PWM0 recipe for the red LED and the proof plan. Part 1 code: the driver `hal/led_pwm.c` (led_pwm_on,
led_pwm_off), linked in the core test images, whose test 10 (`core_test.md`) is its bench proof. The LED menu choice
Dim still equals On (`svc/svc_led.c`) until the LED menu (part 3, design in `led_menu.md`); the green LED's software
PWM is part 2.

## What the board allows (PCB800869)

| fact |
|---|
| LED1 (red) sits on package pin 45 and LED2 on pin 46, both lit by a low pin (`board/pcb800869.md`) |
| Pin 45 can carry the PWM0 output: pin function 0x05 (push-pull) or 0x06 (open drain) of P10.1E. Pin 80 is the only other PWM0 pin (`backlight.md`) |
| Pin 46 has no PWM function; its alternates are a timing-controller output (TCON2) and test outputs. A timing-controller output is one rectangle per frame and stops with the display timing (`backlight.md` OF-BL-TCON1), so it cannot dim an LED without flicker nor in power saving |
| The chip has one PWM0 channel. With the backlight on PWM0 (pin 80, `BACKLIGHT=hw-pwm`, `backlight.md` "Board mod") the red LED falls back to a software PWM like LED2: "Red LED without PWM0" below |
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
each a read-modify-write of its own bits where the byte holds other channels' bits. The steps on the block are those of
`hal/pwm.h`, shared with the backlight's driver (`backlight.md` "Hardware PWM").

## Rule changes

| rule | before | part 1 code |
|---|---|---|
| M1A.PWM (`board/pcb800869_never_write.tsv`, gate table `tools/gen_never_write.py`) | FF3A-FF53 never written: no PWM output reaches the backlight adapter | written only by led_pwm_on / led_pwm_off and only in the PWM0 fields above (the gate proves the read-modify-write masks); every other PWM register and pin 80's function P10:0x1032 never, so PWM0 can reach pin 45 only and the backlight reason holds. BL-170: in an image with the backlight on PWM0 its driver (`hal/bl_hw.c`) has these fields and pin 80 instead, open drain only; an image links one of the two drivers |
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

## Green LED: software PWM on the kernel tick (part 2)

LED2 (green, pin 46, port register FE0F, lit by a low pin) has no PWM pin function (table "What the board allows"),
so it is dimmed by the firmware: the kernel tick switches the pin (`design:led-soft-pwm`).

### Why the tick and not a timer of its own

| source | free for the LED? | reason |
|---|---|---|
| Timer2 | it is the 1 ms tick | runs in every image and every power state, also while the core idles (`design:kernel`) |
| Timer1 | no, in release and DEBUG images | the backlight's software PWM edges (`backlight.md`, `hal/bl_pwm.h`, every image without LAB with the RUN clock) |
| Timer0 | no, in the same images | the free-running time base of the backlight PWM; its counts must stay continuous, so no reload; its overflow alone comes every 65536 counts (8.97 ms at the RUN clock, 112 Hz) |
| serial port 0 in mode 0 / 2 | no | its fixed bit rates interrupt every few microseconds; modes 1 / 3 take their rate from Timer1 |
| TCON2 (pin 46 function) | no | one rectangle per frame, stops with the display timing |
| the backlight PWM handler | no | it stops at 100 % and with the backlight off, and its timing (BLD.ISR) leaves no room |

A faster tick only while the green LED dims (4 slots a millisecond) would give 5 % steps and the 10 % level, but it
changes the Timer2 reload that the delay calibration (`hal/delay.c`), the core tests 5 and 8 and the millisecond
count read; that is left as a later option.

### Slots, levels and frequency

One slot is one tick: 7309 counts = 1.00012 ms at the RUN clock, 1193 counts = 0.99986 ms at the crystal
(t2_reload). A level lights the LED for n slots of a period of p slots: on-fraction n / p, frequency
1 / (p x slot). The frequency floor of 200 Hz allows p <= 5 (199.98 Hz at the RUN clock: the floor holds within the
tick's 0.012 %).

| level | n / p | frequency | pin writes per period |
|---|---|---|---|
| 100 % (steady on) | - | - | none: the pin is a steady output, no slot work |
| 50 % | 1 / 2 | 500 Hz | 2 |
| 25 % | 1 / 4 | 250 Hz | 2 |
| 20 % | 1 / 5 | 200 Hz | 2 |
| Off | - | - | none |

The USER's example level 10 % needs a 0.5 ms on-time at 200 Hz, shorter than a slot: the green LED's lowest level is
20 %. The red LED's PWM0 makes 20 % exactly as duty 819 (819 / 4096 = 19.995 %); the LED menu (part 3) uses
the same levels 50 / 25 / 20 % for both LEDs, so a Both colour mixes evenly. Other slot levels at >= 200 Hz
(33, 40, 60, 67, 75, 80 %) are left for the part 3 Breathing style, which on the green LED can only step through
them.

### What the firmware does

- The tick handler keeps three XDATA bytes (volatile, written by the main context only with interrupts masked): the
  period p (0 = no software PWM), the lit slots n and the slot counter. Per tick with p != 0: count the slot
  (0 .. p - 1); slot 0 writes the lit level to FE0F, slot n the dark level; no other write, no call. With p = 0 the
  handler only tests the byte.
- Only one driver in the main context starts, changes and stops it (`hal/led_soft.c`): it masks all interrupts (EA)
  for a few instructions, writes the three bytes and the pin level of slot 0, and unmasks. Never Timer2 alone: the
  main loop never clears ET2 (`watchdog.md` "main loop and Timer2", gate maskwin NEVER-CLEAR), so a watchdog INT2
  that finds ET2 = 0 stays the mark of a hang (part 2 masked ET2; the gate did not see it while only banked code
  called the driver, part 3 corrected it). A steady level (Off, 100 %) sets p = 0 first and then
  writes the pin. While p != 0, nothing else writes FE0F: the LED service's two-pin write leaves LED2 to this driver
  (the rule of `design:interrupts` for a register written by a handler and by the main context).
- The pin's register and its two levels come from the board's pin table (`BOARD_PIN_LED2_REG`, `_ON`, `_OFF`; lit = 0 on
  both boards); a board without a second LED links no software PWM.
- An erase stalls the core 45-300 ms (`flash/README.md` FL.STALL) with the pin at its last level: a lit pin would flash
  bright for that time. Every erase from the running MCU (settings store, update service) first holds the slots
  (the period kept, p = 0 for the handler) and drives LED2 dark, and gives the period back after the stall, with
  Timer2 enabled throughout (the halt evidence of `watchdog.md`); every level is at most 50 %, so dark is nearer than
  lit. A port
  program byte stalls about 30 us: no change.
- Edge timing: while the backlight PWM does not run, Timer2 is a high-priority interrupt and each edge follows the
  overflow by the handler's fixed first part. While the backlight PWM runs, Timer2 is low (`backlight.md`
  priorities): an edge can wait for one Timer1 run (60 us, up to 80 us) or a running INT0 / INT1 handler. The slot
  boundaries come from the auto-reload, so a late edge does not move the next ones; at 20 % an 80 us delay is 8 %
  of one on-time and averages out (OF-LED-SLOTJIT).
- Power saving and idle: the tick runs on, so the dimmed green LED works in every LED state.

### Code (part 2)

- `hal/led_soft.c` / `.h`: `led_soft_set(n, p)` (refuses a period of 1 or above LED_SOFT_P_MAX = 5 and an n outside
  the period: E_ARG, nothing changed), `led_soft_erase_begin()` / `led_soft_erase_end()` around the erase command
  of the settings service and of the update service; the three bytes `k_led_p` / `k_led_n` / `k_led_s`
  (`kernel/kshared.h`). The slot work is the macro LED_SOFT_SLOT() in the Timer2 handler (`kernel/isr_timer2.c`),
  the same text the host test runs.
- Linked in every image since the LED menu (part 3; part 2 linked it where the core test is): the handler, the pin
  writer `gpio_leds()` and the erase callers test LED_SOFT_IMAGE as a constant, so a board without a second LED on a
  pin without PWM carries no slot code and no bytes.
- The levels of the core test: 50 / 25 / 20 % = periods 2 / 4 / 5 with one lit slot (LED_SOFT_P50 / P25 / P20).

### Red LED without PWM0 (`BACKLIGHT=hw-pwm`, BL-170)

The chip has one PWM0. In an image whose backlight uses it (`backlight.md` "Hardware PWM") `hal/led_pwm.c` is not linked and the slots light both
LEDs (`LED_SOFT_RED` in `hal/led_soft.h`):

- One period and one count for both, on the pins `led_soft_pins()` names (`k_led_pins`). The LED service never asks for two different lights at
  once: a state has one level, and the colour says which pins show it.
- Levels 100 / 50 / 25 / 20 % as on the green LED, exact on both. The breath of the red LED has the steps of the green one (9 at 100 %)
  in place of 4096 duties: visibly coarser. That is the price of the mod.
- An erase darkens both. `gpio_leds()` leaves both pins to the slots while they run.
- Core test 10 sets the red LED by the slots: levels 0, 2, 3 and 4 (off, 25 %, 50 %, on); the others end refused with E_ARG.

On the board: lit time 0 / 0.252 / 0.504 / 1 at levels 0 / 2 / 3 / 4, pin 45 a GPIO all the time.

Default images are built without it, byte for byte as before.

### The RTD2556T board (`rtd2556t_97`, BL-578)

LED1 is P8.4 and LED2 is P8.5 (`board/rtd2556t_97.md` "Pins"), both lit by a low pin. Neither has a PWM function, so both
take the slots as above, with the same levels. What differs from the first board is board data only:

- The pins are open drain, as in the factory firmware: the LED's supply is not measured, so no pin is driven high.
- The driver and the slots take the registers and the two levels from the board's pin table (`BOARD_PIN_LED1_REG`, `_ON`, `_OFF` and the same
  for LED2 in `board_gen.h`).
- The factory firmware's looks are those of the first board: LED1 while it searches and in power saving, LED2 with a picture. So the
  defaults of `led_menu.md` stay, and on the board the pins follow them. The colour names of the menu are right:
  the user has seen green with a picture and red otherwise.

### Proof plan (code stage)

1. Host test `tests/host/test_led_soft.c`: the slot handler body for every level over 100 periods (lit slots,
   period, two pin writes per period, none at p = 0), the driver's order (EA off, bytes, pin, EA back), a steady
   level stops the slots before its pin write, the erase hook drives the pin dark.
2. DEBUG core test 11 (`core_test.md`, as test 10 for pin 46 through FE0F): a = 0 off, 1 / 2 / 3 = 50 / 25 / 20 %,
   4 on, 5 = 10 % refused (E_ARG, the floor); results: reads, lit reads, dark to lit changes, milliseconds; expected
   the lit time fraction = n / p within one slot per run and changes / milliseconds = 1 / p. Test 11 needs
   interrupts on (the tick makes the edges).
3. Emulator: test 11 on the DEBUG image; with the backlight PWM running at mid duty as well. The emulator needs the
   pin 46 level on FE0F reads in its LED model (board result below): its generic answer to a tight poll of one
   address would flip the samples.
4. Bench (DEBUG image, bench gate): test 11 for every level, the 0x35 slave, the picture CRC and the lock unchanged
   while the LED dims. No photo, no eyes.

### Board result (part 2)

Test 11 on the DEBUG image of main a90bbf79 (emulator leg first, then the board, LIT before
and after every test), once with the backlight steady on (100 %, no backlight PWM) and once with the backlight PWM
at 50 % (DEBUG backlight duty command), 49152 reads of pin 46 through FE0F per level:

| level | backlight | lit reads | lit time fraction | dark to lit changes / ms | frequency |
|---|---|---|---|---|---|
| steady on (a = 4) | 100 % | 49152 | 1 | 0 / 141 | - |
| steady off (a = 0) | 100 % | 0 | 0 | 0 / 82 | - |
| 50 % (P 2) | 100 % | 18234 | 0.5035 (0.5) | 52 / 104 | 500 Hz |
| 25 % (P 4) | 100 % | 7870 | 0.2469 (0.25) | 22 / 91 | 242 Hz |
| 20 % (P 5) | 100 % | 6255 | 0.2005 (0.2) | 18 / 90 | 200 Hz |
| steady on (a = 4) | 50 % | 49152 | 1 | 0 / 156 | - |
| steady off (a = 0) | 50 % | 0 | 0 | 0 / 91 | - |
| 50 % (P 2) | 50 % | 18120 | 0.5002 (0.5) | 57 / 114 | 500 Hz |
| 25 % (P 4) | 50 % | 7950 | 0.2486 (0.25) | 25 / 101 | 248 Hz |
| 20 % (P 5) | 50 % | 6108 | 0.1957 (0.2) | 19 / 99 | 192 Hz |

- The driver took P / N as designed (2 / 4 / 5 with one lit slot, 0 / 0 off, 0 / 1 on), P10.1F reads 01 (push-pull
  output) at every level, FE0F read once before the samples 00 (lit) / 01 (dark) as the level. a = 5 (10 %, 10 slots)
  ended refused with E_ARG and nothing sampled; a = 6 (outside the test's range) refused in main with E_ARG.
- The frequency column is changes over the sampling milliseconds (the tick count is +- 1 ms and the window starts
  anywhere in a period, so 22 changes in 91 ms stands for the 250 Hz of a 4-slot period); the changes match
  ms / (P x 1.00012 ms) within 2 at every level.
- Read times: a lit read of the loop takes 2.87 us and a dark read 1.67 us with the backlight steady (the same as
  test 10 on pin 45 and as the emulator), 3.17 / 1.85 us with the backlight PWM at 50 % (its Timer1 handler takes
  about 10 % of the time); the lit time fractions are weighted by the times of the same run.
- The emulator gives the same answer (largest deviation from the level 0.006 without, 0.004 with the backlight PWM)
  once its LED model answers FE0F reads with the pin 46 level: without it, the emulator's generic answer to a tight
  poll of one address flipped one sample in ten (the first emulator leg failed the steady ends, a board-independent
  fault of the emulator, not of the firmware).
- Not measured in this run: the picture CRC while the LED dims (the lock was LIT after every test); the LED menu
  stage (part 3) adds the check with the picture on: the CRC does not change (`led_menu.md` "Board result (part 3)").

### Open facts (part 2)

| id | question | belief now | test |
|---|---|---|---|
| OF-LED-SLOTJIT | How far does the green LED's on-fraction spread while the backlight PWM runs and the debug slave is polled | answered: at most 0.0043 from the level with the backlight PWM at 50 % and 0.0035 without, over windows of 90-114 ms while the bench polled the debug slave for the result | core test 11 with the backlight PWM at mid duty, on the emulator and the board |
| OF-LED-PIN46READ | Does FE0F read the pin 46 level (not only the latch) as FE0E does for pin 45 | answered yes: every read lit at steady on, none at steady off, the dimmed levels at their fractions | core test 11 on the board: lit reads at a = 4, none at a = 0 |
