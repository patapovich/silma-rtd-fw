# Parking the debug slave (OF-PARK)

Recovery rule R4 takes the debug slave 0x35 off the HDMI DDC in the crash path, before a deliberate reset and in
`C5 05`. On the bench, the M0 park (FF28 = 0x00, FF22 = 0x00) left 0x35 acknowledging. This
file collects the facts about what decides whether the IIC slave answers on DDC1, and gives the park and connect
sequences that follow from them. The bench test at the end settles it.

## Facts

| id | fact |
|---|---|
| P1 | FF22 bits 2:0 select the channel of the IIC slave: 0 ADC (VGA) DDC, 1 DDC0, 2 DDC1, 3 DDC2, 4 DDC3; 5-7 are reserved in the RL6492 family database. A chip with a 4-bit field names 7 "select none" |
| P2 | The factory firmware's channel code 7 means "no DDC". The factory firmware turns the second IIC slave off by giving it address 0x1E (FE87 = 0x3D) and channel 7 (FE86 bits 2:0 = 111); the factory firmware does the same at 10 ms. Neither the factory firmware nor the factory firmware ever writes 7 to FF22 |
| P3 | Each DDC channel has its own DDC/CI enable, bit 4 of its control-2 register (FF1D ADC, FF20 DDC0, FF2E DDC1, FE66 DDC2), reset 1, separate from the ISP enable in bit 3 |
| P4 | The factory firmware sets bit 4 on the channels that FF22 does not select to let DDC/CI commands in on them ("auto switch" of inactive channels), and clears it on those channels to keep DDC/CI off them; its DDC/CI interrupt path clears it once a command has arrived and automatic switching is not selected |
| P5 | The factory firmware sets FF2A bit 4 (automatic channel switch) and bit 4 of FF1D, FF20 and FE66 at 647 ms; FF2E is not written then, because DDC1 is the FF22 channel |
| P6 | FF2A bit 4 = 0 is manual channel mode, 1 = automatic switch to the one active channel. M0 and the reference build both run manual mode (M0 writes FF2A = 0x80 / 0xC0; the reference build reads FF2A = A0) |
| P7 | FF23 bits 7:1 are the address the slave decodes; the database reset value is 0x37 (byte 0x6E, the DDC/CI address). The factory firmware switches FF23 between 0x6A (debug, 0x35) and 0x6E (DDC/CI, 0x37) at run time: interrupts off (FF28), address, flags and buffer cleared, interrupts on, channel |
| P8 | Under the factory firmware (FF23 = 0x6E) DDC/CI answered at 0x37, and the 0x35 debug protocol needed a firmware patch that keeps FF23 = 0x6A: the address in FF23 decides which address the slave serves |
| P9 | FF28 holds only interrupt enables. With FF28 = 0x00 the hardware still acknowledges and buffers; the MCU is just not told |
| P10 | With FF22 = 0x00, FF28 = 0x12 and FF2E = 0x18 (bit 4 = 1), 0x35 still acknowledges on the HDMI DDC: a peek returns 0xBB and a burst reply starts BB BB BB (buffer bytes), and no command is served |
| P11 | FF29 bit 7 (force SCL low on a full or empty buffer) is 0 at reset and in M0 (FF29 = 0x00): without the handler the slave cannot hold SCL; the only other SCL hold is FF2E bit 0, which every park path releases first |

## What follows

- **No FF22 value alone parks the slave.** P10 shows the slave decoding 0x35 on DDC1 with FF22 pointing at another
  channel. P3-P5 explain it: bit 4 of the DDC1 control register (reset 1, and 1 in M0) lets the slave in on DDC1
  whatever FF22 selects; FF22 only chooses the channel whose events reach the status flags and interrupts (no
  command was served in P10). from P3, P4, P10; the park below works.
- **Taking the slave off DDC1 itself** would need FF2E bit 4 = 0 (FF2E = 0x08: ISP bit 3 kept, SCL hold bit 0
  clear). FF2E is a recovery register (never_write R1.ISP.DDC1: whole value 0x18; design:recovery R1), so this is the
  fallback only, after a bench test and a design decision.
- **Moving the address** keeps every recovery register at its value and is the factory firmware's own way to turn off the
  identical second slave (P2: an unused address plus channel 7). 0x35 then gets no acknowledge (P7, P8).
- FF28 = 0x00 is still needed: a parked slave must not raise interrupts (P9).

## Park and connect sequences (confirmed on the bench)

