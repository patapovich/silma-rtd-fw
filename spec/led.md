# LED dimming

Requirements and register recipe for dimmed status LEDs (BL-155). This
first part is a desk result: what the chip and the board allow, the PWM0 recipe for the red LED and the proof plan.
No code uses it yet; the LED menu choice Dim still equals On (`svc/svc_led.c`).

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

## Rules the code part has to change

| rule | today | needed for the LED PWM0 |
|---|---|---|
| M1A.PWM (`edp/never_write_panel.tsv`, gate table `tools/gen_never_write.py`) | FF3A-FF53 never written: no PWM output reaches the backlight adapter | the LED service writes only the PWM0 fields above; the backlight reason still holds because pin 80 stays a GPIO. The rule narrows to "no PWM0 pin function on the backlight pin, no write to the other channels"; FF3A writes keep bit 6 (a gate case like the core SFR rules) |
| R1.CLKSTOP (`never_write.tsv`) | FFF2 never written, bits 7:6 never 1 | unchanged for bits 7:6; a write of bit 0 is allowed (read-modify-write of the byte) |
| debug poke allowlist | the PWM block is refused | a LAB / DEBUG proof writes the PWM0 rows through its own command, not by pokes |

## Proof plan (part 1 code)

1. Host test: the divider and duty values against the formula for every level, the write order (pin last on start,
   first on stop), FF3A bit 6 kept.
2. emu2: a PWM0 model of the rows above (FF3A bit 0, FF3B, FF3D / FF3E, FF49, FF53, FF46, FF48, FFF2 bit 0) that drives
   the pin 45 level when P10.1E selects PWM0; the run checks the period and the on-fraction of the pin per level.
3. Bench (DEBUG image, `benchrun gate`): the rows read back after each level; the pin 45 level sampled by the firmware
   many times over a few periods (FE0E reads the pin level while FE60 = 1, if this holds with the PWM0 function:
   OF-LED-PINREAD); the on-fraction matches the level within the sampling error; no change of the 0x35 slave, the
   picture CRC or the lock while the LED dims. No photo, no eyes.

## Open facts

| id | question | belief now | test |
|---|---|---|---|
| OF-LED-PWMCLK | Which clock does source 0 of FF3A bit 0 select (crystal 14.318 MHz or the trimmed internal oscillator), and does the M2PLL source stop in power saving | crystal (one database: "crystal"; sibling reference code: internal oscillator divided down) | the period measured by pin sampling against the tick with source 0 and with source 1 (M2PLL, 350.8 MHz: N = 27 gives 3059 Hz) |
| OF-LED-PINREAD | Does FE0E return the pin 45 level while the pin function is PWM0 | yes (the read source FE60 selects the pin, not the port latch) | the bench sampling above at duty 0 %, 50 % and 100 % of the PWM (not the GPIO ends) |
| OF-LED-DIV1 | Is the first divider a power of two (1, 2, 4, 8) | yes | one period read with M = 1 against M = 0 |
