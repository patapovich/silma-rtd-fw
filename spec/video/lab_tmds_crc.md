# TMDS CRC-48 on LAB builds (C5 3D, export block DB40-DB4F)

An input-side picture check that does not depend on the capture window: the receiver MAC computes a 48-bit CRC over
the decoded TMDS stream (register database: P02_A2-A5). The factory firmware never arms it (
P02_A2 / P02_A3 = 00, P02_A4 bits 2:0 = 0 on reference build). No source names the polynomial or the coverage; the bench
(section "Bench result") found that at t = 0 the value equals the page-36 I / M CRC of the same
frame (active video only), so t = 0 is an absolute check; t = 1-3 add nothing (section "The four selections").

LAB builds only (SILMA_LAB=1): release and plain DEBUG builds link none of it, and no peek or poke row reaches page 02
in any build. The firmware owns every access: it arms, waits, reads the six-read output port and copies the result
into its own export block, so the debug slave never reads the port (a read with a side effect) and needs no new gate
(bl-136 stage 1: one LAB command instead of page-02 peek / poke rows and a receiver-clock gate).

## Command `C5 3D t` (LAB, receiver service)

| item | definition |
|---|---|
| code | `LAB_TMDS_CRC` = 0x3D, two bytes after C5 (code, t); build LAB; service hdmi (k_lab_req, like C5 30-3C) |
| argument | t = crcts, 0-3 (P02_A4 bits 2:1; the register database gives no meaning, the bench compares the four values) |
| INT1 check | two bytes, t <= 3, no LAB request pending (k_lab_req = 0); else refused (refused counter + 1, nothing posted) |
| main check | the receiver is in RXS_LOCKED (TMDS clock and MAC clock running); else export state 5, nothing written |
| run | `seq/rx_tmds_crc.tsv` verb rx_tmds_crc_start (state 2), then one rx_tmds_crc_read per pass of the locked look: done -> six port reads, unstable flag, rx_tmds_crc_stop, state 3; no done within 150 ms (three frames down to a 20 Hz input; a fixed bound, the LAB main area has no room for frame-time math) -> rx_tmds_crc_stop, state 4 |
| loss | a receiver loss, an out-of-range input or a re-search while state 2: rx_tmds_crc_stop, state 6 |
| a new C5 3D | while state 2: refused in main (refused + 1, the running one goes on) |
| sweep | allowed while a C5 33 sweep is armed (the CRC writes no page-1D register); the bench does not mix them |

## Export block (XDATA DB40-DB4F, LAB builds only, cleared at boot)

From the free RAM above the HR2 block. The receiver service writes it, the firmware takes no decision from it, and
LAB builds refuse pokes there (`spec/chip/rl6492/debug/edp/debug_poke_allow_lab.tsv` PO.NO.TCRC). Read with one `BB` burst of 13 bytes
at DB40 and one of 3 at DB4D. The layout is `spec/video/lab_tcrc.tsv` (generated header svc/lab_tcrc.h); the code is
svc/svc_hdmi_tcrc_lab.c (main area) and ip/hdmi_rx/tmds_crc_lab.c (HICODE), both linked in LAB images only.

| offset | size | meaning |
|---|---|---|
| 0x00 | 2 | tag 0x54 0x43 ('TC') |
| 0x02 | 1 | seq: + 1 for every C5 3D the receiver service took (also the refused ones in main) |
| 0x03 | 1 | state: 0 idle, 2 running, 3 done, 4 no done flag in time, 5 not available (receiver not locked), 6 dropped (loss or re-search), 7 refused in main (one already running) |
| 0x04 | 1 | t of the last command |
| 0x05 | 1 | wait to the done flag, ms, in steps of the 5 ms look (0xFF above the 150 ms bound and when none; 0 before the first command) |
| 0x06 | 1 | P02_A2 read after the result (bit 1 = crc_nonstable: the result before differed from the one before that) |
| 0x07 | 1 | P02_A4 read after rx_tmds_crc_stop (bits 2:0 = crcts, crcc 0) |
| 0x08 | 6 | CRC-48, MSB first (the six port reads in order); 00 when state is not 3 |
| 0x0E | 2 | done count: results since boot, 16-bit big-endian (wraps) |

## Bench use (bench harness, LAB image, after the code stage)

1. N30 (the Pi's own boot mode), fbpat A: `C5 3D 00`, burst DB40 until state is 3-7; three commands in a row.
   Expect state 3 every time, the same CRC three times and crc_nonstable 0 (a still picture). Three different values
   would mean the CRC covers the data islands too (audio or info packets change from frame to frame): a finding for
   OF-TMDSCRC, not a firmware failure.
2. A/B/A: fbpat B, three commands, fbpat A again, three commands. Expect CRC(A) = CRC(A') != CRC(B).
3. t = 1, 2, 3 on picture A: record what each value changes (CRC, wait, state).
4. With the source unplugged (no TMDS clock): `C5 3D 00` -> state 5.
No reference build reading exists (arming is a write, never through reference build's slave).

## Bench result (bl-136c, bench harness suite silma_lab_tcrc, op m1a.lab_tcrc)

At N30 all four steps passed. At t = 0 the value is ABSOLUTE: the first three port bytes equal the page-36 I / M CRC
of the same frame (fbpatA c013d7000000, fbpatB 6b0a2f000000, the reference build reference run values), the last three read 00; so
at t = 0 the receiver CRC covers the active video only, with the page-36 polynomial. Every repeat was equal (also
after a source off / on). t = 1: one 24-bit value twice (21eef1 21eef1); t = 2 and t = 3: the same 48-bit value
(07cb73c7d8a4). The done flag came 39-70 ms after the start (one to two input frames at 30 Hz). P02_A4 after the
stop = F8 | t << 1 (bits 7:3 read 1). crc_nonstable read 1 in 6 of 18 equal results (explained in the next section).
No source: state 5, no CRC.

## The four selections (bl-295)

Twelve pictures at N30, every t twice. With P = the 24-bit input CRC of the picture (page 36) all 48 pairs of picture
and t follow one rule:

| t | first three bytes | last three bytes |
|---|---|---|
| 0 | P | 000000 |
| 1 | 21eef1 | 21eef1 |
| 2, 3 | P xor c7d8a4 | c7d8a4 |

So t = 2 and 3 are as absolute as t = 0. c7d8a4 is what 21eef1 becomes when the CRC runs over 2048 x 1536 black
pixels from it (computed), so t = 2 / 3 look like the same CRC over the picture started at 21eef1 and not at 0
(inferred; the constant is then another one at another picture size). t = 1 does not depend on the picture and checks
nothing of it. No reason to use another t than 0. Not known: what makes 21eef1, how t = 2 and 3 differ, other modes.

crc_nonstable (P02_A2 bit 1) as the command reads it, after result k, is 1 when result k-1 differed from result k-2,
with 000000000000 before the first: 96 of 96 results here and 18 of 18. So it does compare
results, one result late. The value of the CRC itself says the same without the delay.
