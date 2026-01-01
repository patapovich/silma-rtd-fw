# Watchdog (RL6492 MCU peripheral)

The DW8051 core has no watchdog of its own that this chip uses. The watchdog is an MCU peripheral in XDATA
(FFAA-FFB0, FFEA, FFEB), with its interrupt routed by FFC4 to an 8051 interrupt input.

## Facts

| fact |
|---|
| Three enables are ORed: FFEA bit 7, FFE9 bit 7, FF3A bit 6. Each resets to 1. |
| The factory firmware flows never clear FFE9 bit 7 (read-modify-write only): FFE9 reads 0x82 with the reference build running. FFEA bit 7 = 0 alone does not stop the watchdog. |
| Counter 2 (11 bits) divides the crystal by 2048: one counter-3 step = 143.0 us at 14.318 MHz. |
| Counter 3 (12 bits) wraps every 4096 steps = 585.9 ms. Counter 1 (3 bits) counts counter-3 wraps. |
| FFEA[2:0] = N - 1. The chip resets when counter 1 reaches N. |
| FFEA bit 6 is a strobe: it clears all counters and latches them into FFAA-FFAD. This is the only clear ("kick"). |
| FFEB bit 3 is a strobe that latches the counters into FFAA-FFAD without clearing them. |
| Threshold: FFB0[7:4] (bits 11:8) and FFAE (bits 7:0), compared with counter 3; FFB0[3:0] and FFAF mask threshold bits. |
| With FFEB bit 4 (timer mode) and bit 2 (interrupt enable), counter 3 >= threshold sets FFEB bit 7 (write 1 to clear) and raises the watchdog interrupt. |
| FFC4[5:3] routes the watchdog interrupt: 2 = INT2 (vector 0x43, enable EIE bit 0, request flag EXIF bit 4, set on the input edge, cleared by software). |
| The factory firmware configuration at 10 ms: FFC4 = 0x11, FFB0 = 0xF0, FFAE = 0xFF, FFEB = 0x18, FFEA = 0xC7, FFEB = 0x98, FFEB = 0x1C; EIE = 0x01. |
| The factory firmware Timer2 handler writes FFEB = 0x1C every tick (a latch, not a clear) and restores FFF4. |
| The factory firmware uses the threshold as an event timer: its INT2 handler moves the threshold, clears the counters and the flag at every match, and sets EXIF bit 4 again by software when the flag is still set. Its tick clears the counters only when counter 1 > 4. |
| the factory firmware trace shows no FFEA write: the trace's register model reads counter 1 as 0 and never raises the watchdog interrupt, so neither factory clear path runs in the trace. |
| FFEA reads 0x87 with the reference build running (enabled, N = 8). |

Consequence for the factory firmware design: as long as the Timer2 and INT2 handlers run, the counters are cleared, also when
the main loop is stuck. Only dead interrupts let counter 1 reach 8 (4.69 s).

Correction to the design draft (section 3.8): the 1 ms FFEB write of the factory firmware is not the kick. It only latches the
counters. A Silma kick is a whole-byte write FFEA = 0xC7 (enable, clear strobe, N = 8).

## Silma M0 use

| item | value |
|---|---|
| crt0 | FFEA = 0x47 (clear, N = 8) as the second write after reset |
| configuration | as the factory firmware, `seq/watchdog.tsv` |
| kick | Timer2 handler writes FFEA = 0xC7 every tick while the main-loop check-in is younger than 500 ms |
| check-in | the kernel loop records the tick when every service in the liveness mask has run since the last check-in |
| warning | INT2 at threshold 0xFFF: 585.7 ms after the last kick, so at most 500 + 586 = 1086 ms after the main loop stopped; measured: INT2 at a check-in age of 1084 ms, chip reset about 5 ms later |
| INT2 handler | first releases SCL of the HDMI DDC (FF2E = 0x18: it may have interrupted a debug-slave reply), clears EXIF bit 4 and FFEB bit 7 (FFEB = 0x90), writes the crash record, turns the debug slave off, soft reset (FFEE = 0x46) |
| halt evidence | INT2 with the check-in age below 500 ms **and** the Timer2 interrupt enabled at the INT2 entry (IE bit 5 = ET2, saved in crash record byte 0x11) means the Timer2 handler was still kicking: the threshold was reached without ticks, so the MCU stood still for 586 ms or more (an ISP halt, if the watchdog counts during one: OF-WDT-HALT). The boot record marks it; that boot is cause 4 and does not count towards safe mode. With ET2 = 0 at the INT2 entry the code hung inside a section that masks Timer2: the tick, the age and the kicks all stopped at once, so INT2 comes 586 ms after the hang with the age still small. That is a crash (cause 1) and counts. The rule needs the main loop never to mask Timer2 (next row): otherwise an MCU halt that stops the core inside such a section also shows ET2 = 0 and counts as a crash. The only Timer2-masked section is the INT1 burst reply (`debug_slave.md`), which runs only while a 0x35 command is served, never during an ISP session (bench rule) |
| main loop and Timer2 | the main loop (all code reachable from the reset vector) never clears ET2 once Timer2 runs; gate `maskwin` (NEVER-CLEAR) checks it on the generated code. Sections that mask all interrupts (EA = 0) are allowed: INT2 waits for their end and then finds ET2 = 1 |
| tick reads | the main loop reads the 32-bit tick (big-endian, + 1 with carry per Timer2 tick) without masking Timer2: byte 2 (the carry byte) before and after the low byte. Unchanged: the low byte belongs to it (and bytes 0 and 1, read after the first byte-2 read). Changed: the low byte wrapped between the reads, and the value is (new bytes 0..2):00, the value the tick held at the carry; bytes 0 and 1 are then read again. Valid because a carry out of the low byte comes once per 256 ms and one read takes far less (an INT1 reply included), so a read sees at most one carry; every result is a value the tick held during the read. In assembly (`kernel/tick.s`): SDCC 4.6.5 #17339 moved the first byte-2 read of the C version behind the low-byte read |
| backstop | if no interrupt runs: chip reset at counter 1 = 8, 4687 ms after the last kick; measured 4693 ms with EA = 0 (`C5 02`), in timer mode |
| priority | INT2 high (EIP = 0x01): it preempts a stuck INT1 handler; a stuck Timer2 handler (also high) falls to the backstop |
| debug hold (`80 01`) | the hold loop is part of the main loop and checks in, so a hold never trips the watchdog |
| other FFEA writes | none in M0 |

If the bench shows that the soft reset does not work from MCU context (OF-SOFRST), the INT2 handler stops kicking
and spins with interrupts off; the hardware reset follows at counter 1 = 8.

## Later milestones

- SPI flash erase and program halt the MCU (M3). The watchdog keeps counting unless FFEA bit 5 is set; the erase
  time of the ZB25VQ80 decides whether the settings writer kicks around each command (datasheet needed).
- Power saving runs the MCU from the internal oscillator (M2). The factory firmware gives the watchdog timing for the 14.318 MHz
  reference and recomputes its event times when the reference clock is switched; whether the watchdog reference
  follows the switch to the internal oscillator is to be measured in M2.
