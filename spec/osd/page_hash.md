# OSD visible-page hash (v1)

One definition that the emu2 OSD model and the host preview both compute; equal hashes = the same picture.

## Input

Only OSD state: window records (window-control space), row commands, character map, font words, palette (overlay
colour table entries 0-15), and the global controls that change pixels: engine on (0x3A02 bit 0), overlay on
(0x006C bit 0), double width / height (0x3A0A bits 1:0), map rotation (0x3A0B bit 0, 0x3A41), base registers. The
OSD position (0x3A00-0x3A06), the fixed offsets and the transparency level do not enter the hash (they move or blend
the page, not its content); the model reports them beside the hash.

## Render

1. If the engine or the overlay is off: the page is empty; hash of `SILMA-OSD-PAGE v1 0 0 0 0\n` + palette.
2. Plane coordinates start at the OSD origin (0, 0). Character cells: row r starts at y = sum of the heights of
   rows 0..r-1 (byte 1 + 1); cell c of the row starts at x = sum of the widths (byte 0 bits 4:0) of cells 0..c-1.
   Rows are read from the row base until the end marker (byte 0 bit 7 = 0) or 255 rows.
3. A 1-bit cell: glyph = byte 1 | (byte 0 bit 5) << 8, words font_base + 9 x glyph, pixel bit order H1
   (`README.md`, "Formats"); bit set -> foreground index (byte 2 bits 7:4), clear -> background index (bits 3:0).
   Cells wider than 12 pixels: extra columns are background (open: OF-OSD-ROWLEN). Rows taller than 18: extra lines
   are background.
4. Windows: every enabled record (byte 11 bit 0) of windows 0-9 fills [x_start, x_end] x [y_start, y_end]
   (inclusive) with its colour index under the characters; a higher window number paints over a lower one.
   Shadow, border, gradient: not drawn in v1 (the model reports a
   warning if they are set).
5. Transparent pixels: no window and no cell covers them -> 0xFF. Background index 0 is a normal colour in v1
   (OF-OSD-TRANSP).
6. Double width / height: every pixel is repeated 2 x horizontally / vertically after steps 2-5.
7. Crop: bounding box of all non-0xFF pixels: x0, y0 (top-left in plane coordinates after the double width / height stage), w, h. Empty page:
   0 0 0 0.

## Hash

sha256 over, in this order:
1. ASCII header `SILMA-OSD-PAGE v1 <w> <h> <x0> <y0>\n` (decimal, one space between fields).
2. The 16 palette entries 0-15 as R G B bytes (48 bytes).
3. The pixel bytes of the crop, row after row, left to right: palette index 0-15, or 0xFF for transparent.

Report as lowercase hex. A change of the render rules (for example the glyph bit order once OF-OSD-GLYPHBITS is
closed, if it differs from H1) bumps the version to v2 in the header.

## Position beside the hash

The position is not hashed (a preset move must not change the hash). The model reports it as `position`
(`h_units` in `position_step` units, `h_px` = h_units x step, `v_lines`); the E3.2 check compares (h_units,
v_lines) with the host side `lay['origin'][page]` (after a move: `lay['places'][page][preset]`), both in the
panel frame, top-left corner of
the turned card (README.md "Position", until OF-OSD-ROTATE). Equal hash + equal position = the same
picture at the same place.

## PNG for humans

Same crop, 8-bit RGB: palette index -> its R G B entry; 0xFF -> a checker of magenta FF00FF and dark grey 404040 in
4 x 4 pixel squares (square colour = ((x / 4) + (y / 4)) mod 2, from the crop origin). The PNG is not hashed.

# OSD visible-page hash (v2, style v2 pages)

v1 above stays the hash of the 1-bit `info` page of the first driver. v2 covers what the style v2 pages use
(`STYLE.md`); `tools/osd_design.py page_hash_v2` is the host side, the emu2 OSD model must compute the same.

## Render v2 (differences from v1)

All coordinates below are plane pixels: from the OSD origin (0, 0), before the double width / height stage.
"Refused" = no v2 hash exists for that state (the model raises in strict mode, the host side never builds it); the
open fact that would define it is named.

