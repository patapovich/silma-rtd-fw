# AUX channel (eDP transmitter, page 9D)

Native AUX transactions (DPCD reads and writes), and one use of I2C-over-AUX: the read of the panel's EDID (section "The panel's
EDID" below).

## Clock

Round 3 (`aux_cmu_findings.md` R3.GDICLK). The DP Tx AUX block is clocked by the GDI clock, P80_06: all four register
databases list "DP Tx Aux" among its users (`RTD2785TM`, `RTD2795T`, `RTD2797UPM`). sysclk_txoff sets it
to M2PLL / 13 = 26.98 MHz (P80_06 bits 4:0 = 1 1101, `seq/sysclk_txoff.tsv` step 14a), together with the
scaler's internal clock (P0_22 bit 2, step 14), as the factory firmware does right before its AUX and HPD initial at every boot
and resume and as the reference
build runs (P80_06 = 0x1D, P0_22 = 0x6F). Round 2 set only P0_22 and left P80_06 at its reset value
0x0D, the 14.318 MHz crystal.

| item | value with P80_06 = 0x1D | value with the reset 0x0D |
|---|---|---|
| AUX 1 MHz base = GDI clock / P9D_F4 (0x1C = 28; P9D_F1 bit 7 = 0) | 0.964 MHz | 0.511 MHz |
| reply timeout (P9D_A1 = 0x95): 22 x 512 periods | 417 us | 787 us |
| one request without a reply, with the hardware retries (P9D_AF = 10): 11 x (timeout + request) | about 5.5 ms | about 10.3 ms |

The bench supports the crystal case for round 2: a failed bring-up kept VCC on 102-103 ms on the board and 77 ms in
the emulator, which counts the timeout at 28 MHz. The HPD timers (P9C_73..79, counts of an
"XCLK" divided by P9C_70 bits 6:5) are programmed for 26.98 MHz / 16; which clock they count (P0_22's internal
clock or the GDI clock) is not known and matters only for the debounce of HPD pulses. Without the RUN clock M1a uses
no AUX at all (E_CLK). Open fact OF-AUXCLK.

## Registers

