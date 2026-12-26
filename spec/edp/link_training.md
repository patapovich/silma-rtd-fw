# Link configuration and training

## Rate and lanes: the real caps against what is trained

| item | value |
|---|---|
| panel caps | max link rate 0x001 = 0x06 (1.62 Gb/s); 0x002 = 0x84: 4 lanes, enhanced framing capable; 0x003 = 0x41: 0.5 % downspread, no-AUX-handshake training; 0x00D = 0x03: framing change and alternate scrambler reset capable |
| datasheet | the panel's receiver is specified at both 1.62 and 2.7 Gb/s per lane |
| factory firmware | writes 0x100 = 0x0A (2.7 Gb/s): the rate is a code constant, not taken from 0x001; the link clock is programmed for 2.7 GHz |
| reference build on this panel | DPCD 0x100 = 0x0A, 0x101 = 0x04, 0x200-0x207 = 01 00 77 77 01 01 00 00 (4 lanes trained, aligned, in sync), picture shown; Mvid/Nvid give 102.34 MHz stream clock only with a 270 MHz link symbol clock (2.7 Gb/s) |
| reference build, other link bytes | 0x102-0x10F were never read on the reference build, but its link bytes follow from data in hand (OF-B13-LINKCFG, settled at the desk): its transmitter runs with the alternate scrambler seed (P38_88 = 0x03, bit 4 = 0); the factory firmware sets that seed at the end of a passed training only together with the write 0x10A = (framing change << 1) \| 0x80 = 0x80; before training it writes 0x10A = 0x02 (framing-change sink). The reference build's link bytes therefore equal the factory firmware's: 0x101 = 04, 0x107 = 80, 0x10A = 02 then 03 |  |
| bandwidth | 2048 x 1536 x 60 Hz at 205.344 MHz, 24 bit: 4.93 Gb/s of payload; 4 lanes carry 8.64 Gb/s at 2.7 Gb/s (57 %) or 5.18 Gb/s at 1.62 Gb/s (95 %) |
| link ceiling above 60 Hz (BL-128) | 4 lanes x 2.7 Gb/s with 8b/10b = 8.64 Gb/s = a 360 MHz display clock at 24 bit; at full height (DV 1545) and the shortest panel line (DH 2160, 3 337 200 clocks a frame) that is 107.8 Hz. At the 0x001 rate (1.62 Gb/s) it would be 216 MHz = 64.7 Hz. No faster rate exists for this sink: DPCD revision 1.1 has no 5.4 Gb/s code, 0x00E bit 7 = 0 (no extended receiver caps at 0x2200) and 0x010-0x01F = 00 (no eDP link rate table). The eDP link is therefore not the limit below 107.8 Hz; the bench limit is the panel line rate (`verified_lr_cap` 101.2 kHz = 65.5 Hz at DV 1545, `spec/panel/lp097qx1_policy.tsv`), open fact OF-HIREFRESH. On the board the link and the panel's receive port stayed in sync up to 250.7 MHz = 75 Hz, the glass not looked at |

**Choice for M1a: 2.7 Gb/s (0x0A) on 4 lanes** (profile key `PANEL.link_rate`). Reason: it is what the
factory firmware and the reference build train on this very panel, with a stable picture for hours (
), and its link clock values are known. 1.62 Gb/s follows the caps byte but
no firmware has ever run this panel at it, its CMU values are only derived (`edp_phy.md`), and it leaves 5 %
bandwidth margin. 1.62 Gb/s is the documented fallback for a later test build (open fact OF-LINKRATE), not part of
M1a's retry path.

**Link configuration bytes** (the factory firmware's values with the real caps; the reference build writes the
same bytes, row above): 0x101 = 0x04, 0x107 = 0x80, 0x10A = 0x02 before training and 0x03 after it. The 0x107 bit 7
(MSA timing ignore) comes from the bench board's own patch of the factory firmware (README, "What the factory firmware trace is") and from
the reference build's configuration; both ran this panel with pictures. A DEBUG build can drop it (0x107 = 0x00) if a
problem appears.

## DPCD writes (with the real caps)

