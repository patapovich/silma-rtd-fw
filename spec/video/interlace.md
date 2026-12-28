<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Interlaced input: detection, field record and bob display (M2)

Facts the interlace path uses (`design:interlace`). The receiver takes interlaced HDMI (480i, 576i, 1080i) as a
stream of fields and shows every field scaled to the full window height, the second field moved by half an input
line (bob). The chip has no frame store on this board, so no weave and no motion-adaptive deinterlace (B4). The
whole path is off unless the build sets `bob` (`spec/video/policy_limits.tsv`, `POLICY_BOB`); the interlaced VICs come
back to the EDID with the same flag (`spec/board/pcb800869_edid.tsv`). Bench proof is open: the bench has had no
interlaced sender so far (the Pi's boot mode is fixed); the bench plan is.

## D: detection

| id | fact |
|---|---|
| D1 | P00.1A bit 5 (`field_toggle`) is a write-1-clear latch: "a field toggle happened since the last clear". Read without a clear it stays 1 after any toggle (lock transient), which is why the 2026-12-11 check (read only, no clear) took the progressive 30 Hz input for interlaced, and why it reads 0x20 on progressive in the 2026-12-14 run |
| D2 | The HDMI MAC flags the field parity of the stream: P02.CA[50] bit 6 (`eot`) = "the even / odd field toggled" (write-1-clear), bit 5 (`se`) = even / odd signal error (write-1-clear) |
| D3 | Check: clear both latches, wait at least two input V syncs, then: with HS and VS seen in the stream (P02.A4 bits 4:3) interlaced = `eot` 1 and `se` 0; a DE-only stream (no HS / VS seen) uses P00.1A bit 5 instead. Clear again after the read |
| D4 | Field source and the sense of the compensation follow the path: `eot` path P00.13 bit 0 = 0 (field from the interface) and P00.32 bit 6 = 1; P00.1A path P00.13 bit 0 = 1 (internal field detection) and P00.32 bit 6 = 0 |
| D5 | (open, not used yet) per-field V start: when the two fields' auto-function V starts differ by one line the smaller start is kept and P00.13 bit 6 (odd-controlled one-line delay) is set, with a re-check of the inversion; equal starts flip the compensation sense for some formats |
| D6 | The off-line measure's V period is one VS period, so it reads N or N + 1 lines (262 / 263, 312 / 313, 562 / 563) depending on the field it caught; two pops may differ by one line |
| D7 | The measure blocks also carry field bits (P30.1B / P16.1B: field location and toggle by line count and by VS position, write-1-clear). They read 1 on progressive 60 Hz without a clear (B60 71 / 31 / 74); after a clear: not measured. Not used by the check; DEBUG reads them for the bench |

## R: the field record

| id | fact |
|---|---|
| R1 | An interlaced input is recorded per field: V total = the measured VS period (the shorter field is kept), V active = lines per field, V rate = field rate. 480i is 240 active lines at 59.94 Hz, 1080i 540 at 60 / 50 Hz. Nothing doubles the height in the record |
| R2 | Two pops of an interlaced input may differ by one line of V total; the timing-change check allows it (the glitch decision already allows one line: `VIDEO_VTOTAL_SLACK`) |
| R3 | (open) 480i / 576i carry pixel repetition 2. reference build never writes the MAC down-sample count and scales the 1440 transported pixels like any width (desk read of its code, 2026-12-16); `prdsam` is 1 in `spec/chip/rl6492/seq/rx_mac_verify.tsv` step 31. Whether the measure reads 720 / 858 or 1440 / 1716 is not measured (OF-ILACE-PR) |

## B: bob display (frame sync, line buffer)

| id | fact |
|---|---|
| B1 | The display runs at the field rate; each field is scaled to the window height with the field values (V scale = window height / field lines) |
| B2 | With V scale-up the V initial phase byte gets + 0x40 (0xFF when the sum is above 0xFF) and P00.32 bit 7 (`odd_v_en`, video-mode compensation) = 1; bit 6 (`odd_v_inv`) = the sense of D4. Without V scale-up (1:1 or V scale-down) both stay 0 and no + 0x40. Bits 7:6 are double-buffered |
| B3 | Frame sync: P00.43 bit 1 (`odd_tune_en`) = 1 and bit 0 (`odd_tune_inv`) = P00.32 bit 6; the first delay (P00.41, P00.3F bits 5:4, P00.3D bits 7:4) holds the IVS-to-DVS delay, the second (P00.42, P00.3F bits 1:0, P00.3D bits 3:0) the delay minus half an input line, so the two fields start half an input line apart |
| B4 | No deinterlace block and no frame store on this board: weave needs both fields in memory (one frame, 720 x 480 x 3 B = 1 MB for 480i, 1920 x 1080 x 3 B = 6.2 MB for 1080i), motion-adaptive needs that plus a motion history; the line buffer holds a few lines only |
| B5 | (open) the hardware meaning of + 0x40 (a quarter or half an input line, which field gets it) and the right compensation sense are a bench question: the picture must not move up and down by a line between fields (absolute CRC per field equal on a still pattern, B-ILACE plan) |