1. Off: engine or overlay off -> empty page, header `v2 <orientation> 0 0 0 0`, no pixel bytes.
2. Map and rows: one-map mode only (0x3A18 bit 3 = 0): row commands from SRAM word 0, the map from the map base,
   row height = byte 1 bits 5:0 + 1, cells per row = byte 2 bits 6:0, end marker byte 0 bit 7 = 0 or 255 rows (as v1). Two-map mode
   (0x3A18 bit 3 = 1: rows from 0x3A19, a second map): outside v2, refused (map B layout not described; a later
   version defines it). Cells go left to right from x = 0 by form = char byte 0 bits 7:6. Map plane = the widest
   row (sum of its cell widths) x the sum of the row heights.
3. Cell forms:
   - 00 blank: width = byte 1 (0-255; 0 = no pixels, the next cell starts at the same x; wider gaps take several
     blank cells), colour index = byte 2 bits 5:0 (0-63, assuming 0x3A33 bit 5 = 0, OF-OSD-BLANKCOL), the whole
     row height; colour 0 = clear (draws nothing). Byte 0 bits 5:0 must be 0; other values are refused (meaning
     open, OF-OSD-BLANKCOL).
   - 10 2-bit: 12 (24 in 24 x 36 mode) pixels wide, glyph = byte 1 + offset2 at font_base + words x (glyph);
     pixel level k (0-3) -> colour entry k of the char command (`char_cmd.tsv` rows `2bit_*`), + 16 when the row
     command byte 0 bit 6 is set. The style v2 ramps put index 0 at level 0 (`osd_design.ramp`).
   - 11 4-bit: as 2-bit with 16 levels, level v -> index 16 x block(v / 4) + v (`char_cmd.tsv` 4bit_blocks); the
     row command byte 0 bit 6 is NOT applied to 4-bit cells. 0x3A07 bit 2 = 1 (background from char byte 0 bits
     5:0): refused (not measured, OF-OSD-MBITPACK). Level 0 is clear when bits 3:0 of byte 0 are 0, whatever its
     entry is, else drawn.
   - 01 1-bit: width = byte 0 bits 4:0 (0-31), glyph = byte 1 | (byte 0 bit 5) << 8, words font_base + (cell w x
     cell h / 24) x glyph (9 words for 12 x 18, 36 for 24 x 36). The cell box is width x row height; a pixel of the
     glyph with its bit set -> foreground (byte 2 bits 7:4), every other pixel of the box -> background (byte 2 bits
     3:0), lines below the cell height too (OF-OSD-ROWLEN); a row lower than the cell crops the glyph. Background
     entry 0 is clear, foreground entry 0 is drawn (v1 draws both).
     12 x 18: pixel column = glyph column, order H1 (OF-OSD-GLYPHBITS), columns from 12 on are background.
     24 x 36: packed as one bit plane of a 2-bit glyph. The left half of the glyph has the first n // 2 of the n
     pixels, the right half the rest; each half starts at its column max(0, ceil((12 - n // 2) / 2)), and the pixels
     past its column 11 are background [eleven widths from 4 to 31].
   - Multi-bit glyphs (2-bit, 4-bit) draw their first min(cell height, row height) lines; lines of the row below
     the cell height draw nothing (clear). A blank of entry 0 is clear (the window under it stays), and so is level 0
     of a 2-bit cell when the low three bits of its entry are 0; the levels 1-3 are always drawn, in entry 0 too.
   - Pixel packing in glyph memory: README.md "Multi-bit glyphs", in ONE function in the model and one in the generator;
     this hash is defined on levels, so a packing change does not change it.
4. Windows 0-9: a record is drawn when byte 11 bit 0 = 1 and x_end >= x_start and y_end >= y_start (else it draws
   nothing and does not grow the plane); box [x_start, x_end] x [y_start, y_end] inclusive (OF-OSD-WINEND), colour
   = 6-bit index; a higher window number paints over a lower one; windows 2, 8 and 9 lie over the cells when
   their bit of 0x3A08 (7, 5, 6) is set, every other window under them. Windows are not clipped: the plane grows to hold every drawn box (rule 7); the panel size is no
   input, so a box beyond the panel still counts. A plane wider or higher than 2048: refused (model cap).
   Shadow, border, gradient: not drawn (the model reports a warning).
5. Rounded corners: only windows 0 and 5 have a round word (window-control word 0x178 / 0x19B byte 0,
   `window_fields.tsv` round_*); no other window is cut. Round bit on: size r = 8 / 16 / 32 for size field 0 / 1 /
   2; field 3 is refused (OF-OSD-ROUND). cut(i) = value i of the size-r profile in the corner tables (r = 8: 3-bit
   values in 0x3A60-0x3A63, r = 16: 4-bit values in 0x3A64-0x3A6B, two per byte, low nibble first; r = 32: 5-bit
   values in 0x3A6C-0x3A8B, one per byte), i = corner line, 0 = the outer edge. For line y of the window:
   i_top = y - y_start, i_bot = y_end - y. If i_top < r: left cut = cut(i_top) when round_ul (tl) is on, else 0;
   right cut = cut(i_top) when round_ur (tr) is on, else 0. This top rule also holds for a line in both bands (a
   window lower than 2 r) and when tl / tr are off: the bottom corner bits do not act on that line (the
   hardware for windows lower than 2 r is part of OF-OSD-ROUND; the generator never writes one). Else if i_bot < r:
   the same with round_ll (bl) / round_lr (br) and cut(i_bot). The line draws [x_start + left, x_end - right]
   (nothing when that is empty). Silma writes cut(i) = r - floor(sqrt(r^2 - (r - i - 0.5)^2) + 0.5) into the
   tables; the host side uses this formula. Profiles: r = 8 -> 5 3 2 1 1 0 0 0; r = 16 -> 12 9 7 6 5 4 3 2 2 1 1 1
   0 0 0 0; r = 32 -> 26 22 20 17 16 14 13 11 10 9 8 7 7 6 5 5 4 3 3 3 2 2 1 1 1 1 0 0 0 0 0 0. The meaning
   "pixels cut per line" is the open fact OF-OSD-ROUND (the bench run compares the CRC).
6. Transparent: no window and no non-clear cell pixel -> 0xFF. The blend level and the blended colour do not enter
   the hash (reported beside it).
7. Crop (no transparent-pixel crop as in v1): the plane from (0, 0) to the far edges of the union of the map plane
   (after the orientation turn of rule 8) and the drawn window boxes, in the panel frame. Style v2 pages: window 0
   (the card) starts at (0, 0) and contains every other window and every cell, so the crop is the window 0 box
   (`osd_design` scene.w x scene.h). Nothing lies outside the crop by this definition.
8. Orientation: the page is turned from the viewer frame to the panel frame: 0 none; 90 = counter-clockwise by 90
   (the viewer turned the panel clockwise; viewer pixel (x, y) of a W x H page lands at panel (y, W - 1 - x));
   180 = both axes reversed; 270 = clockwise by 90 (viewer (x, y) -> panel (H - 1 - y, x)). Vector: the viewer page
   `a b c / d e f` (W 3, H 2) is `c f / b e / a d` at 90, `d a / e b / f c` at 270 and `f e d / c b a` at 180.
   In the model this is the result of the hardware auto rotation (90 / 270) or of the software-turned data (180);
   the model renders what the registers say, the host side turns its viewer-frame page. Equal hashes = the rotation
   registers do what the design assumes (bench proof B3.3 per orientation, OF-OSD-ROTATE).
   - Header orientation: 90 / 270 come from the auto rotation registers. Without auto rotation it is the software
     orientation of the page set, 0 or 180: the generator records it with every page set it writes (page set
     metadata), because no register holds it; the model takes it from its caller. Any other value: refused. A
     software orientation together with auto rotation: refused.
   - Auto rotation is on only when ALL hold: 0x3A41 bit 0 = 1; direction 0x3A41 bits 5:4 = 0 (90) or 1 (270); map A
     remap 0x3A41 bit 2 = 1; map rotation 0x3A0B bit 0 = 1; the font library turned to the same direction (a 0x3A41
     write with bit 3 = 1 and that direction; the hardware clears bit 3 when done). A generator writes, for 90:
     0x3A0B = 0x01, 0x3A41 = 0x0D (bits 3, 2, 0) and waits until bit 3 reads 0; for 270: 0x3A0B = 0x01,
     0x3A41 = 0x1D. [direction codes, README "Rotation"] Refused: 0x3A41 bit 0 with any of
     the other conditions missing, direction 2 (hardware 180, not used, README "Rotation") or 3 (no meaning), and
     0x3A0B bit 0 without 0x3A41 bit 0.
   - The turned picture is the chip's, not the design's to the pixel: the remap draws a grid of one-cell words
     (README "Rotation"), so at 90 / 270 each tile stands in the grid column its left edge is nearest to, at most
     half a tile from the design's place, a slider bar moves with its track, and the plane is as wide as the grid
     (ceil(card width / tile width) tiles). The host side draws the same picture (`tools/gen_osd_page.py`
     `placed_scene`), so the preview is what the panel shows.
   - Auto rotation walks the map rows 0 .. 0x3A3E - 1 only; the rows behind them draw nothing. Refused: a total above
     the row count, and in 24 x 36 cells a walked row below 10 lines.
     A walked row below 16 lines right before a row of tiles is not refused, but the chip draws that row of tiles wrong
     (README "Rotation").
   - Auto rotation turns the map plane (map plane = sum of the walked row heights x widest row), not the window box; windows
     are written in the panel frame by software. So the generator pads the map to the card box (a clear blank to
     full width in one row, clear spacer rows below) or the cells land shifted (the model shows it: unpadded maps
     give other hashes).
   - Software 180 (no register says it): the generator reverses rows and cells, turns the tiles, prepends a clear
     blank so each row ends at the card's left edge, splits a row taller than the cell into a clear row above the
     cells (the turned glyph sits at the bottom), puts the bottom card padding on top, and mirrors the windows.
9. Double width / height (0x3A0A bits 1:0): the last stage, on the panel-frame plane after rule 8: every pixel
   repeated 2 x horizontally / vertically. At 0 and software 180 the order does not matter (pixel repetition
   commutes with the 180 turn; the host doubles before its turn and gets the same bytes). Double size with auto
   rotation: refused (README "Rotation": they exclude each other; the hardware result is open, OF-OSD-ROTATE).

## Palette entries 8-15 (style v2 ramp mixes)

The 16 hashed entries are the RGB the driver writes. `style_palette.tsv` rows 8-15 carry '-' for R G B and a
`mix` column fg/bg/k; their RGB is (`osd_design.mix_colour`): per channel, lin(c) = c / 255 / 12.92 if
c / 255 <= 0.04045, else ((c / 255 + 0.055) / 1.055)^2.4; v = (k / 3) lin(fg) + (1 - k / 3) lin(bg); out =
12.92 v if v <= 0.0031308, else 1.055 v^(1 / 2.4) - 0.055; byte = int(out x 255 + 0.5) clamped to 0-255. Values:
8 text/card/1 = 150 152 154; 9 text/card/2 = 204 206 209; 10 text/accent/1 = 152 168 240; 11 text/accent/2 = 205
212 244; 12 dim/card/1 = 98 103 111; 13 dim/card/2 = 134 140 151; 14 off/card/1 = 57 62 70; 15 off/card/2 = 77 84
94 (pinned in tests/host/test_osd_design.py; entries 10 / 11 with the accent 37 99 235 since the contrast floor of
STYLE.md).

Sliders (STYLE.md "Sliders"): slider tiles are ordinary 2-bit glyphs (levels 0 clear, 1 track, 2 fill) in ordinary
2-bit cells with their own four palette entries per cell; the fill between the round ends and the value-edit handle
are windows over the cells (rule 4).

## Hash v2

sha256 over: ASCII header `SILMA-OSD-PAGE v2 <orientation> <w> <h> 0 0\n` (w, h of the panel-frame crop), the 16
palette entries 0-15 as R G B (48 bytes), the crop pixel bytes row by row (the palette index as drawn, 0-63, or
0xFF). Lowercase hex. Only entries 0-15 enter the palette part: a pixel of entry 16-63 (2-bit row bit 6, 4-bit
blocks 1-3, blank or window colours above 15) is hashed by its index, its RGB is not covered. The style v2 pages
use entries 0-15 only (`style_palette.tsv` has 16 rows).
Pinned values: tests/host/test_osd_design.py (bench profile, variant A, version 0.3.0, orientations 0/90/180/270);
the emu2 OSD model renders the same pages from its own SRAM / register writes and gets the same eight hashes
(emu2 tests/test_osd_model.py PageV2BenchTest).