| DPCD | value | when |
|---|---|---|
| 0x600 | 0x01 (D0) | first AUX transaction after HPD; read back must give 0x01 |
| 0x000-0x00F | read, 16 bytes | after 0x600; kept in the status block |
| 0x100 | 0x0A | first step of the training set-up |
| 0x101 | 0x04 (lane count 4, enhanced framing bit 7 = 0) | framing-change-capable sink (0x00D bit 1 = 1) |
| 0x10A | 0x02 (framing change enable) | right after 0x101, same condition |
| 0x007 | read 1 byte (0xC0: bit 6 MSA timing parameters may be ignored) | after the main link set-up |
| 0x107 | read 1 byte, then write (read & ~0x10) \| 0x80: no downspread, MSA timing ignore on |  |
| 0x102-0x106 | 0x21 L0 L1 L2 L3 | start of TPS1 (pattern 1, scrambling disabled) |
| 0x102-0x106 | 0x22 L0 L1 L2 L3 | start of TPS2 |
| 0x103-0x106 | L0 L1 L2 L3 | after an adjust request, without changing the pattern |
| 0x102 | 0x00 | end of training, pass or fail, before the scrambler is turned on |
| 0x10A | 0x03 (framing change + alternate scrambler reset) | after a pass, sink alternate-SR capable (0x00D bit 0 = 1); then read back, must be 0x03 |

L0-L3 are the DPCD lane-set bytes (bits 1:0 voltage swing level, bit 2 max swing reached, bits 4:3 pre-emphasis
level, bit 5 max pre-emphasis reached). They start at 0x00 and follow the sink's adjust requests.
The transmitter itself stays at the fixed level (swing index 2, pre-emphasis 0; `edp_phy.md`) (
the factory manual mode).

Fallback branch for a sink without framing change (0x00D bit 1 = 0), kept for later panels: 0x101 = lanes | (0x002
bit 7) << 7 and no 0x10A writes; transmitter enhanced framing = 0x002 bit 7 (wrote 0x84 for the factory firmware trace's
invented caps).

## Transmitter registers during training

| step | register writes |
|---|---|
| enhanced framing (framing-change branch) | P38_89 bit 3 = 0 (digital PHY enhancement off), P9C_A0 bit 2 = 1 |
| lane wiring | P38_80 bits 3:0 = 1111, P38_83 = 0x32, P38_84 = 0x10, P9C_13 = 0x1B |
| fixed level | P55_51, P55_50, P55_53, P55_52 bits 4:0 = 0x04 (lanes 3, 2, 1, 0), P55_0C = drive after each |
| BIST mode for patterns | P38_88 bits 3:2 = 01 |
| scrambling off | P38_89 bit 1 = 1, bit 3 = 0 |
| MAC 4 lanes | P9C_A0 bits 1:0 = 11 (with bit 2: 0x07) |
| digital PHY 4 lanes | P9C_00 bits 7:4 = 1111 |
| small FIFO reset | P9C_10 bit 7 = 0 then 1 |
| transmitter SSC off | P38_D5 bit 5 = 0 |
| TPS1 | P38_85 bits 7:6 = 11 (repeat, training pattern), P38_88 bit 5 = 1 (TP1) |
| TPS2 | P38_85 bits 7:6 = 11, P38_89 bit 1 = 1, P38_88 bit 5 = 0 (TP2) |
| end (pass) | after 0x102 = 00 and the 0x10A write and read-back: seed P38_88 bit 4 = 0 (0xFFFE, alternate scrambler reset) when 0x00D bit 0 = 1, else 1 (0xFFFF); scrambling on P38_89 bit 1 = 0; BS replaced by SR P9C_0D bit 4 = 1; idle pattern P9C_01 bits 7:4 = 0000, bits 1:0 = 10; BIST off P38_88 bits 3:2 = 00; P38_85 bit 7 = 0. The factory firmware writes the seed before the 0x10A write; Silma after its read-back (scrambling is still disabled in between, so the sink sees the same; a failed write leaves the seed at 0xFFFF) |
| end (fail) | 0x102 = 00 (one try, result recorded), idle pattern, BIST off, P38_85 bit 7 = 0 (no scrambler change). Not after a failed link configuration (0x600, caps): then no end step at all |

## Sequence and loop rules

One attempt (`seq/link_training.tsv`). Every AUX transaction of the attempt is checked: a failure (any
error code of `aux.md`) ends the attempt at once (the factory firmware ignores the results of its training transfers;
a lost write, for example of 0x10A, would otherwise train the transmitter and the sink into different states).

1. **Link configuration** (state LINK_CONFIG): 0x600 = 01, wait >= 10 ms, read 0x600 (must be 01), read caps
   0x000-0x00F. Caps check: 0x002 bits 4:0 >= 4, 0x001 != 0 (the factory firmware does not check them). A failure here
   (E_AUX_D0 / E_AUX_CAPS) skips training and its end steps and goes straight to the 5 ms wait (step 7), as the factory firmware
   does when its link configuration fails.