| register | field | meaning |
|---|---|---|
| P9D_A0 | bit 0 | AUX channel enable |
| P9D_60 | 0x20 | AUX transmitter setting (byte value as the factory firmware; the RTD2797UPM layout calls bit 5 reserved, so the field meaning on RL6492 is not known) |
| P9D_61 | 0xE3 | bits 7:4 = 0xE: AUX swing (LDO) level; bits 3:0 = 3: receive P-side 50 Ohm trim |
| P9D_62 | 0x09 | bit 5 = 0 single-ended mode off; bits 4:3 = 01 receive threshold 50 mV; bit 0 = 1 receive P-side large termination on |
| P9D_64 | 0xC0 | bits 7:6 = 11: AUX common-mode buffer bias current select; other bits 0 |
| P9D_66 | 0x13 | bit 4 = 1 receive N-side large termination on; bits 3:0 = 3 receive N-side 50 Ohm trim |
| P9D_67 | 0x88 | transmit P-side (7:4) and N-side (3:0) 50 Ohm trim, 8 each (differential mode) |
| P9D_A1 | 0x95 | bit 7 reply timeout on; bits 6:0 = 21: timeout = 22 x 512 periods of the AUX clock = 417 us at 26.98 MHz (787 us with the 14.318 MHz crystal, the round-2 state; section Clock) |
| P9D_AF | bits 3:0 = 0xA (10) | hardware retry limit; bit 5 retrying, bit 4 retry locked (read only) |
| P9D_F6 | bit 1 = 1 | sync-end pattern error handling off (reset 0x30 + bit 1 = 0x32) |
| P9D_A2 | bit 4, bits 3:0 | AUX state machine busy, state (read only) |
| P9D_A3 | bit 0 | start: write 0 then 1 to send; the hardware clears it when the transaction ends |
| | bit 5 | firmware handle mode, 1 for every transaction (reset 1) |
| | bits 7:6 | address-only transaction (I2C-over-AUX only) and ALPM wake (eDP 1.4): always 0 |
| P9D_A4 | bits 7:4, 3:0 | request command (0x8 native write, 0x9 native read) and DPCD address bits 19:16 |
| P9D_A5, P9D_A6 | | DPCD address bits 15:8 and 7:0 |
| P9D_A7 | bits 3:0 | length - 1 (1-16 bytes) |
| P9D_A8 | | write data FIFO: one write per byte, in order |
| P9D_A9 | bits 7:4, 3:0 | reply command (bits 5:4 = native reply: 00 ACK, 01 NACK, 10 DEFER; bits 7:6 = I2C reply) and reply length, read from the reply FIFO: read exactly once per transaction, never peeked |
| P9D_AA | | reply data FIFO: each read takes one byte |
| P9D_AB | bits 1:0; bits 4:2 | write 11 to reset the I2C and native FIFOs; bits 4:2 retry options, written 000 in dptx_init |
| P9D_AE | bits 4:0 | FIFO write pointer: number of reply data bytes received |
| P9D_B0 | | bit 7 hardware retry enable, bit 6 on DEFER, bit 5 on timeout, bit 4 on NACK, bit 3 on receive error. Per transaction: bit 7 = 0 first, then bits 7:3 = 10100 (retry on timeout only); 0x00 after it |
| P9D_B1 | | event flags, write 1 to clear: bit 6 ALPM fail (eDP 1.4; never set without ALPM, not cleared by 0x3F), bit 5 done, bit 4 receive error, bit 3 read short (ACK with too few bytes), bit 2 NACK received, bit 1 retry limit reached, bit 0 reply timeout. 0x3F clears bits 5:0 |
| P9D_B2 | | interrupt enables of the P9D_B1 flags: 0x00 in dptx_init (no AUX interrupt) |
| P9D_AF | bits 5:4 | read only: bit 5 retrying, bit 4 the retry counter reached the limit ("retry locked"); a request that ran into the retry limit shows 0x3A until step 10 writes P9D_B0 = 00 (round 2 held capture): a symptom, not a cause |
| P9D_F1 | bit 7 | 1: the AUX clock select follows the receive counter; 0 (reset, both builds): P9D_F4 sets the transmit clock. Not written |
| P9D_F4 | | transmit clock counter (0x1C = 28 on the chip, not written): AUX 1 MHz base = AUX clock / 28 |
| P9D_F5 | bit 7, bit 6 | bit 7 AUX PHY interrupt enable (always 0); bit 6 (write 1 to clear) set when the AUX PHY saw the AUX signal toggle. Nobody writes it (the factory firmware trace); reference build reads 0x40, round 2 0x00. Cleared with 0x40 right before FE21 = 1 (`seq/panel_on.tsv` step 2d), read after the first transaction (status 0x5C). Whether the chip's own transmit sets it is not known |
| P9D_F7 | bit 7, bits 3:0 | bit 7 single-ended receive mode (always 0); bits 3:0 (write 1 to clear) Manchester, stop pattern, sync-end pattern and not-8x data errors of a received reply. Cleared with 0x0F before FE21 = 1 (step 2e) |
| P9D_63, P9D_65 | bit 7 | P9D_63 bit 7: power-saving-mode bias from POR (0 in both builds); P9D_65 bit 7: AUX reset control, 1 = running (0x80 in both builds). Not written: the AUX block is never held in reset by Silma |

## Initialisation (`seq/dptx_init.tsv`, factory 605 ms)

Round 3: dptx_init runs right after sysclk_txoff (GDI clock set) and before display_freerun, as the factory firmware (R3.ORDER).


AUX off (P9D_A0 bit 0 = 0); P9D_61 bits 7:4 = E, P9D_60 = 20, P9D_61 bits 3:0 = 3, P9D_62 = 09, P9D_66 = 13,
P9D_67 = 88, P9D_64 = C0; P9D_A1 = 95; P9D_AF = 0A; P9D_F6 bit 1 = 1; P9D_A3 bits 7:5 = 001; AUX on (P9D_A0 bit 0 = 1);
P9D_AB bits 4:2 = 000; P9D_B2 = 00. (the last two rule R6.)

## One native transaction