Park address: FF23 = 0xFE, 7-bit address 0x7F. Reasons: in the reserved block 0x7C-0x7F, so no DDC protocol and no
device uses it (EDID 0x50, segment 0x30, DDC/CI 0x37, HDCP 0x3A, ISP 0x4A, SCDC 0x54); not 0x1E (the second slave's
address, P2); outside the range a host scans by default (0x08-0x77); never_write R1.IIC.ADDR allows it (not 0x94, not
0xA0).

Park (crash path, deliberate reset, `C5 05`; phase 05 starts with the same three writes in the same order, FF28,
FF23, FF22, before it configures the slave):

| step | write | why |
|---|---|---|
| 1 | FF2E = 0x18 | release SCL first (unchanged; the crash path does it as its first XDATA write) |
| 2 | FF28 = 0x00 | no slave interrupts (P9) |
| 3 | FF23 = 0xFE | 0x35 is no longer decoded: the host gets a NACK (P7, P8) |
| 4 | FF22 = 0x00 | events of DDC1 no longer reach the flags (P10); reset value |
| 5 | wait >= 1 ms | a byte in flight ends (unchanged) |

Connect (phase 05 end, end of the `C5 05` pause): the slave registers set up with the address still parked, then

| step | write | why |
|---|---|---|
| 1 | FF27 = 0x00, FF2A = 0xC0 | clear flags and the buffer (bytes a host may have sent while parked); phase 05 already does this in its steps 8-11 |
| 2 | FF28 = 0x12 | STOP_I, SUB_I |
| 3 | IE = 0xA4 | EA, Timer2, INT1 (phase 05 only; `C5 05` runs with EA = 1) |
| 4 | FF22 = 0x02 | DDC1 events reach the slave flags |
| 5 | FF23 = 0x6A | 0x35 answers from here: the last step (R4: the address is enabled only after its handler and EA are live) |

Between reset and phase 05 step 2 the slave decodes its reset address 0x37 on DDC1 (P3, P7) with no handler. A
host's DDC/CI traffic there gets acknowledges and buffer bytes, never an SCL hold (P11).; the reset value of
FF23 on RL6492 is part of the power-on read list of OF-PINSHARE-RESET.

## Bench test (DEBUG image with the sequences above)

Rules: no ISP access in this test; one tool on the bus; a probe is a 1-byte read (`silma35.py probe`): ACK = True,
NACK = I/O error other than errno 110. Errno 110 twice: stop, needs_power_cycle.

1. Baseline: 0x35 serves a peek of FF23 (6A) and FF22 (02); 0x4A ACK; 0x50 ACK and the 256 EDID bytes equal
   `edid_m0.hex`; probe 0x37 (expect NACK: FF23 = 0x6A); probe 0x1E (second slave on channel 7; record the result:
   an ACK means FE86 = 0x07 does not park it either).
2. `C5 05 0A` (park for 1.0 s). At +0.2, +0.5 and +0.8 s: probe 0x35 (must be NACK), probe 0x4A (must be ACK),
   probe 0x50 (must be ACK). Once, at +0.6 s: probe 0x7F (expect ACK: the decoder moved; NACK is recorded, not a fail).
3. From +1.3 s: 0x35 serves a peek again: FF23 = 6A, FF22 = 02, FF28 = 12; the served counter rose, the refused
   counter did not.
4. Repeat steps 2-3 three times.

Pass: every in-park 0x35 probe NACKs, every 0x4A and 0x50 probe ACKs, and 0x35 serves after each pause. The result
becomes and the confidence of the sequences becomes fact.

If 0x35 still ACKs with FF23 = 0xFE: record it and test the fallback in a separate DEBUG build whose `C5 05` writes
FF2E = 0x08 during the pause and 0x18 at its end (same probes; add one ISP read of FF2E as the very last step, then
stop: an ISP halt restarts the firmware). The fallback changes recovery rule R1 (FF2E whole value) and needs a design
decision before any release build uses it.

## Bench result (2026-12-06)

Pass, built DEBUG image 0x70D5EEBE. Baseline: 0x4A and 0x50 ACK, 0x37, 0x1E and 0x7F NACK. In all three rounds of
`C5 05 0A`: 0x35 NACK at +0.2, +0.5 and +0.8 s, 0x4A and 0x50 ACK, 0x7F ACK at +0.6 s; 0x35 answers again about
1.0 s after the command; from +1.3 s FF23 6A, FF22 02, FF28 12; served counter up, refused counter unchanged. The
park and connect sequences above are facts now; the FF2E = 0x08 fallback is not needed and rule R1 stays as it is.
