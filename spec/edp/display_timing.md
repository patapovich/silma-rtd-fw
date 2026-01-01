# Display timing, DPLL, background, stream, frame CRC

M1a runs the display timing generator free (no input), at the panel's native timing and 60 Hz, with the output
forced to a background colour (black). The same timing feeds the eDP stream (MSA, transfer unit, Mvid/Nvid).

## Free-run display timing (`seq/display_freerun.tsv`, factory 620-621 ms)

The display format registers are an indexed port: P0_2A = index, P0_2B = data.
Index map: 00/01 H total, 02 H sync end, 03/04 H background start, 05/06 H active start, 07/08 H active end,
09/0A H background end, 0B/0C V total, 0D V sync end, 0E/0F V background start, 10/11 V active start, 12/13 V
active end, 14/15 V background end, 25 M:N frame-rate enable, 30/31 fixed DV total, 32/33 fixed last line
(each pair: high byte first).

| item | profile | register value |
|---|---|---|
| H total | `PANEL.h_total` = 2208 | [00][01] = 08 9C (H total - 4) |
| H sync end | `PANEL.h_sync` = 4 | [02] = 04 |
| H background start / end | 48 / 2096 | [03][04] = 00 30, [09][0A] = 08 30 |
| H active start / end | `PANEL.h_start` = 48 / 48 + 2048 | [05][06] = 00 30, [07][08] = 08 30 |
| V sync end | `PANEL.v_sync` = 2 | [0D] = 02 |
| V background start / end | 6 / 1542 | [0E][0F] = 00 06, [14][15] = 06 06 |
| V active start / end | `PANEL.v_start` = 6 / 6 + 1536 | [10][11] = 00 06, [12][13] = 06 06 |
| M:N frame rate | off | [25] = 00 |
| fixed last line | H total | [32][33] = 08 9C |
| watchdog V total | `PANEL.v_total` + 64 = 1614 | [0B][0C] = 06 4E |
| free-run V total | `PANEL.v_total` + 1 = 1551 | [30][31] = 06 0F |

Other display controls:

| register | value | meaning |
|---|---|---|
| P0_2F | 0x00 | display format double buffer off (values apply at once) |
| P0_44 bit 7 | 1 | CR44/45 show the DV total (not the last-line width) |
| P0_28 | 0xA3 | bit 7 force the timing generator (free run), bit 5 force background colour, bit 1 output run, bit 0 timing run; bit 3 frame sync = 0 |
| P0_6A | 0x00 | D-domain dither off (enable bit 5, temporal bit 4) |

the factory firmware trace writes P0_28 before the totals and the DPLL (at 621 ms, DPLL at 625 ms); Silma keeps that order.

The effective free-run V total is 1550 or 1551 lines (the factory firmware's stream clock gives exactly 60.00 Hz with 1550,
open fact OF-DVTOTAL); both lie inside the datasheet's 1525-1584. The reference build's panel configuration uses the
datasheet's typical 1549 instead (its free run would be 2208 x 1549 x 60 Hz = 205.21 MHz; not observed, it ran
frame-locked at 1545); Silma keeps the factory firmware's 1550 (`spec/panel/lp097qx1.md`, `v_total`).

## DPLL (display clock), `PANEL.dclk_freerun` = 205.344 MHz

| fact |
|---|
| The DPLL takes the crystal as reference: P1_BF bit 1 = 0; P1_BF bit 7 = 0 keeps the fixed divide-by-2 after the VCO |
| Post divider p from DCLK x 16: <= 600 MHz -> 3, <= 1200 -> 2, <= 2400 -> 1, <= 4800 -> 0 (above: 0 and the /2 bypassed). VCO = DCLK x 2^p x 2 |
| N.F = VCO / f_xtal: N = integer part, F = 20-bit fraction (upper 4 bits = floor(frac x 16), lower 16 bits = the rest x 65536). Registers: P1_C1 = (N - 2)[3:0] << 4 \| (N - 2)[7:4] last (bit 7 applies the new code; bits 6:5 kept) | (N.F code layout and order) |
| 205.344 MHz: 16 x DCLK = 3285.5 MHz -> p = 0; VCO = 410.688 MHz; N.F = 410.688 / 14.318 = 28.683336: N = 28, F = 0xAEEF1. C1 C2 C3 C0 = AA EE F1 81 |
| Cross-check with the reference build at 102.34 MHz: p = 1, VCO 409.33 MHz, N.F = 28.5886: C0..C3 read 61 A9 6B 1B (C0 bit 7 self-clears, bits 6:5 = 11) |
| Analog settings: P1_D0 bits 6:5 = p, bit 4 = 1 (pre-divider < 2), bits 3:2 = 10 (VCO band); P1_D3 = (Icp code << 5) \| ; (the factory firmware trace's 0xFB on the zero base is 0x7B on the chip); (D0 38, D2 26, D3 7B) |
| Spread off: P1_CA = 0x00 |
| P1_C8 bit 1 (eDP transmitter clock gate) is set in the PHY init, not here |

The register database for RTD2775TM names page 01 0xBF-0xD3 differently (an M/N DPLL); RL6492 uses the factory firmware's N.F
layout).

## Background colour

| fact |
|---|
| P0_28 bit 5 = 1 forces the output to the background colour |
| Colour write: P0_6C bit 5 = 0, then 1 (resets the port pointer to R and opens access); four writes of P0_6D: R, G, B (upper 8 bits of 10), then the low bits (R[1:0] << 6 \| B[1:0] << 2); P0_6C bit 5 = 0 |  |
| The factory firmware never writes the background colour (reset value: black) |

