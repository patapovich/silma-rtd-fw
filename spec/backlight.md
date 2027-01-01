# Backlight dimming

Requirements for backlight brightness in Silma, written 2026-12-11 before the M3 work starts. The first
slice (2026-12-12) is a DEBUG feature; what is measured stands with the open facts at the end.

## What the board allows (PCB800869 + YKLZJB-V2)

| fact |
|---|
| No scaler PWM output reaches the adapter. Only two pins can carry PWM0: 45, which drives the LED, and 80, which is a GPIO here. Pin 79 has no PWM function, and none of its test-bus signals follows the PWM0 duty |
| Dimming is possible only by switching BL_EN (pin 79, `board/pcb800869.md`, backlight enable) as a software PWM, and only with R4 of the adapter bridged |
| BL_EN drives the boost IC's EN pin. The converter dims cleanly with PWM on EN (100 and 300 Hz bit-banged over ISP) |
| Every EN-on restarts the boost converter, so a pulse has a minimum useful length. With the factory firmware's interrupt load, ON pulses of 55 us flickered at 1.91 kHz and 64 us did not; the patch kept ON >= 75 us and OFF >= 41 us. How much of this is the IC and how much is interrupt jitter is not known (OF-BL-MINPULSE) |
| A flash status-register write or program stalls the MCU; an interrupt-driven PWM freezes in its current phase meanwhile (bright or dark blink) |
| The panel (LP097QX1) gives no PWM frequency or minimum duty; the LED driver is on the adapter |

## What the bench board's earlier dimming patch did (reference, not a model)

Timer1 interrupt toggling FE23, frequency chosen per duty from a 16-entry table (667 Hz - 1.91 kHz), 8-bit duty
with 13/255 as the lowest steady value, state kept in unused PWM1-PWM5 registers, interrupt code copied into all
nine banks, Timer1 priority re-asserted every period because other code rewrote IP, flash saves deferred 1.5 s and
status-register writes made volatile to hide blinks. These were workarounds for code Silma does
not have; Silma does not copy them.

## Requirements

