<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Interlaced input: detection, field record and bob display (M2)

Facts the interlace path uses (`design:interlace`); DisplayPort is section P. The receiver takes interlaced HDMI (480i, 576i, 1080i) as a
stream of fields and shows every field scaled to the full window height, the second field moved by half an input
line (bob). On a board without a frame memory there is no weave and no motion-adaptive deinterlace (B4). The
display part is off unless the build sets `bob` (`spec/video/policy_limits.tsv`, `POLICY_BOB`); the check D3 runs in every image
and without `bob` tells the OSD alone (`../osd/README.md` "Interlaced sources"). The interlaced VICs come
back to the EDID with the same flag (`spec/edid.tsv`). Images that use a frame memory (the normal ones of the
RTD2556T board) always have it, and show a still picture whole: `../board/rtd2556t_97.md` "Two fields in the memory".
The first board has it off: its bench has had no interlaced sender so far (the Pi's boot mode is fixed); the bench plan is.

## D: detection

| id | fact |
|---|---|
| D1 | P00.1A bit 5 (`field_toggle`) is a write-1-clear latch: "a field toggle happened since the last clear". Read without a clear it stays 1 after any toggle (lock transient), which is why the 2026-12-11 check (read only, no clear) took the progressive 30 Hz input for interlaced, and why it reads 0x20 on progressive in the 2026-12-14 run |
| D2 | The HDMI MAC flags the field parity of the stream: P02.CA[50] bit 6 (`eot`) = "the even / odd field toggled" (write-1-clear), bit 5 (`se`) = even / odd signal error (write-1-clear). On the RTD2556T board, read after a clear, bit 6 was 1 in all 288 looks at 480i, 576i and 1080i and 0 in all 75 at progressive inputs, bit 5 always 0, and the latch of D1 said the same in every look. On the RL6492 no interlaced input was read yet (OF-ILACE-EOT) |
| D3 | Check: clear both latches, wait at least two input V syncs, then: with HS and VS seen in the stream (P02.A4 bits 4:3) interlaced = `eot` 1 and `se` 0; a DE-only stream (no HS / VS seen) uses P00.1A bit 5 instead. Clear again after the read |
| D4 | Field source and the sense of the compensation follow the path: `eot` path P00.13 bit 0 = 0 (field from the interface) and P00.32 bit 6 = 1; P00.1A path P00.13 bit 0 = 1 (internal field detection) and P00.32 bit 6 = 0; both before the V start rule D5 |
| D5 | Per-field V start: with the syncs made from DE (`P02.A7.de_only`, set for inputs with HS and VS too) a V sync has a fixed place behind the end of a picture, and the blanks of a CTA format's two fields differ by a line, so the V starts are one line apart. Then P00.13 bit 6 = 1 delays the V sync of one field by a line, bit 7 = 1 that of the other field when the starts still differ, and the capture window has the smaller start. With starts one line apart, and with equal ones, the sense of D4 is the other one: P00.32 bit 6 = 0 on the `eot` path, 1 on the P00.1A path. Starts further apart: no delay, the sense of D4. Silma reads four fields for each answer, so a late main loop does not take one field for both |
| D6 | The off-line measure's V period is one VS period, so it reads N or N + 1 lines (262 / 263, 312 / 313, 562 / 563) depending on the field it caught; two pops may differ by one line. Pops two V syncs apart are all of the same field, so the looks at the V start (D5), which are of both, take the running measure too: the plan never gets the longer one |
| D7 | The measure blocks also carry field bits (P30.1B / P16.1B: field location and toggle by line count and by VS position, write-1-clear). They read 1 on progressive 60 Hz without a clear (B60 71 / 31 / 74); after a clear: not measured. Not used by the check; DEBUG reads them for the bench |

## R: the field record

| id | fact |
|---|---|
| R1 | An interlaced input is recorded per field: V total = the measured VS period (the shorter field is kept), V active = lines per field, V rate = field rate. 480i is 240 active lines at 59.94 Hz, 1080i 540 at 60 / 50 Hz. Nothing doubles the height in the record |
| R2 | Two pops of an interlaced input may differ by one line of V total; the timing-change check allows it (the glitch decision already allows one line: `VIDEO_VTOTAL_SLACK`) |
| R3 | 480i / 576i carry pixel repetition 2. `prdsam` is 1 (`spec/chip/rl6492/seq/rx_mac_verify.tsv` step 31): the receiver takes the copies out by the factor of the AVI, so the measure reads 720 / 858 and 720 / 864, and the pixel clock is the TMDS clock divided by the factor. Silma lets the measure decide: when H total and line rate give the divided clock, the record has the picture's pixels and that clock; when they do not (a receiver that kept the copies), the record is as sent and the policy divides the width. Not measured on the RL6492 (OF-ILACE-PR) |
| R4 | The first field of a frame has the top line in every interlaced format, 480i too: its lines are 1, 3, 5... of the picture, those of the second field 2, 4, 6... The first field is the one whose V sync starts together with an H sync, and its blank is the shorter one by a line; the V sync of the second starts half a line later. For 480i that is lines 22 to 261 and 285 to 524 of the 525, a line lower in the practice for MPEG-2 (DVD, broadcast), 23 to 262 and 286 to 525: the same order. Only material coded as 23 to 262 and 285 to 524 (DV) has it the other way round, and no field of a stream tells that. So bob and weave need no exception for a format. A test source that sends this order is shown right, woven and as a bob; no player or other real 480i source has been looked at |

## B: bob display (frame sync, line buffer)

| id | fact |
|---|---|
| B1 | The display runs at the field rate; each field is scaled to the window height with the field values (V scale = window height / field lines) |
| B2 | With V scale-up the V initial phase byte gets + 0x40 (0xFF when the sum is above 0xFF) and P00.32 bit 7 (`odd_v_en`, video-mode compensation) = 1; bit 6 (`odd_v_inv`) = the sense of D4. Without V scale-up (1:1 or V scale-down) both stay 0 and no + 0x40. Bits 7:6 are double-buffered |
| B3 | Frame sync: P00.43 bit 1 (`odd_tune_en`) = 1 and bit 0 (`odd_tune_inv`) = P00.32 bit 6; the first delay (P00.41, P00.3F bits 5:4, P00.3D bits 7:4) holds the IVS-to-DVS delay, the second (P00.42, P00.3F bits 1:0, P00.3D bits 3:0) the delay minus half an input line, so the two fields start half an input line apart |
| B6 | A field lasts half a line longer than the V total of the record (R1: the shorter field): the two together have 2 N + 1 lines. The plan (display V total, clock, frame-sync distance) and the clock tune reckon with N + 1/2, so the last display line is as long as for a progressive input: 1080i 1600 display lines, 480i 1680, as 1080p60 and 480p |
| B4 | No deinterlace block and no frame store on this board: weave needs both fields in memory (one frame, 720 x 480 x 3 B = 1 MB for 480i, 1920 x 1080 x 3 B = 6.2 MB for 1080i), motion-adaptive needs that plus a motion history; the line buffer holds a few lines only |
| B5 | The compensation takes 0x80 from the V start phase of one field, the one of the shorter sync delay; the other one is shown at the phase with + 0x40. Measured on the RL6432; the RL6492 is open (OF-ILACE-SENSE) |

## P: the DisplayPort input (RL6492, images with DP and bob)

The scaler side (B1 to B6) is the one of HDMI. The receiver side is not: the receiver makes the syncs itself, so it is
told how to tell the fields apart, and gives each its own V sync delay (`spec/dp/README.md` "Interlaced streams",
`spec/chip/rl6492/seq/dprx_stream.tsv`).

| id | fact |
|---|---|
| P1 | A source marks an interlaced stream in the VB-ID (B601): bit 2 = interlaced, bit 1 = which field just ended. The attributes describe one field; the V total taken is the even field's word (B610), the shorter field |
| P2 | The two fields are a line apart in length: the receiver counts each from blank mark to blank mark (B558 to B55A). Lengths at most half a line apart: shown as progressive |
| P3 | The even delay is a line longer than the odd one, so both fields start at the same line behind their made V sync: the case of HDMI with the V sync delay of D5 on, without that delay (P00.13 bits 7:6 = 0) |
| P4 | Field signal from the VB-ID (B557 = 80 or 90): P00.13 bit 0 = 0 and P00.32 bit 6 = 1. By the receiver's own count (C0): P00.13 bit 0 = 1 and P00.32 bit 6 = 0. The sense does not turn as in D5: that rule of the factory does not run for DP, and B557 bit 4 has put the field signal in a fixed sense before |
| P5 | (open) all of it on the chip: no interlaced DP stream has reached the board. The factory takes C0 only when the capture saw the field change too (P00.1A bit 5); Silma does not look |

## The RL6432 (RTD2556T board)

The registers of this path have the same names, addresses and fields on both chips (`spec/chip/rl6432/regs.tsv`,
), and the board's factory firmware uses them for the same things with the same values: D3 to D5, B2 with
its + 0x40, B3. So the common code serves both chips. On the RTD2556T board 480i, 576i, 1080i60 and
1080i50 stood still in a probe image with `bob` 1: latches, V start rule, fine-tune sense and compensation sense as
described here. Nothing of it has run on the RL6492 board. The sync delay has little room downwards
(some 0.1 input line) and 0.4 line upwards.

P00.13 is one byte for two owners there: the capture set-up writes the bytes that come up in any state, and the measure
before it may have set the V sync delay of D5. In a build with bob the set-up leaves bits 7, 6 and 0 alone.

## Why the sense turns (a derivation, not a measurement)

The RL6432 does as derived here; a belief for the RL6492. Field lines, L = the field with the longer blank, S = the other one; the two V
totals are N + 1 and N. L is the lower field of the CTA formats (1080i: 23 blank lines before it, 22 before the other).

- Without the delay, V sync L to V sync S is N + 1 lines and back N lines. Display frames of equal length, N + 1/2,
  need the shorter sync delay at S. The window starts where S starts, so L is taken from one blank line earlier: its
  line numbers are one too high, and as the lower field it should be half a line lower: together half a line the other
  way, so the compensation belongs to S too.
- With the V sync of L a line later the two intervals are N and N + 1, both fields start at the window's first line, and
  the shorter delay and the compensation belong to L.
- So the sense turns when the delay is on, and both uses always want the same field, which is why one bit serves both.
- + 0x40 is then a quarter of a field line, and the compensation takes half a line (0x80) from one field: the two
  fields stand a quarter line to either side of the middle.

A wrong tune sense gives display frames that are longer and shorter by an input line in turn, which the count of lines
of each display frame shows. A wrong compensation sense gives fields a whole field line apart, which the display CRC
shows. What a bench has to read to settle it: `spec/open_facts.md`, OF-ILACE-SENSE.