M1a writes black (00 00 00, low bits 00) in display_freerun (R6: no reliance on reset values). DEBUG command `C5 10 r g b` sets
another colour (`debug_panel.md`); P0_6C bits other than 5 stay 0 (overlay off).

## eDP stream (`seq/video_on.tsv`)

| item | value |
|---|---|
| progressive, single MAC | P9C_D9 bits 3:2 = 00 |
| CTS FIFO reset | P9C_D7 bit 2 = 0 then 1 |
| Mvid = round(DCLK / link symbol clock x 32768); link symbol clock = 27 MHz x 0x100 value (270 MHz at 0x0A; x 0.9975 with SSC) | 205.344 / 270 x 32768 = 24921.4 -> 0x006159 |
| Nvid | 0x008000 |
| Mvid source | firmware M/N: P9C_A8 bit 7 = 0 and P9C_F3 bit 0 = 0. Loading: P9C_B4 bit 6 = 0 (the double buffers apply at their trigger, not at V blank; the bit is shared by the MSA and the Mvid/Nvid buffers), then P9C_A8 bit 6 = 1, the Mvid/Nvid double-buffer trigger, which the hardware clears (P9C_A8 reads 0x00 afterwards) |
| P9C_F3 | 0x00 (bit 0 = 0: M/N from the firmware values, independent of the MSA path; bits 7:1 dummy) |
| MSA block reset | P9C_A1 bit 6 = 1 then 0 |
| MSA timing | H total 08 A0 (2208), H start 00 30, H width 08 00, H sync 00 04, V total 06 0E (1550), V start 00 06, V height 06 00, V sync 00 02 (P9C_B7..P9C_C6, high byte first) |
| MSA MISC0 / MISC1 | P9C_B5 bits 2:1 = 00 (RGB), bits 7:5 = 001 (8 bpc): 0x20; P9C_B6 = 0x00 |
| MSA double-buffer trigger | P9C_B4 bits 7:6 = 10: bit 7 loads the MSA values written above, bit 6 = 0 applies them at once (not at V blank); the hardware clears bit 7, P9C_B4 reads 0x00 |
| transfer unit | P9C_D3 bit 7 = 0; P9C_A1 bit 7 = 1 then 0 (pixel generator reset); P9C_CC = 0x20 (TU size 32) |
| valid symbols per TU, in eighths: round(8 x 32 x 3 x DCLK / (4 x 270 MHz)), via a x10 rounding step | 146.0 -> P9C_CD = 146 >> 3 = 0x12, P9C_CE = 146 & 7 = 0x02 |
| video data per line: ceil(2048 x 24 / (4 x 8)) = 1536 | P9C_CA = 0x06, P9C_CB = 0x00 |
| hardware H delay | P9C_D3 bit 7 = 1, then wait >= 45 ms (one frame at 23 Hz) |
| arbiter secondary end count | P9C_D4 = 0x00, P9C_D5 = 0x10 |
| FIFO status clear | P9C_A4 = 0xFF |
| video on | P9C_01 bits 7:4 = 0100 (video pattern), bits 1:0 = 10 (change at V sync): 0x42 |

Video off (idle): P9C_01 = 0x02 (bits 7:4 = 0000, bits 1:0 = 10).

## D-domain frame CRC (page 36)

| fact |
|---|
| P36_2C: bit 3 starts the D CRC; it is double-buffered and takes effect at the D V sync rising edge, after which the result updates every frame; bit 7 selects the point: 0 after the D-dither, 1 the later point (after OD / live show); P36_2D..P36_32 = 48-bit CRC, high byte first |
| Arming: write 0x00, then 0x08 (after the D-dither). The reference build's bench tool uses the same values |
| The factory firmware reads the result 2 ms after a D V sync event (P0_03 bit 3, write 1 to clear); it waits for that event only while the timing generator runs (P0_28 bit 0 = 1) and the DPLL is powered (P1_D1 bit 0 = 0) |
| I-domain (P36_00..06) and M-domain (P36_40..46) CRCs need an input: M1b |

M1a arms the D CRC once at the end of display_freerun (P36_2C = 0x00, then 0x08) in release and DEBUG builds (a read
is the bench's proof, DESIGN release 0x35 "frame CRC").

Aligned copy (`seq/link_monitor.tsv` steps 9-13): every 1000 ms while DCLK_UP = 1, the panel service clears the D V
sync event, waits for it (<= 50 ms), waits 2 ms more and copies P36_2D..32 into the M1a status block (0x50..0x55),
with a sequence byte (0x4F) that is odd while the copy is written. A copy is therefore never split between two frames.

Raw reads: the bench may also read P36_2D..32 with a 6-byte burst over 0x35 (page 36 is in the M1a peek allowlist
behind the `DCLK` gate). The burst takes a few microseconds inside INT1, but it is not aligned to the D V sync: a
raw value counts only when two bursts at least 20 ms apart return the same six bytes.

With D-dither off and a constant background the expected result is one value for every frame (open fact
OF-DCRC-STEADY). A stale CRC (a D domain that stopped) would also look steady, so the bench check (B1a.1) asks for
more: a different steady value after `C5 10 ff 00 00` that returns to the first one after `C5 10 00 00 00`. On the
board a black frame gives 00 00 00 00 00 00, the same as the reset value, so the value itself
proves nothing for black; red gave 0D 6B B3 00 00 00 and green 51 0D 6B 00 00 00, each steady.
