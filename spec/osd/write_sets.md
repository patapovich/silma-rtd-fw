# OSD write sets

Port notation: `WOPT=v` = write v to 0x0094; `ADDR=a` = 0x0090 = a >> 8, 0x0091 = a & 0xFF; `DATA b...` = bytes to
0x0092 in order. All values from `README.md`; tags there.

## Minimal show: one window of text (Silma, plain font path)

Given R rows x C columns of 12 x 18 cells, glyph set G (n glyphs, index 0..n-1), map base M = R + 1, font base
F = M + R x C, origin (H in 4-pixel steps, V in lines):

1. Palette: for each used index i: 0x006E = 0x80 | i; 0x006F = R, G, B; 0x006E = 0x00. [reference build order]
2. Engine off while loading (reset state: off): 0x3A02 bit 0 = 0, 0x006C bit 0 = 0.
3. Row commands: WOPT=0xE8, ADDR=0x000, DATA (80, 11, C) x R. End word: WOPT=0x28, ADDR=R, DATA 00.
4. Bases: 0x3A17 = (F >> 9) & 0x18 (decoder bits 1:0 = 0); 0x3A0E = (F >> 4) & 0xFF;
   0x3A0D = ((M >> 4) & 0xF0) | (F & 0x0F); 0x3A0C = M & 0xFF; 0x3A19 = 0; 0x3A1B = (M >> 4) & 0xF0;
   0x3A1C = M & 0xFF. [reference build writes this order]
5. Map: WOPT=0xE8, ADDR=M, DATA (0x4C | (g >> 8) << 5, g & 0xFF, fg << 4 | bg) for every cell, row after row.
6. Font: WOPT=0xE8, ADDR=F, DATA 27 bytes per glyph for glyphs 0..n-1 (bit order H1, OF-OSD-GLYPHBITS).
7. Background window (optional; the cells already paint their background): WOPT=0xE0, ADDR=0x100 + 4 w, DATA 12
   bytes: 00 00 00, xs/ys high nibbles, xs, ys, xe/ye high nibbles, xe, ye, 00, colour, 0x01 (0x81 to blend).
8. Fixed controls as reference build: 0x3A2C = 0x04 (Silma: + the plan's `dv_shift`, README "Position"), 0x3A2F = 0x50,
   0x3A32 = 0x0A, 0x3A1E = 0x00, 0x3A18 = 0x10, 0x3A09 = 0x00, 0x3A0A = 0x00 (no double size, no
   transparency), 0x3A0B = 0x00, 0x0093 bit 7 = 0.
9. Position: 0x3A06 = (H >> 8) & 0x0C; 0x3A01 = (H >> 2) & 0xFF; 0x3A00 = (V >> 3) & 0xFF;
   0x3A02 = ((H & 3) << 6) | ((V & 7) << 3) (bit 0 still 0).
10. Engine on: 0x3A02 bit 0 = 1; wait two frames (display vertical sync).
11. Overlay on: 0x006C bit 0 = 1.

## Hide and show again

- Hide: 0x006C bit 0 = 0. Show again: 0x006C bit 0 = 1. (reference build hide:.)
- Off: hide, then 0x3A02 bit 0 = 0 (and WOPT=0x00 first, as reference build does before turning the engine off).
- Clear one window: WOPT=0x80, ADDR=0x103 + 4 w, DATA 00.

## Double size, rotation

- Double size: 0x3A0A bits 1:0 = 3 (both); while the overlay is hidden, then show.
- Rotation 90 / 270 (later): glyphs loaded with 0x3A0B bits 7:6 = 3 / 2 and bit 2 = 1, display with bit 0 = 1,
  0x3A41 bit 2 = 1, 0x3A3E / 0x3A3F = map row size. Not in reference build (OF-OSD-ROTATE).

## reference build order (row numbers)

| ms | rows | what |
|---|---|---|
| 495 | 16695-16780 | palette entries 0-15 (first set) |
| 496-503 | 17397-17592 | offsets 0x3A1E 0x3A2C 0x3A2F; byte write SRAM word 0 = 00 00 00; 0x3A09 = 0; 0x0093 = 0; 0x3A18 = 0x10; 0x3A32 = 0x0A |
| 1866 | 180968 | hide: 0x006C = 00 |
| 1866 | 180973-181174 | clear all window records (byte 11 = 0 at 0x103 + 4 n, 0x203 + 4 n, 0x223 + 4 n); row commands 80 11 24 at words 0-7 |
| 1867 | 181185-181199 | end word 8 = 00; bases (font 0x129, map 0x009, row 0) |
| 1867 | 181202-181207 | map: 288 words 4C 00 10 |
| 1867 | 182072-182221 | 0x3A09, 0x3A0A = 0, offsets, rotation regs, 0x3A18, 0x3A09 = 0x60, 0x3A07 = 0, transparency type 1, palette (second set), 0x3A21 = 0, 0x3A22 = 0xFF |
| 1868-2173 | 182232-210557 | glyph loads through the decoder; windows 0 and 1, records 0x100 and 0x104 (189287, 196190); menu text cells (6C gg 10) |
| 2199 | 216107-216110 | position 0x3A06 0x3A01 0x3A00 0x3A02 = 00 32 57 80 |
| 2233 | 223231 | engine on: 0x3A02 = 0x81 |
| 2266 | 230200 | overlay on: 0x006C = 0x01 |