2. Wait until >= 50 ms after HPD high (`PANEL.t_lt_after_hpd`): before the first attempt of a bring-up and before a
   retrain whose link loss came with HPD low.
3. 0x100, 0x101, 0x10A; transmitter set-up (table above); 0x007, 0x107. An AUX failure from here on: E_AUX_LT, fail
   path (step 6, fail).
4. **Clock recovery (TPS1).** Start TPS1 (0x102 = 21 with L0-L3 = 00, also on every new attempt). Loop: wait
   >= 400 us (the caps ask 100 us, 0x00E = 0; the factory firmware waits 400 us), read 0x202-0x207. CR done when lanes 0-3
   have bit 0 (0x202 bits 0 and 4, 0x203 bits 0 and 4). Not done: take the requested swing and pre-emphasis per
   lane (0x206 bits 1:0 / 3:2 for lane 0, bits 5:4 / 7:6 for lane 1, 0x207 likewise for lanes 2/3); if swing +
   pre-emphasis > 3, lower the swing to 3 - pre-emphasis; set the max-reached bits at level 3. A lane whose
   requested swing equals its current swing for the 5th time in a row, or which already sits at swing 3 and asks
   for it again, fails CR (E_LT_CR). The 10th lane-status read of TPS1 without CR also fails CR (the
   DP 1.4 limit of 10 clock-recovery loops; the factory firmware rule alone never ends a sink that alternates its
   requests, for example swing 1, 2, 1, 2). Otherwise write 0x103-0x106 and repeat. (

5. **Channel equalisation (TPS2).** Start TPS2 (0x102 = 22 with the current L0-L3). Loop: wait >= 400 us, read
   0x202-0x207. CR lost on any lane: fail (E_LT_CR). EQ done when 0x202 = 0x77, 0x203 = 0x77 (CR, EQ, symbol lock
   on lanes 0-3) and 0x204 bit 0 = 1 (interlane align). Not done: the 6th lane-status read of TPS2 without EQ fails
   (E_LT_EQ: the factory firmware's count, reads with its counter at 0 to 5 and five adjust writes; 1.2 says five
   loops, the extra read costs 0.4 ms); else apply the requests (pre-emphasis limited to 3 - swing), write
   0x103-0x106 and repeat.
6. **End.** Pass: 0x102 = 00; 0x10A = 03 and its read-back (must be 03) when the sink is ASSR capable; then the
   transmitter end steps (pass). Fail: 0x102 = 00 once (its result recorded, not retried), then the transmitter end
   steps (fail).
7. Wait >= 5 ms (5 ms delay after every attempt).

Attempts: at most 5 per bring-up). The factory firmware does not use the panel's
no-AUX-handshake (fast) training, nor does Silma. After 5 failed attempts the bring-up fails
(`safety.md`, back-off): no forced output without training (the factory firmware has a "force output" fallback; the board's
reference build enables it, the factory firmware value is not known; Silma does not use it in M1a, a picture without
training is not something the bench can trust).

Expected on this panel: one attempt, CR after the first TPS1 read, EQ after the first TPS2 read (the factory firmware trace and the
reference build), 0x202-0x207 = 77 77 01 01 00 00 after training (0x205 = 01 receive port 0
synchronised is read by the bench, not used by the loop).

## Link monitor (`seq/link_monitor.tsv`)

While VIDEO or LIT, every 1000 ms: read P9C_70 bit 2 (HPD) and DPCD 0x200-0x207 (8 bytes, one AUX read);
keep them in the status block. Link lost = HPD low, or 0x202/0x203 != 0x77, or 0x204 bit 0 = 0, or an AUX failure,
seen on two reads in a row. Then: backlight off (FE23 = 1), idle pattern, train again (0x600 = 01 first; when HPD was
low, first the HPD poll of up to 200 ms and the 50 ms T3 wait), video on, backlight after >= 200 ms and the backlight
checks. At most 3 retrains in any 60 s window; a 4th link loss within 60 s of the first of them, or 5 failed attempts
of one retrain, is handled as a failed bring-up (`safety.md`). The DPCD symbol error counters 0x210-0x217 are read by
the bench, not by the monitor (a read resets them, so only one reader may own them; the
bench test B1a.3 does).