Native write of n bytes (1-16) to DPCD address A (as a step
machine of the panel service:

1. **Idle check.** P9D_A3 bit 0 must read 0 (the previous transaction has ended). Not 0: abort (step 8), then check
   again; still 1: AUX_STUCK.
2. **Set-up.** P9D_B0 bit 7 = 0, then P9D_B0 bits 7:3 = 10100 (retry on reply timeout only); P9D_AB bits 1:0 = 11
   (FIFO reset); P9D_B1 = 0x3F (clear flags); P9D_A3 bits 7:5 = 001 (read-modify-write, mask 0xE0, value 0x20).
3. **Request.** P9D_A4 = 0x80 | A[19:16]; P9D_A5 = A[15:8]; P9D_A6 = A[7:0]; P9D_A7 = n - 1; then n writes of
   P9D_A8, first byte first.
4. **Start.** P9D_A3 bit 0 = 0, then 1. This 0 -> 1 edge is the only start; nothing else writes bit 0 = 1 (rule
   M1A.AUXCTL).
5. **Wait.** First look at P9D_B1 >= 0.4 ms after the start, then on every panel-service pass (at most 1 ms apart),
   until bit 5 (done) or bit 1 (retry limit) is set, at most 12 ms after the start. The window must hold the
   hardware's own retries: P9D_AF = 10 with retry on timeout means up to 11 requests of which each waits for the
   reply timeout, (10 + 1) x (417 us + about 100 us request) = 5.7 ms; 12 ms also covers the crystal
   case of OF-AUXCLK (11 x 0.94 ms = 10.3 ms, round 2's state). The factory firmware's own window (7 x 0.53 ms = 3.7 ms) is shorter than
   its hardware retries; Silma does not copy it.
6. **Done** (bit 5 = 1): read P9D_A9 once.
   - P9D_B1 bit 2 = 1 or P9D_A9 bits 5:4 not 00 (NACK or DEFER): this attempt failed; next attempt from step 2
     (flags, FIFO and, for a write, the data written again).
   - Otherwise (ACK): a write succeeded. A read: P9D_AE bits 4:0 = bytes received; take that many bytes from
     P9D_AA; fewer than n: the next attempt asks for the rest (address + bytes received, length n - received; partial-read
     rule).
7. **Retry limit** (bit 1 = 1, bit 5 = 0): the transaction failed (AUX_REPLY_TIMEOUT), no further attempt.
8. **Window over** with neither bit: abort. P9D_A0 bit 0 = 0, wait >= 10 us, P9D_A0 bit 0 = 1 (the AUX off/on of
   the initialisation, dptx_init steps 2 and 13), P9D_B1 = 0x3F, FIFO reset; record P9D_A3 and P9D_A2 (status M1a 0x4B,
   abort counter 0x4C). P9D_A3 bit 0 reads 0: AUX_REPLY_TIMEOUT; still 1: AUX_STUCK. Whether the off/on stops a running
   transaction is a belief (open fact OF-AUXABORT); the emulator injects a stuck engine (E1a.4).
9. **Attempts.** At most 7 attempts (starts) per transaction, counted over steps 6 and 8; then the
   transaction fails with the last error code. The factory firmware gives up after 11 starts that end in a NACK, goes on
   through 20 DEFERs, and does not count a read answered in part.
10. **End** (success or failure): P9D_B0 = 0x00, P9D_B1 = 0x3F, FIFO reset.
11. **Cancel** (power-off only, `seq/panel_off.tsv` step 7 note): a power-off that finds a transaction still
    running (none can today: the step machine and the side jobs end theirs before an off starts) drives it with steps
    5-10 for at most 100 ms (one transaction takes at most about 6 x 1 ms + 7 x 13 ms of windows), then
    cancels it: the abort of step 8 and the end of step 10 (pages 9C/9D only while TX_UP), the transaction dropped
    with AUX_STUCK (not counted toward two AUX_STUCK in a row). The eDP clock is gated only after that (
    hardware review 2026-12-06, no unbounded wait with VCC on).

Native read of n bytes: as the write, with request 0x90 | A[19:16] and no data writes. P9D_A3 is set as in step 2
(bits 7:5 = 001); bit 0 is only touched by step 4. The 0x21 that the factory firmware trace shows for P9D_A3 in its read path
is the emulator keeping the start bit of the previous transaction: written literally it would
start a transaction before A4-A7 are set and send the previous request again.

## The panel's EDID

Read once per panel power-on (`panel_id.md`) through the same engine and the same steps; what differs:

| request | command (upper half of 0x9DA4) | |
|---|---|---|
| write of the one byte 00, the address to read from | 0x40 | I2C write, more to come |
| read | 0x50 | I2C read, more to come |
| the last read | 0x10 | I2C read, the end of the I2C transfer |

The address registers hold the I2C address 0x50 and stay the same when a partial read asks for the rest. The I2C reply is in bits 7:6
of P9D_A9 (01 NACK, 10 DEFER) next to the native one in bits 5:4: a reply is good only with both 0. Both boards' panels
answer them.

The emulator's AUX model takes the start edge (0 -> 1) as the trigger and sets done at once (the factory firmware trace emulator
model): the real chip's done comes after the reply, typically within 0.3-0.6 ms at 1 Mb/s.

DEBUG builds time two reads of every link configuration for OF-AUXCLK: after the start of the 1-byte 0x600 read-back
and of the 16-byte caps read, the service busy-polls P9D_B1 bit 5 every 5 us for at most 1 ms and stores the count
(status M1a 0x49, 0x4A, units of 5 us; 0xFF = not done within 1 ms, then the normal step 5 goes on). This is the
only AUX busy wait (under 1 ms, design:hal).

Two AUX_STUCK results in a row: the panel service treats the bring-up as failed (fault power-off, `seq/fault_paths`
A).

## HPD and panel readiness (round 3)

- HPD is no readiness signal on this board: the HPD input (pin 85, FE28) reads high with panel VCC off,
  so the HPD poll of `seq/panel_on.tsv` step 25 passes at its first read (about
  22 ms after FE21 = 1, its own schedule). It stays as information (status 0x0C, 0x58). Open fact OF-HPDLEVEL.
- The factory firmware and reference build poll no HPD before their first request, which they send 20 ms after VCC on (
  to). Silma sends its first request at about 22 ms.
- Panel readiness is covered by a retry window instead (R3.AUXWIN, `seq/link_training.tsv` step 2): the
  first 0x600 write of a bring-up is repeated every 5 ms until it gets any reply or 250 ms have passed since
  FE21 = 1 (T2 <= 200 ms, plus 50 ms).
- The HPD event flags P9C_71 (write 1 to clear) and the last low time P9C_7A/7B are status: no factory AUX code reads
  them, and the factory firmware clears them only in its HPD initial. Silma clears P9C_71, P9D_F5
  and P9D_F7 right before every FE21 = 1 (steps 2d-2f, at least 60 ms after a transmitter clock restart, step 2b) and records them after the first transaction of the bring-up
  (status 0x59-0x5C), so each record belongs to one bring-up.

## Timing budget

| item | value |
|---|---|
| one attempt with a reply (ACK, NACK, DEFER) | 0.3-1 ms |
| one attempt without a reply | <= 5.7 ms until the retry-limit flag; 12 ms software window |
| one transaction | <= 7 attempts: about 6 x 1 ms + 12 ms in the worst case |

## Error codes (M1a status block 0x3D/0x3E keep the last P9D_B1 and P9D_A9 of a failed transaction)

| code | meaning |
|---|---|
| AUX_OK | reply ACK, all bytes |
| AUX_NACK | the sink NACKed 7 times |
| AUX_DEFER | the sink DEFERred 7 times |
| AUX_REPLY_TIMEOUT | no reply: the hardware retry limit (P9D_B1 bit 1), or the 12 ms window ended and the abort left the engine idle |
| AUX_SHORT | a read returned fewer bytes than asked after 7 attempts |
| AUX_STUCK | the engine still shows a running transaction after the abort |

I2C-over-AUX: the address byte 00 of the EDID read, never data. Which DPCD addresses M1a writes: 0x600, 0x100, 0x101, 0x102-0x106, 0x107, 0x10A only (`safety.md`, rule M1A.DPCDW).