| key | requirement | reason |
|---|---|---|
| BLD.METHOD | The board spec names the dimming method: `soft-pwm` on an enable pin (this board), `hw-pwm` channel + pin, or `dpcd` (eDP panel backlight registers). One backlight service serves all three; this board uses `soft-pwm` on pin 79, `rtd2556t_97` `hw-pwm` with PWM5 on P6.5 ("Hardware PWM" below). The method follows from the pin line `backlight dimming` of `hw/boards/<board>.conf` (tools/target.py); `make BACKLIGHT=hw-pwm` builds PCB800869 for the board mod below, in a build folder of its own | other boards route a scaler PWM (e.g. adapters with a PWM input); broad support |
| BLD.PIN | `soft-pwm` keeps pin 79 at function 0x02 (open drain) and writes only FE23; the phase lives in RAM, never read back from FE23 (a released pin reads 0) | rule BL.PIN |
| BLD.FREQ | One fixed frequency wherever it can make the light (no per-duty frequency table). Target 1-2 kHz; the value is set from OF-BL-JITTER and OF-BL-MINPULSE. Only the dark end goes below it: BLD.DARK. `rtd2556t_97` has 3496 Hz for every brightness ("Hardware PWM") | constant flicker spectrum; the table was a jitter workaround |
| BLD.DARK | Light below the shortest ON pulse at the set frequency is made with that ON pulse and a longer period, down to 318 Hz at 0 % ("Dark end" below). Never a shorter ON pulse, never a dimmed picture. `rtd2556t_97` is the exception: its driver takes shorter pulses without a flicker, so it stays at one frequency ("Hardware PWM"). No frequency of the dark end within 3.5 Hz of a multiple of 24, 25 or 30 Hz | 75 us ON is the limit, and 13.6 % light is too much for a dark room; a slow beat against the frames shows as a moving band |
| BLD.SYNC | Only if the free-running PWM shows a beat or bands on the panel at 1815 Hz (OF-BL-BEAT): then the frequency becomes an integer multiple of the D-domain frame rate (e.g. 60 Hz x 30 = 1800 Hz) and its phase is re-aligned once per frame from the D V sync; free-run without a picture | no beat or rolling band against the panel refresh; a multiple of the frame rate helps only when the PWM is locked to it |
| BLD.ISR | While the PWM runs, its timer interrupt is the only high-priority interrupt that returns (the watchdog's INT2 stays high: it runs once, into the reset); no other code writes its priority bit. The length of a pulse does not depend on when the interrupt comes nor on the code cache: its end is written at an exact timer count after its real start. Ordinary periods run in a short handler that touches no banked code or data | edge jitter far below the minimum pulse; code from the flash takes about 3 us per line |
| BLD.RES | Duty resolution at least 10 bits effective; every single period meets the minimum ON/OFF pulse. Met without spreading a fraction over periods (sigma-delta): one Timer0 count is 1/4026 of a period (12 bits), and at the dark end the period moves in counts too ("Dark end" below) | smooth dark end; 8 bits gave a coarse bottom step |
| BLD.EDGE | A new duty takes effect only at a period boundary. On, off and brightness changes ramp (length a in M3, about 100-300 ms); brightness changes: BLD.RAMP | no glitch, no visible step |
| BLD.RAMP | With the backlight on, a new brightness is reached in 150 ms (`BL_RAMP_MS`), the lightness L* moving evenly with the time; one step per display frame, after the display enable stop that the OSD fades use too ("Brightness ramp" below) | a key step of the Brightness is a move, not a jump; the slider fill can move on the same frames |
| BLD.CURVE | Brightness 0-100 % maps to the light on a perceptual curve (CIE L*); 0 % is the lowest steady light (BLD.DARK), not off (on `rtd2556t_97` where the light just begins: "Hardware PWM"); 100 % is steady on (no PWM) | even steps; the patch's curve 13/255 at 0 % is the starting point |
| BLD.FLASH | Settings saves are designed around the PWM: no non-volatile status-register write on a normal save, programming split into pieces that fit inside the longer PWM phase (or the PWM held in its longer phase for one piece), save deferred until the value is stable | no blink by design, not by later patch |
| BLD.ORDER | Panel power order stays as M1a: the backlight service starts the PWM only in the panel's LIT state and stops it (pin released) before any panel-off step; T14/T15 (PWM vs LED_EN) do not apply because EN is the PWM | `edp/panel_power.md` |
| BLD.SAFE | Every crash, watchdog and ISP-halt path leaves pin 79 released (backlight off), as in M1a | rule M1A.BL.FIRST |
| BLD.OBS | The debug status block shows method, frequency, duty, effective resolution, last phase error against D V sync and the count of late edges; emu2 checks edge times from the trace | machine verification, no eyes on the panel |
| BLD.DDC | DDC/CI VCP 0x10 and the OSD brightness set the same value; a DDC/CI set is not saved to flash | as the patch: automated changes never touch flash |

## First slice (DEBUG images, 2026-12-12)

Software PWM at one free-running frequency for every duty. DEBUG images without LAB and with the RUN clock held it
first; since the release slice below, release images hold it too. LAB and crystal-clock images hold none of its code
(gate `image`). Steps: `seq/bl_pwm.tsv`.

## Release slice (release images)

the brightness belongs in the bench rest image (silma_home, a release build).

- Release and DEBUG images without LAB and with the RUN clock hold the soft PWM of the first slice, same code, same
  limits (75 us ON / 41 us OFF, floor 20 us, OF-BL-MINPULSE not lowered) and 1815 Hz. LAB and crystal-clock images
  hold none of it (gate `image` BLPWM).
- The release debug slave stays read-only: the commands `C5 13` to `C5 15` and `C5 4D` are DEBUG code
  (svc/svc_panel_dbg.c), not in release.
- At duty 100 % (the value after every boot) nothing differs from an image without the PWM (first slice): no
  interrupt, Timer1 off, the old priorities. A release image without a brightness caller therefore runs as before.
- Bank 0 room: ip/scaler went to bank 5 for it (docs/banking.md "Scaler in bank 5"); the PWM code itself stays in the
  common area (handler and HAL resident, BLD.SAFE paths need it without a bank).
- Brightness source: the firmware menu's Brightness value (first page and quick card, one value) goes to the
  backlight through svc_bl_brightness() (svc/svc_bl.c, code bank 5) at every change. Images without the PWM keep the
  value only.
- Start value 100 % (spec/osd/menu.tsv): steady on, the light of an image without the PWM. It equals
  the PWM's own value after a boot, so the menu start makes no call; the first PWM edge comes with the first change
  below 100 %.
- Map (BLD.CURVE, BL-187 part 1, 2026-12-18): the brightness is the CIE lightness L* and the light its
  luminance Y = ((L* + 16) / 116)^3 (the straight part L* x 27 / 24389 below L* = 8), an effective gamma of about
  2.4 at mid range (the perceptual curve "gamma ~2.2" of BL-187, as the standard lightness). Y is a level of the usable band
  (`bl_pwm_level()`, 1/32768 steps): the share of the ON time in the period = darkest share + Y x (largest share - darkest
  share), the largest the period less the shortest OFF time at 1815 Hz (92.5 %), the darkest the shortest ON time at 318 Hz
  (2.4 %, "Dark end"); 100 % = steady on. So no step falls into the dead bands under the ON limit or over the OFF
  limit (before BL-187: duty = brightness, values below 13.6 % and from 92.5 to 99 % gave the same light, bench run
  m3fin-2026-12-15 (private log, NOTE-brightness-map.md)). From 99 to 100 % the light jumps by the OFF limit until
  OF-BL-MINPULSE lowers it. The debug command `C5 13` still sets a raw duty in per cent, at the set frequency.
- DDC/CI VCP 0x10 and the settings store (M3, BLD.DDC) end at the same svc_bl_brightness().

### Dark end (BLD.DARK, BL-109, 2026-12-20)

With one frequency the darkest light is the shortest ON pulse in one period: 13.6 % at 1815 Hz, at 0 % brightness. A shorter
pulse is not steady, so the dark end lowers the frequency: the same pulse, a longer OFF time. The
arithmetic is in lib/bl_duty.c.

- The level gives a share of the ON time. Where it asks for less than the shortest ON time at 1815 Hz (brightness 0 to
  42 %), the ON time stays at that limit and the period is ON time / share. The two parts meet at the limit: no step.
- 0 % is 318 Hz: 300 Hz was steady and dark enough to a person, but it is 5 x 60 Hz; 318 Hz
  is 18 Hz from it, 12 Hz from 330 Hz, 7 Hz from 325 Hz and 6 Hz from 312 Hz.
- Frame rates: a frequency that, rounded to 1 Hz, lies less than 4 Hz from a multiple of 24, 25 or 30 Hz (with them
  48, 50 and 60 Hz) goes down to the next one that does not, by at most 19 Hz, and the ON time grows by the same part, so the light stays: at
  most 6 % (80 us). The real rates lie up to 0.1 % under the nominal ones (59.94 Hz): up to 1.8 Hz at the top of the dark
  end, so with the rounding the beat there is 1.7 Hz or faster.
- During a ramp the frequency glides with the light, a new one at each step (BLD.RAMP); a period always ends whole (BLD.EDGE).

| brightness | ON, counts (us) | frequency | light (share of the ON time) | before |
|---|---|---|---|---|
| 0 % | 551 (75.4) | 318 Hz | 2.40 % | 13.7 % |
| 1 % | 568 (77.7) | 321 Hz | 2.49 % | 13.8 % |
| 5 % | 557 (76.2) | 380 Hz | 2.90 % | 14.1 % |
| 10 % | 559 (76.5) | 446 Hz | 3.41 % | 14.6 % |
| 20 % | 557 (76.2) | 668 Hz | 5.09 % | 16.1 % |
| 30 % | 551 (75.4) | 1063 Hz | 8.01 % | 18.6 % |
| 40 % | 551 (75.4) | 1662 Hz | 12.5 % | 22.6 % |
| 43 % | 574 (78.5) | 1815 Hz | 14.3 % | 24.1 % |
| 50 % | 765 (104.7) | 1815 Hz | 19.0 % | 28.2 % |
| 80 % | 2153 (294.6) | 1815 Hz | 53.5 % | 58.4 % |

- Resolution (BLD.RES): one count of the ON time is 0.025 % of the light of 100 %; at the dark end one count of the period is
  0.004 to 0.025 % of the light it has. The arithmetic itself keeps 1/8 count, at most 0.13 % of the light at 0 %.
- The frequency lock of `C5 4D` (DEBUG) keeps one period, so while it is on the dark end stops at 13.6 % light as before.
- On the board: every brightness from 45 to 0 % at its frequency, 0 late ends of pulses with held keys
  through the dark end both ways.
- Not looked at by a person yet: the glide, and the dark end for longer than 20 s or with a moving picture (OF-BL-BEAT).

### Brightness ramp (BLD.RAMP, BL-187, 2026-12-19)

- Length 150 ms [BL-187 asks 100-200 ms; longer than the key repeat of 125 ms (keys/timing.tsv), so a held key moves the light on without a stop between two repeats]. Straight in L*, so every part of the way looks alike; kept
  in 1/8 %, where the level is the exact cube x^3 / 24389 with x = 8 L* + 128 (straight part below L* = 8: x 110592 /
  24389). A 1 % step takes 8 such steps, a 5 % step 40.
- A step follows the time since the last one: at every frame rate, and with a missed or no display frame, the ramp keeps
  its length. One step counts at most 75 ms (a longer stall of the main loop stretches the ramp, no jump).
- A new value during a ramp: on from the light of now, 150 ms to the new goal. The same value again (the store hands a
  menu change on) leaves the ramp alone.
- At once, without a ramp: the backlight is off (the value waits for bl_pwm_start()), it goes off during a ramp, and
  svc_bl_now() (the updater's steady light before the flash stalls the MCU, update/protocol.md).
- Frame tick: svc_bl_brightness() posts EV_OSD_RAMP; svc_osd, the owner of the frame edges (osd/README.md "Fade
  timing"), calls svc_bl_frame() in the pass after each display enable stop it sees, also while no OSD shows. An edge wait that ends
  without the edge gives no step; without display frames a step comes every 75 ms. A page fade or a
  cursor move keeps the timer; the ramp steps at the fade's edges and goes on after the move.
- The frame edge is for the OSD's moves on the same tick; the light itself needs none: the PWM takes every new duty at its
  own period start (BLD.EDGE), about 0.55 ms after the step at most.
- The debug command `C5 13` (raw duty) does not ramp.
- On the board: one step a frame at 30 and 60 Hz, on the even way, no step back with keys one after
  the other over the whole range, 0 late ends of pulses.

### Frame lock (BLD.SYNC, DEBUG, BL-187, 2026-12-19)

`C5 4D m` in DEBUG images with the PWM (not LAB, not DP); release images hold none of it. It is the measured A/B of
BLD.SYNC: m = 1 leaves the PWM free-running at 1815 Hz and logs its phase, m = 2 locks it to the display frames and logs
the same, m = 0 ends both (the state after every boot).

- Phase: Timer0 counts from the rising edge of the light to a display enable stop (the end of the active region, the edge
  of the OSD fades). One edge about every 100 ms is timed: the time before the last look that saw nothing and the time
  after the one that saw it lie up to 50 us apart, the middle is taken; farther apart (an interrupt between them) is no sample.
- Lock: N = the whole number of periods in a frame nearest to 1815 Hz (30 at 60 Hz, 61 at 30 Hz, 36 at 50 Hz). The
  period is set in whole Timer0 counts (1 count = 248 ppm) for the time up to the next sample: the mean of the
  periods set so far (each takes 1/8), which is the one that fits the frames, and half of the phase error. So the mean frequency
  is N x the frame rate and the phase stays near its target, 3/4 of a period. At 30.00 Hz the rate lies on the edge between
  N = 60 and 61: the measured rate of the input decides (30.00 Hz gave 61, 30.01 Hz gave 60).
- Measured: free, the frame edge goes through the whole period; locked, it stays within 5 to 13 % of a
  period at duty 5, 30, 50 and 90 % and over 14 duty steps (30 and 60 Hz). Until START_LATE_MAX was raised (2026-12-19) duty 5
  and 30 % gave 15 to 20 %: each new period moved the PWM by up to 42 us. Nobody has looked at the light yet: OF-BL-BEAT
  decides whether a release image gets the lock.
- The period goes the way of a new duty (double buffer, BLD.EDGE): no period is cut, the pulse limits stay.
- A new refresh rate, no picture or the backlight off: free-running again, then a new start. After 16 waits in a row
  without an edge the search pauses for 200 ms (until 2026-12-19 every 16th miss did, also single ones while locked: the
  phase ran off by up to 466 counts, 12 %, in the pause).
- It needs a running PWM: at duty 100 % (the state after a boot) there is no phase and the log stays empty; set `C5 13`
  first. While locked, `C5 14` changes only the frequency the PWM returns to, and the status block shows that one.
- The log is `svc_bl_sync_log` (svc/svc_bl_sync_dbg.c): the last 64 phases, the numbers of the lock, missed and coarse edges, and
  the period count with the ms of the newest wait (the mean frequency from two reads). Beside it the handler keeps
  `k_bl_start_max` and `k_bl_moved` (the latest start on the long way, the starts that moved the PWM; `C5 4D` clears them).
  The bench reads all three over 0x35 at their addresses in the link map; the log lies at the fixed XDATA DC90-DD24 and has no
  defined content before the first `C5 4D`.

What the timers and priorities did before it:

| source | use | priority |
|---|---|---|
| Timer0 | unused | - |
| Timer1 | unused, 16-bit mode set (TMOD = 0x11), stopped | - |
| Timer2 | 1 ms tick and watchdog kick | high (IP = 0x20) |
| INT0 | TMDS clock detector | low |
| INT1 | debug slave 0x35 | low |
| INT2 | watchdog threshold: crash record, reset | high (EIP = 0x01) |

With Timer2 high, every tick could hold an edge back for the length of the tick handler. So the priorities change, and
only while the PWM runs:

| | duty 100 % (default), panel not LIT | PWM running |
|---|---|---|
| IP | 0x20: Timer2 high | 0x08: Timer1 high, Timer2 low |
| EIP | 0x01: INT2 high | 0x01 |

- At 100 % nothing differs from an image without the PWM: no interrupt, the old priorities.
- Timer0 runs free as the time base of the PWM and is stopped with it; it has no interrupt.
- Timer2 low: a tick waits for the end of a running INT0 or INT1 handler. TF2 keeps one tick, so ticks are lost only
  behind a handler longer than 1 ms. The INT1 burst reply masked Timer2 already.
- The watchdog path is unchanged: INT2 stays high. It can wait for one run of the PWM
  handler (60 us, up to 80 us for a pulse made in one run; once at a new duty up to about 250 us, two pulses of at
  most 110 us made in one run).
- Code that clears EA (critical sections) can still hold an edge back. The lead covers windows up to about 10 us; the
  longer ones are listed at OF-BL-JITTER.

| quantity | value |
|---|---|
| lowest frequency (0 % brightness) | 318 Hz, 22981 counts |
| frequency after a boot | 1815 Hz |
| period | 4026 Timer0 counts at 1815 Hz |
| shortest ON after a boot | 75 us = 549 counts (13.6 % at 1815 Hz) |
| shortest OFF after a boot | 41 us = 300 counts (92.5 % at 1815 Hz) |
| late end of a pulse | more than 2 us after its time |
| frequency range (`C5 14`) | 1000-2400 Hz |
| floor of both pulse limits (`C5 15`) | 20 us |
| time base | Timer0, 16-bit, free-running while the PWM runs |
| lead of the interrupt | 170 counts (23 us) before the end of a pulse |
| pulse made in one handler run | up to 366 counts (50 us) |
| the same for a pulse that starts on the long way of the handler (a new duty) | up to 800 counts (110 us) |
| margin on both pulse limits | 2 counts |

- Frequency and pulse limits are debug values to compare by eye in one session. They live in RAM; the values after a
  boot are the ones above. Main computes the lengths; the handler only takes them, after a pulse.
- A frequency and limits that do not fit together (ON limit + OFF limit longer than the period) change nothing.
- With limits below the defaults the boost converter is outside what was measured (OF-BL-MINPULSE): only with a person
  in front of the panel.
- The limits are applied to the counts, not only to the command: at 1815 Hz a duty below 13.6 % gives 75 us ON,
  one from 92.5 to 99 % gives 41 us OFF. The defaults stay until OF-BL-MINPULSE is measured.
- The shorter phase of a period is the pulse: ON below 50 % duty, OFF above. The light depends on its length, not on
  its place. So its start is written when the interrupt comes, and its end at an exact Timer0 count after that real
  start. The starts follow the period whatever their delays, so the frequency stays.
- The interrupt for the end comes 23 us early. The loop that waits for the count writes the pin in every pass, with the
  old level until the time is there: the pass that makes the edge runs from the code cache like the ones before it.
- A pulse of up to 50 us is made in one handler run, start and end. A new duty takes the long way through the handler,
  whose code comes from the flash: a pulse of up to 110 us that starts there ends in the same run too, or the interrupt
  for its end would come late. With ON limits set below the default the first light pulse after a
  dark one can still end late once.
- Every period starts with its rising edge: a light pulse (ON, below 50 %) is the start of its period, a dark pulse
  (OFF, above 50 %) its end. A new duty is a double buffer: main writes the next lengths and sets the pending flag last;
  the handler takes them only at a period start (the start of a light pulse, the end of a dark one), so the running
  period always ends on its old values. Crossing 50 % no phase is longer than a period: light to dark, the period
  start is a bare rising edge and the dark pulse comes at its end; dark to light, the light pulse starts with the end
  of the dark one and its end is counted from that exact time (BL-187 part 1, 2026-12-18; before: the pin stayed one
  whole period at the new long level, a light or dark flash at every crossing).
- The starts stay on the grid of the period also when one is late: only a start more than 700 counts (96 us, under a quarter
  of the period at 2400 Hz) late moves the ones after it. The limit was 256 counts (35 us) until 2026-12-19: the run that takes
  a new duty comes from the flash and was later than that now and then, so a new duty could move the PWM.
- The kernel writes the uptime into the boot record once a second. It masked interrupts for the whole copy, about 130 us,
  which would lengthen one pulse per second: a visible tick at a low duty. Now only the store of the uptime and the check
  byte is masked (`debug_slave.md`, boot record), in every image. The same for the other stores of the record since
  2026-12-19: the boot count after 30 s (once per boot) and the debug commands that clear the record or set the next-safe flag.
- Order: the PWM starts in the step VIDEO -> LIT after the pin is on, or by a command in LIT. It stops before every
  backlight-off write: normal off, fault off, retrain, panel VCC off.
- Crash path and deliberate reset: interrupts are off before FE23 = 1. A hardware watchdog reset returns FE23 to 1.
  `C5 02` (interrupts off) leaves the pin in its phase until that reset, as it left the backlight on before.
- ISP halt: the MCU cannot act, the pin keeps the phase it was in. The restart runs crt0, which releases the pin
  first, as in M1a.

## Hardware PWM (BLD.METHOD `hw-pwm`, BL-484)

For a board whose backlight has a brightness input beside its enable: a PWM of the chip makes the brightness, the enable only
switches the light. First board: `rtd2556t_97`, PWM5 on P6.5, enable P6.4 (`board/rtd2556t_97.md`). `hal/bl_hw.c` stands in place of
`hal/bl_pwm.c` and the Timer1 handler (module table condition `hwpwm`), with the same functions, so brightness, curve and ramp
(BLD.DDC, BLD.CURVE, BLD.RAMP) are the same code on both boards.

**The PWM block** (FF3A-FF54) is the same on the RL6492 and the RL6432: six channels, PWM0 to PWM5, with shared registers. `hal/pwm.h`
has the steps on one channel; the red LED's driver (PWM0, `led.md`) and the backlight's are both made of them, and each changes its
own bits only. FF3A (the clock sources) also holds a watchdog enable and is never written: every channel runs from the crystal, so
power saving does not change its frequency. A duty is written low byte first; the high byte loads both, and a running channel takes it at the
end of its period (BLD.EDGE).

**What the board gives** (`[backlight dimming]` and the pin line of its file, `build/board/<board>/bl_pwm_cfg.h` made from them, `BOARD_BL_PWM_*`; the never-write table of the board opens these registers and no
others): the channel and the pair it shares registers with, the second divider, which level is dark, the shortest light, and the pin.

| choice on `rtd2556t_97` | value | reason |
|---|---|---|
| frequency | 3495.6 Hz: crystal / 4096 | the highest the crystal gives with 12 bits (BL-541): 15 times the 233 Hz of the first images; the factory firmware runs it at 184.0 Hz, second divider 12F, after 122.7 Hz for its first 0.23 s, and starts the period anew at every display V sync (240 Hz). Free-running (BLD.SYNC), so away from the frames (BLD.DARK): 4.4 Hz from the nearest multiple of 24, 25 or 30 |
| resolution | 4096 counts a period | BLD.RES |
| level | the pin high = dark; the duty is the dark part | the factory's duty runs against its brightness value, and seen by eye. Full light is a duty of 0, a pin that never moves |
| 0 % | 165 counts, 4.0 % of the period = 11.5 us | the pulse at which the eye sees the light begin; the user chose it for both supplies (2026-12-28). It was 98 counts, the share of the first board (BLD.DARK), black to the eye |

**One frequency for every brightness** (BL-541). The images of 2026-12-26 and 27 made the dark end with six dividers, 3496 to 233 Hz, so that no
pulse was shorter than 103 us. A person compared five ways on one board, by a row in the menu: that one, and one
frequency of 3496, 1165, 318 or 233 Hz. 3496 Hz changed the most evenly, had the darkest 0 % and showed no flicker.

It is darker at 0 % than 233 Hz with a fifth of its share, so the driver gives less light than the share when the pulse is short: it starts late,
by some microseconds at least (reckoned from the look, not measured). With a driver like that a new divider at the same share is a step in the
light, and the light even grows at some of the steps down: 7 % for a driver 10 us late. That is why no divider changes any more.

**The curve begins where the light begins** (BL-597). The first board never makes a pulse shorter than 75 us, so a late start takes about the
same part of every dark pulse there. Here the dark pulses are some 10 us long: with the curve counted from 98 counts and a driver 7.5 us late
it is black under 2.3 % brightness, and one step of 1 % there more than doubles the light (reckoned). A person who knew the first board saw it
as less smooth. In a trial image they looked for the pulse at which the light begins, 165 counts, and compared the curve from 98 counts, from
that edge, from 98 counts above it, and the software PWM of the first board on this pin. The curve from the edge was the best compromise, on 5 V
and on 12 V, without a flicker. What is left: the curve does not look the same on the two supplies, and one number is kept
for both (OF-BL-DRIVER).

If another board wants a lower frequency at the dark end, the divider can change while the PWM runs. It acts at once and the place in the
period stays; a smaller one can hold the pin 286 us longer, once. 3.5 Hz or more from every multiple of 24, 25 and 30 Hz are the
dividers 1, 3, 6, 8, 11 and 15: 3496, 1165, 583, 437, 318 and 233 Hz.

Other ways to a higher frequency, not used:

- 8 bits instead of 12: 55.9, 28.0 or 18.6 kHz, but 256 steps (BLD.RES asks for 1024) and 2.4 % of light in 6 counts.
- A clock from a PLL needs FF3A, which is never written.
- A period of any length (count mode): FF54 bit 5 makes PWM5 count to a total of 12 bits, FF96 bits 7:4 and FF98, with the duty
  registers as the high part (the addresses). 1432 counts would be 10 kHz with 10.5 bits, 14 kHz the end of BLD.RES. Total and duty
  are then several registers that have to load together, and the mode is not tried on this chip. It is the way on if 3496 Hz can be heard.

Light of a level = the counts of 0 % + level x (4096 - the counts of 0 %), so 100 % is full light without a step before it. On `rtd2556t_97` 10,
25, 50 and 75 % brightness are 209, 339, 889 and 2063 counts. The debug command `C5 13` sets a raw duty in per cent, not below the counts of 0 %. `C5 14`, `C5 15` and `C5 4D` belong to the software PWM and are refused.

| choice on `pcb800869` with `BACKLIGHT=hw-pwm` (BL-170) | value | reason |
|---|---|---|
| channel and pin | PWM0 on pin 80, open drain (P10.32 = 0x04) | the only PWM that reaches pin 80. Never push-pull (0x03): the net behind the wire has a pull-up to 5 V |
| frequency | 317.8 Hz: crystal / 11 / 4096 | the software PWM's at 0 %, away from the frames (BLD.DARK) and seen steady with the shortest pulse |
| level | the pin low = dark; the duty is the dark part | the wire pulls the enable input of the boost converter low. Full light is a duty of 0: the pin never pulls |
| 0 % | 98 counts = 75.3 us of light, 2.4 % | the shortest steady pulse, 75 us |
| red LED | the slots of the green LED (`led.md` "Red LED without PWM0") | one PWM0: pin 45 and pin 80 would show the same signal |

**Order.** The PWM is on its pin from the first frame of the video, 200 ms before the enable (T8; T14 asks for 10 ms), with the
brightness set. It leaves the pin once the panel's supply is off, more than 200 ms after the enable (T15: 10 ms). While the link is
trained again it goes on. A crash, the watchdog and a reset switch the enable off; the reset makes the pin an input.
BLD.ORDER's stop before every backlight-off write has nothing to stop here: no interrupt writes a pin. For the same reason a flash write
needs no window (BLD.FLASH, `bl_pwm_quiet()`).

**A dark image**: `make trial DARK=1` leaves the enable alone and does all the rest, the PWM included. It is for work that halts or restarts the
board often: a halted MCU cannot switch the light off before the supply.

## Board mod: hardware PWM on PCB800869 (optional)

A wire from pin 80 (PWM0) to the adapter's "PWM" test pad (net C, the enable input of the boost converter) and an image built with
`BACKLIGHT=hw-pwm` (`./silma` asks for it when the option `dimming-wire` of the board is `yes`): no interrupt, no blink during flash writes. No default image has it, and nothing is changed on the bench board. BL_EN
(pin 79) goes on switching the light: it reaches net C through R2 (1 kOhm), so the light is on only with BL_EN high and pin 80 not
pulling, and every path that ends in BL_EN off (BLD.SAFE) stays as it is.

Without the wire such an image is at full light at every brightness.

1. Power off, all cables out. Check that R4 is bridged (then BL_EN reaches R2; "What the board allows").
2. Power on with a default image and measure net C against ground with the light on. Pin 80 is not known to stand 5 V: at more than
   3.6 V stop, and change R2 for a divider or put a small n-channel transistor between (then the level turns: not this image).
3. Power off. Solder a thin wire from pin 80 to the "PWM" pad, as short as it goes; check for shorts to pins 79 and 81.
4. Power on with the default image still in: the light has to be as before, because pin 80 is an input there.
5. Write the image of `make BACKLIGHT=hw-pwm`. At 100 % the light is as before; then 50 %, 10 % and 0 %.

Board result on the unmodified board: pin 80 carries PWM0 at 318 Hz with the light asked for within 0.0011 at seven duties, is a
steady 1 as an input, and goes back to one with the panel off. The red LED has its levels from the slots. The double buffer and the restart at a
frame work as the tables say; both stay off: at a frame rate that is no divider of 318 Hz the last period of each frame is cut short.

Not measured, because only the wire can show it: the light of an image with this method, the level pin 80 pulls net C down to, the shortest
pulse and the highest frequency of the boost converter's enable input, and how pin 80 stands the level of net C.

## Open facts (M3, not tested yet)

| id | question | belief now | test |
|---|---|---|---|
| OF-BL-JITTER | Edge jitter of the PWM interrupt under load (HDMI picture, debug slave, timers) | answered with the firmware's own counters, see below: none of about 110 000 pulses ended more than 1.0 us late on the board | a probe on net A for the edges themselves; the counters read Timer0 in the same pass of the loop that writes the pin |
| OF-BL-MINPULSE | Shortest EN pulse the boost IC turns into steady light | ON: between 50 and 75 us (75 us stays). OFF: below 41 us | sweep ON time at a fixed frequency once OF-BL-JITTER is known; light sensor or the user's eye once |
| OF-BL-BEAT | Does the free-running PWM beat visibly against the refresh | not at 1815 Hz (9 Hz or more from every usual multiple) nor at the dark end (3.5 Hz or more, BLD.DARK); at 1800 Hz possibly | a person compares 1800 and 1815 Hz at 30 and 60 Hz, flat grey and a dark picture, duty 50 % and the lowest, and brightness 0, 10, 20 and 30 % for a minute each; on a DEBUG image also `C5 4D 01` (free) against `C5 4D 02` (locked) |
| OF-BL-USB | Why the factory-style dimming flickers on USB power (fine on 12 V): VBUS sag from the boost inrush at each EN-on? | inrush per period; a fixed, frame-locked frequency may or may not help | VBUS ripple at the board input with PWM at 50 %, USB vs 12 V |
| OF-BL-TCON1 | Can TCON1 on pin 79 make a usable PWM | no, by desk check: a TCON output is one rectangle per frame, set by its first and last line and its first and last pixel in the D domain (public register reference of a sister scaler, RTD2668), so it pulses once per frame (60 Hz: visible flicker) or once per line inside the V window (about 1545 x 60 = 92.7 kHz: far beyond what the boost EN follows). The base resistor of pin 79 matters only for this path and is not measured. Closed unless a TCON mode with a kHz-range repeat is found | none planned |
| OF-BL-PIN80 | Does PWM0 reach pin 80 with a pin-function write, and in which drive mode | answered yes, as open drain with 0x1032 = 0x04: the pin has the duty of PWM0, and a 1 of its own while it does not pull. As an input it is 1 too, panel on and off, so a wire to the adapter sees a weak 1 until the firmware drives the pin | the pin read by the MCU; the light needs the wire |
| OF-BL-DRIVER | `rtd2556t_97`: which LED driver is behind P6.5, how much light it makes of a short pulse on 5 V and on 12 V, and whether 3496 Hz can be heard | the part is not identified, and the panel's data sheet gives no PWM frequency or least duty. By eye the light begins at a pulse of 11.5 us (165 counts), 3496 Hz is without a flicker, and the curve is not the same on the two supplies; of a sound nothing was said. Belief, not measured: the driver starts later on one supply than on the other | a light meter at 0 to 30 % brightness on both supplies; an ear at 10 to 90 % |
| OF-BL-DIV | Does a new second divider (FF45) of a running PWM act at once or at the end of the period, and is a period lost or cut | answered: at once, the count goes on where it is, nothing is cut or lost. A smaller divider can hold the pin 286 us longer, once (no board changes it now, "Hardware PWM") | the pin read by a probe image over a change of the divider in both directions |

### OF-BL-JITTER (2026-12-12)

Why edges were late. With a plain handler 2 to 9 % of the edges came 10 to 33 us late on the board
and none in the emulator. A DEBUG image kept the interrupted address of every late edge: 240 samples lie in more than 30
functions all over the code, with interrupts enabled, so masked windows are not the cause. The delay grows in steps of
about 3 us, before the first instruction of the handler and inside it: lines of code that are fetched from the flash. The
cache is small (2 ways, 2 Kbyte at full size) against 57 Kbyte of code, so the main loop pushes the
handler out between two edges. A pulse made in one go, from a loop that had run once, was never late.

The final handler on the board, HDMI 2048x1536 at 30 Hz shown, 7 s per row:

| set | late ends of pulses (over 2 us) | largest delay | MCU time (main loop passes per second) |
|---|---|---|---|
| 1200 Hz, 50 % | 0 of 8 600 | 1.0 us | 8 % |
| 1800 Hz, 50 % | 0 of 12 900 | 1.0 us | 11 % |
| 1815 Hz, 1 % and 50 % | 0 of 26 000 | 1.0 us | 11.5 % |
| 1815 Hz, 95 % | 0 of 13 000 | 1.0 us | 18 % |
| 2400 Hz, 1 % and 50 % | 0 of 34 500 | 1.0 us | 15 % |

- The same with a lead of 30 us: no late end either, 12.6 % of the MCU at 1815 Hz. With 18 us: 0.2 % late, up to 4.2 us,
  10.9 %. So the longest way to the pin loop is about 22 us, and 23 us is the lead.
- The emulator shows 9 % at 1815 Hz. The rest is the fetch time of the handler and of the main loop code it pushes out.
- The start of a pulse is not exact: it moves by the delay of the interrupt, about 3 to 25 us. The length of the pulse and
  the frequency do not change by it.

Emulator, same picture, the debug slave read without a pause: pulses 0.2 us shorter to 1.1 us longer
than set at 1200, 1800, 1815 and 2400 Hz and six duties, also with random extra delays of 0 to 12 us at every interrupt;
shortest ON 75.3 us, shortest OFF 41.8 us. With limits of 20 us the pulse is 20.4 to 20.5 us.

What the PWM holds back at 1815 Hz: INT0, INT1 and the tick by at most one run of the handler, 46 us,
80 us for a pulse made in one run. The longest INT1 handler grows from 0.40 to 0.42 ms (0.45 ms with a pulse made in
one run), well below the 1 ms of a tick: no tick was lost in 10 s. On the board a run takes longer by its fetch time.
A new duty can hold them back once by up to about 250 us (two pulses of at most 110 us in one run), still below a tick.

Code that still masks interrupts longer than the lead covers: the debug command that clears the crash record. A pulse that
ends in such a window is longer once. Until 2026-12-19 also bootrec_stable(), 30 s after every boot, about 140 us: one
pulse end 24 us late was seen on the board.
