# OSD block (RL6492)

The on-screen display draws text and filled boxes over the scaler output. Facts in Silma's own words. Table files: `sram_map.tsv`, `window_fields.tsv`, `row_cmd.tsv`, `char_cmd.tsv`,
`limits.tsv`. Write sets: `write_sets.md`. Page hash for the emulator model and the host preview: `page_hash.md`.
Font source (12 x 18 ASCII): `font_12x18.txt`. Register rows: `../chip/rl6492/regs.tsv` (names `OSD_*`, and the
`osd_*` fields of `COLOR_OVERLAY_CTRL`). Open points: `../open_facts.md` (ids `OF-OSD-*`).

## Access ports (0x0090-0x0094)

- The block has two address spaces behind one port: the OSD SRAM and the window-control registers. `OSD_PORT_WOPT`
  (0x0094) picks the space (bits 3:2: 0 = window control, 2 = SRAM) and the bytes a data write fills (bits 7:5:
  bit 5 = byte 0, bit 6 = byte 1, bit 7 = byte 2).
- Address: `OSD_PORT_ADDR_HI` (0x0090, bits 6:0 = address bits 14:8), then `OSD_PORT_ADDR_LO` (0x0091). The unit is
  one 3-byte word.
- Data: `OSD_PORT_DATA` (0x0092). Each write fills the next selected byte of the current word, in the order byte 0,
  byte 1, byte 2; after the last selected byte the address moves to the next word. With all three bytes selected a
  burst of 3 n bytes fills n words; with one byte selected each write fills that byte of the next word.
- reference build writes 0x0094 twice before an address (first the space, then the byte select); the order is not needed:
  one write of the whole byte gives the same value.
- `OSD_PORT_MISC` (0x0093): bit 7 double buffer for position writes (reset 1, reference build writes 0 at start), bit 5
  read-back select (SRAM read through the data port; not proven, OF-OSD-READBACK).

## SRAM map and base registers

- 10240 words of 3 bytes: a glyph in the last whole slot (words 10187-10222) draws, one that runs past word 10239
  gives another picture at every reading. Layout (reference build values in `sram_map.tsv`): row commands from word 0, one word per
  row and an end word; then the character map, one word per cell, row after row; then the font.
- Bases: map base 12 bits (`OSD_MAP_BASE_LO` = bits 7:0, `OSD_BASES` bits 7:4 = bits 11:8); font base 14 bits
  (`OSD_FONT_LOAD` bits 4:3 = bits 13:12, `OSD_FONT_BASE` = bits 11:4, `OSD_BASES` bits 3:0 = bits 3:0). The row
  base `OSD_ROW_BASE` and the second map copies `OSD_MAP2_BASE_*` are used in two-map mode (`OSD_FONT_MODE` bit 3);
  in one-map mode the row commands start at word 0. reference build: row base 0, map base 0x009, font base 0x129, copies
  0x009.
- Cell address: map_base + row x columns + column (the column count is the same for every row in the reference build layout;
  the hardware walks the row lengths, see OF-OSD-ROWLEN).
- Glyph address: font_base + 9 x glyph index for 1-bit 12 x 18 glyphs. [reference build uploads glyphs 0x135 and 0x136 at words 0xC06 and 0xC0F with font base 0x129, 0x129 + 9 x 0x135 = 0xC06]

## Formats

- Row command (`row_cmd.tsv`): byte 0 = 0x80 for a row, 0x00 ends the map; byte 1 = height - 1 (18 lines -> 0x11);
  byte 2 = characters in the row, 1 to 127.
- Character command, 1-bit glyph (`char_cmd.tsv`): byte 0 = 0x40 | width (12 -> 0x4C), plus 0x20 for glyphs
  256-511; byte 1 = glyph index bits 7:0; byte 2 = foreground index << 4 | background index.
- Window record (`window_fields.tsv`): 12 bytes = 4 words in the window-control space at 0x100 + 4 n (windows 0-9),
  0x200 + 4 n and 0x220 + 4 n (two groups of 8 more). Start and end corners are 12-bit pixel coordinates from the
  OSD origin; byte 10 bits 4:0 + byte 9 bit 5 = colour index; byte 11 bit 7 blend, bit 0 enable. Writing byte 2 of
  word 3 (byte 11) = 0 hides a window.
  reference build draws windows 0 and 1 (records 0x100 and 0x104): window 1 = (0, 0)-(144, 144) colour 4, window 0 = (144, 0)-(432, 144)
  colour 8, both blend 1; written in the order 0x104 then 0x100.
- 1-bit 12 x 18 glyph, plain path (decoder off: `OSD_FONT_LOAD` bits 1:0 = 0): 27 bytes = 9 words written with all
  bytes selected from the glyph address.
- Glyph bit order (OF-OSD-GLYPHBITS, NARROWED 2026-12-14): the SRAM order is row-linear, NOT the nibble-interleaved
  order of 1-bit glyph tables. Word k holds rows 2k and 2k+1 as one 24-bit value: row 2k in the first 12 bits, row
  2k+1 in the last 12 bits, leftmost pixel = most significant bit, bit set = foreground. Evidence: glyph tables
  hold row 2k in the high nibbles and row 2k+1 in the low nibbles of bytes 0, 1, 2 (letters render only that way);
  the reference loader feeds them through the MCU triple-byte helper (0xFF03-0xFF07) with only the
  input nibble reorder on, which turns that order into two plain 12-bit rows, and writes the result raw to font
  SRAM.
  The byte order of the 24-bit value inside the word is H1R (closed 2026-12-31: two mirrored 12 x 18 glyphs written over
  the plain path give the computed CRC of H1R, not that of H1). The two readings were:
  H1 (page hash v1): byte 0 = row 2k pixels 0-7, byte 1 high nibble = row 2k pixels 8-11,
  byte 1 low nibble = row 2k+1 pixels 0-3, byte 2 = row 2k+1 pixels 4-11 (the helper returns its last byte first).
  H1R: the same 24-bit value with bytes 0 and 2 swapped (byte 2 = row 2k pixels 0-7; the helper returns its first
  byte first). Ruled out: the table order (nibble-interleaved rows), column-major orders, least-significant-bit
  first. H1R is page hash v2.
- Decoder path (fact only; Silma uses the plain path first): `OSD_FONT_LOAD` bit 0 = 1 makes data-port bytes a
  compressed stream; the code table is in 0x3A0F-0x3A16 (16 four-bit code lengths); bit 1 = 1 passes raw glyph bytes
  through the decoder. reference build loads its fonts this way (0x3A0B = 0, table, 0x3A17 = 1, burst, 0x3A17 = 0).

## Global controls

- On / off: two switches. `OSD_POS_EN` bit 0 (0x3A02) runs the engine; after 0 -> 1 wait two display frames the
  first time; an engine that ran before was right at the next frame edge.
  `COLOR_OVERLAY_CTRL` bit 0 (0x006C) mixes the OSD plane into the output. Hide = 0x006C bit 0 = 0 (SRAM and
  registers kept); off = also 0x3A02 bit 0 = 0. Reset: both 0, so nothing shows.
- Position of the OSD origin: horizontal 12 bits (0x3A06 bits 3:2 = 11:10, 0x3A01 = 9:2, 0x3A02 bits 7:6 = 1:0) in
  steps of 4 pixels (0x3A06 bit 4 = 0) or 1 pixel (= 1); vertical 11 bits (0x3A00 = 10:3, 0x3A02 bits 5:3 = 2:0) in
  lines. reference build on the 2048 x 1536 panel: 0x3A06 = 00, 0x3A01 = 0x32, 0x3A00 = 0x57, 0x3A02 = 0x80 ->
  H = 202 (x 4 = 808 px), V = 696 lines: the 432 x 144 menu (36 x 8 cells) centred. [(2048 - 432) / 2 = 808, (1536 - 144) / 2 = 696]
- Fixed alignment offsets (reference build values, same in every reference build run): 0x3A2C = 0x04 (V), 0x3A2F = 0x50 (H),
  0x3A32 = 0x0A (window offset H 0xA, V 0), 0x3A1E = 0x00, 0x3A18 = 0x10. 0x3A2C moves the whole OSD down, one line
  a step: 4 = the 6 lines from the start of the display vertical sync to the window at 1:1 less the 2 lines of the
  sync, and Silma adds the shift of the window to it ("Position", `osd_shift`). What the others
  shift is OPEN (OF-OSD-OFFSETS); Silma copies them.
- Double size: `OSD_SIZE_BLEND` bit 1 = double width, bit 0 = double height, for the whole OSD. reference build writes 0.
  The origin moves with them ("Fields measured one by one").
- Rotation: `OSD_ROTATE` bits 7:6 rotate glyphs while they are loaded (0 none, 3 = 90, 2 = 270, 1 = 180), bit 2
  enables that load rotation, bit 0 draws the map rotated (90 / 270 only); 0x3A41 bit 2 / 1 remap map A / B,
  0x3A3E / 0x3A3F / 0x3A40 hold the row sizes for the remap. reference build: no rotation (0x3A0B = 0), 0x3A41 = 0x04,
  0x3A3E = 0x3A3F = 8, 0x3A40 = 0.
- Blending: transparency level 8 bits (0x006C bits 4:2 = 7:5, 0x008F bits 7:3 = 4:0), applied to the parts chosen
  by `OSD_SIZE_BLEND` bits 3:2 (0 none, 1 windows, 2 all, 3 windows and character backgrounds) and to windows with
  byte 11 bit 7. reference build: level 0, type 1, 0x3A09 = 0x60. Palette index 0 is clear in the background of a cell and in a
  blank cell, nowhere else ("Fields measured one by one").
- Palette: `OSD_LUT_ADDR` (0x006E) = 0x80 | index, three writes R, G, B to `OSD_LUT_DATA` (0x006F), then
  0x006E = 0x00. 64 entries; 1-bit characters use 0-15. reference build palette
  (16 entries, R G B): 00 000000, 01 FFFFFF, 02 001E78, 03 137713, 04 0044A6, 05 FFFF00, 06 606060, 07 FFC400,
  08 D0D0D0, 09 3A4650, 10 FF80FF, 11 FF0000, 12 137713, 13 E07807, 14 FAB428, 15 606060.

## Multi-bit glyphs

- Three glyph forms, picked per cell by character byte 0 bits 7:6: 01 = 1-bit (foreground / background), 10 = 2-bit
  (four colours), 11 = 4-bit (16 levels); 00 = blank cell. Rows can mix forms.
- Storage: a 2-bit glyph takes two 1-bit glyph slots, a 4-bit glyph four slots (a slot = 9 words for 12 x 18).
  Address: 2-bit glyph g at font_base + 18 x (g + offset2), 4-bit glyph g at font_base + 36 x (g + offset4).
  offset2 = 0x3A21 bit 1 : 0x3A22, offset4 = 0x3A21 bit 0 : 0x3A23 (9 bits each, in units of the glyph size). The
  index in byte 1 has 8 bits, so each multi-bit form reaches 256 glyphs from its offset.
  With 24 x 36 cells the units are 72 and 144 words. [every offset bit, both formats, both cell sizes; 12 x 18 x 2 / 24 = 18, 12 x 18 x 4 / 24 = 36] reference build sets offset2 = 0x0FF and writes no 2-bit or 4-bit
  cells (all map words it writes are 1-bit cells or row commands). [scan of the map bursts]
- Pixel packing of 2-bit glyphs (24 x 36 cells): four 12 x 18 sub-glyphs of 18 words, top-left, top-right,
  bottom-left, bottom-right; in each the bit plane of level bit 0 (9 words), then of level bit 1 (9 words); plane
  word k = sub-glyph rows 2k and 2k + 1, V = byte 2 << 16 | byte 1 << 8 | byte 0, row 2k = V bits 23:12, leftmost
  pixel = MSB (H1R). [D CRC against blank-cell pictures] 4-bit glyphs
  follow the same rule with four planes a sub-glyph, level bit 0 first: 4 x 4 x 9 = 144 words; 1-bit glyphs with one: 4 x
  9 = 36 words.
- Blank cells draw their width only from 6 px (a 1-5 px blank followed by a cell, or 1-3 px at the row end, gives
  another picture; width 0 is not empty), rows their height only from 2 lines; a blank of colour 0 is clear.
 (OF-OSD-BLANKMIN)
- A 2-bit 24 x 36 cell in a row taller than 36 lines splits at mid height: glyph rows 0-17 at the row top, glyph
  rows 18-35 from line h / 2, the level-0 colour between and below. Tile rows are one cell high. (OF-OSD-TALLROW)
- 2-bit colours, from the character command (`char_cmd.tsv` rows `2bit_*`): colour 0 = byte 0 bit 5 : byte 0 bit 0 :
  byte 2 bits 7:6, colour 1 = byte 0 bit 4 : byte 2 bits 2:0, colour 2 = byte 0 bit 4 : byte 2 bits 5:3, colour 3 =
  byte 0 bit 5 : byte 0 bits 3:1. So each cell picks four palette entries 0-15, where colours 0 and 3 share bit 3 and
  colours 1 and 2 share bit 3; row command byte 0 bit 6 moves the whole row to entries 16-31.
- 4-bit levels: pixel level v shows palette entry 16 x s + v, where s is the 2-bit block select of v's quarter in
  byte 2 (bits 1:0 for levels 0-3 ... bits 7:6 for 12-15); byte 0 bits 5:0 = a background index 0-63 that the
  background takes when 0x3A07 bit 2 = 1 (bit 2 = 0: the background comes through the byte 2 path, i.e. level 0's
  entry; the index then only says whether level 0 is clear: 0, 16 and 32 clear, 1 and 45 drawn). The background is level 0.
 With bit 2 = 1 level 0 shows the entry of bits 3:0 alone, 0 = clear.
- Anti-aliased text: possible with both forms by palette ramps, not by a blend unit. 2-bit: per cell choose bg, two
  in-between shades and fg (4 levels, any entries 0-15 with the shared-bit rule) - so the same glyphs work on any
  background, the ramp is chosen per cell. 4-bit: 16 levels; the ramp lives in the palette (entries 16 s + v), so
  one ramp per background colour and per 16-entry block; at most four ramps of 16 (64 entries), fewer if windows
  and accents need entries. [from the colour fields above] The levels do NOT mix with the video; over video they
  are opaque unless the blend settings below apply.

## Text from single letters

BL-324 (2026-12-23). The flash does not hold the tiles of the texts: it holds each letter once per text size and each
text as letter numbers. A tile of a text is put together when a page program or a state change list
uploads it, so a new page costs about 1 byte per letter of its texts in place of up to 216 bytes per tile.

- Source: `glyphs_p97_2048x1536_A.txt` (tools/osd_mockup.py `glyphs`: the letters rendered like the tiles, at the same whole
  pixels) and the pen advances of `font_inter_metrics.tsv`. The tile file `tiles_p97_2048x1536_A.txt` stays the reference:
  tools/gen_osd_page.py (TextStore) puts every text tile of the stream together from its letters and refuses a
  difference of one pixel, so the page hashes do not depend on how a text is stored.
- Records (ip/osd/osd_letters.c, code bank 3): a letter = byte columns, rows, first row in the cell, columns the pen goes on, first column from the pen, then per byte
  column its rows of bit plane 0 and of plane 1, each packed by itself since 2026-12-27 (BL-554): tokens of a kind (two
  bits) and a row count (six bits), 0x00 rows without ink, 0x40 that many bytes follow, 0x80 one byte for all the rows,
  until the letter's rows are full (gen_osd_page.py pack_glyph_col takes the shortest mix); a text = first column of the pen, letter count, then one byte per letter,
  a space too: its number, bit 7 set where the rounded pen went on by one column more than the whole columns of the letter
  before. So the letters stand where the drawing tool puts them: added up from 8.8 fixed point advances some would land one
  pixel off. [two bytes a letter until 2026-12-29]
- Stream: a tile that is a piece of a text comes from the sink TEXT (TEXT_TURN on the 180 page): entries of two bytes,
  text number and first piece << 3 | pieces - 1. Text 0 is empty and never named, so an entry never starts with a zero
  byte. The other tiles (slider ends, digits, clear tiles) stay in the tile pool.
- Player: ip/osd/osd_text.c `osd_text_tile` ORs the letters of one tile into the player's tile buffer (a pixel that two letters ink gets the bits of
  both; it happens at some text sizes of a made panel, never in the drawn tiles) and writes the 216 bytes to the port. A text tile is a
  page step of its own (driver.tsv `text_step_us`); a load repeats its steps for `load_pass_ms` of each handler call,
  less when the services before it took more than `load_late_ms` of the pass.
  emu2's m1check pl loads every page at the four orientations and holds each pass to 5 ms. Each main loop pass
  between two calls costs 1 to 2.5 ms more on the board (the poll of the USB-C input, the HDMI look, their code read from the flash again):
  with one step a pass the front page took 254 ms to load in a USB-C image, 206 ms with the steps of 3 ms. A page loads in 0.5-0.9 of the time of the stored tiles (emu2
  2026-12-23, all pages at 0 / 90 / 180 / 270: picture page 362 to 213 ms at 0, 466 to 264 ms at 180); the
  packed letters take 5 % more (picture page 206 to 218 ms at 0, emu2 2026-12-27). On the board every shown window of the pages info,
  picture, quick and audio at 0 / 90 / 180 / 270 has the display CRC of the image with unpacked letters.
- Fit (tools/gen_osd_page.py 2026-12-23: stream, letters and texts, B used of B the pool banks and the bank 2
  part may take): one input 45144 of 90784 (79422 before), DP 46090 of 90784 (81908), with the page Audio 50973 of
  86240 (87277). The letters and texts are 11.3-11.5 KB of it (84 / 85 letters, 73 / 76 / 79 texts).
  With the packed letters (2026-12-27) they are 8.8 KB.

## Bottom line

BL-602 (2026-12-29), STYLE.md "Bottom line". Every text of it is made on the chip from letters, so a text costs less than a byte
a letter and no tile. A page never waits for it: it comes later, on the shown page.

- Slots: the first N glyph slots of a menu page are the line's alone, N = the cells of the page's widest text (22-25 on the
  bench panel; tools/osd_design.py LINE_TILE, page_line). In every page program and state list the map cells of the line are
  clear blanks (gen_osd_page.py pack_cell). Clear colours are not enough: the levels 1-3 of a glyph draw entry 0 ("Clear" under
  "More of the fields"), and the slots hold anything, first the old page's memory, then the text that is being made
  [seen by the D CRC in the bench run 20261229T180549].
- Tables, ip/osd/osd_linetab.c (generated, layout in ip/osd/osd_tiles.h `osd_line`): one record per page with a line, in it one per
  menu row: its text, whether its choices have texts of their own, the place of the line on its compact card. The
  number of the page's record is in the flags byte of the page program (OSD_PG_FLAG_LINE_SHIFT). A text is a count and its letters
  as codes; a code above the letters stands for a pair of codes that comes often. The pen goes on by whole columns
  (`line_step`), so a text needs no note of its roundings.
- When (svc/svc_osd.c enum osd_ln): the viewer rests on a row, or on a choice in its change state, for 250 ms. Then
  ip/osd/osd_line.c makes the tiles, one per event, into the slots nobody sees; when all are there the cells become
  glyphs right after a frame edge, three bytes a cell. The cursor, a choice with another text, another state of the page or
  the menu's end drop what is being made and take the line off the same way. A walk through the rows costs nothing.
- The tile on a shown page: the bytes go out slowly enough for the running engine ("Lost writes"), and at 90 / 270 the tile is
  written in the form the font library has after its turn ("Turned glyphs"): no turn, no hidden page.
- The state of the line lives in the section entries of the page directory, free once the program has played
  (ip/osd/osd_line.h): the release DP image has no other XDATA.
- Where the code and its tables are: spec/build/modules.tsv. The two always share a bank; the letters and the tile code are in bank 3.
- So the state of a changed row has empty section lists and one record serves every row (OSD_PG_EDIT_ANY).
- Compact card: the line stands in the first row of text under the item, the hidden row there and the line's own row change
  places. At 0 / 180 the hidden rows right behind it give up as many blanks as the line has cells more, so the words of
  every other row stay where they are and the cards share their sections (gen_osd_page.py words_stay); at 90 / 270 every map row has
  the same count of words anyway.
- The card of Colour mode holds the tiles of all its names: it may use the words behind the page's last tile for them.

## Map words in the stream

BL-511 (2026-12-25). A map image and the row changes of a state list hold cell words of 3 bytes; the cells of a row repeat
their colours. A section of whole words is therefore stored in the shorter of two forms (tools/gen_osd_page.py
`pack_sec`): as it is, or with each word XORed with the word before it (the first with 0), sink `SRAM_MAP`; then the zero
runs are packed as always. The player undoes the XOR byte by byte (ip/osd/osd.c `sink_put`). The generator also joins two
runs of a list over a gap of unchanged words where that takes less room than a section entry (`join_runs`), but never
over a cell the player draws itself. A section entry is 7 bytes: sink and code bank share one.

## Large and proportional cells

- Cell sizes: 12 x 18 (default) and 24 x 36 (0x3A43 bit 6 = 1; then character byte 0 width = 24 and the row
  height 36; the multi-bit offsets count in 24 x 36 glyphs). Words per glyph: `limits.tsv`. 24 x 36 mode holds for
  1-bit, 2-bit and 4-bit cells alike.
- Row height 1-64 lines per row (row byte 1); lines below the glyph show the cell background, so a row can be taller
  than its glyphs (line spacing).
- Cell widths: a 1-bit cell carries its own width (byte 0 bits 4:0; widths 3-12 known to work in 12 x 18
  mode). A narrower cell crops the glyph; 0x3A02 bits 2:1 pick the cropped side (0 = both sides, 1 = keep left,
  2 = keep right). This is proportional text for 1-bit fonts. 2-bit and 4-bit cells have no width field: fixed 12
  (24) pixels. Blank cells (form 00) have any width 1-255 pixels and a colour 0-63 - padding and exact horizontal
  placement without glyph memory. The sides 1 and 2 are not measured.
- Proportional anti-aliased text therefore needs build-time strips: the font tool renders a whole label (kerning,
  hinting) as one bitmap and cuts it into 12-pixel 2-bit / 4-bit tiles; each label costs its own tiles. 1-bit
  proportional strings can be built the same way at run time (glyphs made from a whole string).
- Scale factors: double width and double height (0x3A0A bits 1:0) repeat each OSD pixel twice, for the whole OSD.
  One row alone: row command byte 0 bit 0 = double height, bit 1 = double width.
 No other scale: 0x3A43 bits 5:2, a font scale-up of 1.5-3.0 in a sibling chip, change nothing here
  (OF-OSD-SCALE).
- Glyph heights the hardware can show: 18, 36 (24 x 36 mode), 36 and 72 with double height. Text sizes in between
  come from the font tool drawing a smaller face inside the cell, not from the chip.
- Portrait (rotation): see "Rotation" below; in short two ways. (a) Hardware: glyph rotation during load (0x3A0B bits 7:6 + bit 2, proven only on
  the decoder path) and map rotation 0x3A0B bit 0 with the remap rows 0x3A3E-0x3A41; windows have a rotation
  enable in their extended words (location open). (b) Build time: the font tool rotates glyphs and the generator
  writes the map transposed; 1-bit cells then become 18 wide x 12 high (width field and row height allow it), but
  2-bit / 4-bit cells stay 12 wide, so rotated multi-bit text must be cut into 12 x 18 tiles from a rotated strip.
  Both ways: OF-OSD-ROTATE.

### SRAM budget (10240 words)

One-map layout: map words = R + 1 + R x C (R rows of C cells, one row command each plus the end word); the rest is
font. Glyphs that fit in the rest (also bounded by the index range: 512 for 1-bit, 256 per offset for 2-bit / 4-bit):

| grid C x R | map words | free | 1b 12x18 (9) | 2b 12x18 (18) | 4b 12x18 (36) | 1b 24x36 (36) | 2b 24x36 (72) | 4b 24x36 (144) |
|---|---|---|---|---|---|---|---|---|
| 24 x 8 | 201 | 10039 | 1115 | 557 | 278 | 278 | 139 | 69 |
| 32 x 12 | 397 | 9843 | 1093 | 546 | 273 | 273 | 136 | 68 |
| 48 x 16 | 785 | 9455 | 1050 | 525 | 262 | 262 | 131 | 65 |

Printable ASCII (95 glyphs) costs 855 / 1710 / 3420 words (1-, 2-, 4-bit 12 x 18), 3420 / 6840 / 13680 words
(24 x 36). A full 4-bit 24 x 36 ASCII set does NOT fit; 2-bit 24 x 36 fits with ~3000 words left for the map and
label strips. [from limits.tsv: free = 10240 - (R + 1 + R x C), glyphs = floor(free / words per glyph)]
A generator must count map + all glyphs + label strips and fail the build when the sum exceeds 10240.

## Window corners and blending

- Windows: 10 main windows (records 0x100 + 4 n) and two groups of 8 (0x200, 0x220); each has more settings in
  extended words of the window-control space (0x150-0x2EC).
- Rounded corners: only windows 0, 5 and the 16 windows of the 0x200 / 0x220 groups. Per window: on, four corner
  enables, size 8, 16 or 32 pixels (`window_fields.tsv` rows `round_*`). The corner shape is one profile per size
  for all windows: 8 values of 3 bits (0x3A60-0x3A63, two per byte, low nibble first), 16 of 4 bits (0x3A64-0x3A6B),
  32 of 5 bits (0x3A6C-0x3A8B, one per byte); one value per corner line. A profile of value = line index gives
  a straight 45-degree cut; a circular profile is the designer's table. A value v cuts size - 1 - v pixels on
  its line (the kept pixels of the corner square - 1); bits 6 / 4 / 5 / 3 = top-left / top-right / bottom-left /
  bottom-right; a rounded window must be at least 2 x size high (size 32 under 64 lines also cuts the lines below
  its corner; the generator refuses it, width too). (OF-OSD-ROUND) Corners are a hard cut (no anti-aliasing). The 16 group windows
  use the same profiles.
- Shadow / border / 3D button / gradient: fields in the window record (`window_fields.tsv`); pictures in
  "Fields measured one by one".
- Window colour: 6-bit index (0-63).
- Priority: characters draw over windows; windows 2, 3, 4, 8, 9 can each be put over the characters (0x3A08 bit 7,
  0x3A07 bit 0, 0x3A07 bit 1, 0x3A08 bit 5, 0x3A08 bit 6). [for 2, 8, 9; for 3, 4] See "Windows over the characters".
- Blending (mix of OSD and video): one global level of 8 bits (0x006C bits 4:2 = level bits 7:5, 0x008F bits 7:3 =
  bits 4:0), so 256 steps; reference build runs with level 0 and its windows visible, so level 0 = opaque OSD. What blends: 0x3A0A bits 3:2 (0 nothing, 1 windows with record byte 11
  bit 7, 2 everything, 3 windows and character backgrounds). Bench (2026-12-15): the level L
  is the video's weight in 256ths, out = osd + floor((video - osd) x L / 256); type 1 leaves cells opaque
  at any level and mixes only blend-bit windows; type 3 mixes the cell backgrounds too; type 2 mixes whole cells too; a window without the blend bit never
  mixes. Silma: type 1, blend bit on the panel-colour windows; while the whole OSD fades (type 2) the pill, bar and
  handle windows have it too. (OF-OSD-ALPHA)
- One-colour blending: 0x3A09 bit 7 = 1 blends the palette entry 0x3A08 bits 3:2 : 0x3A09 bits 3:0 (6 bits) wherever it
  shows, in windows without the blend bit and in cells, at every transparency type, type 0 too; what the type blends
  goes on blending. With type 0 it gives a dark semi-transparent panel (its colour) with fully opaque text and accents
  in other entries. 0x3A08 bit 4 is not an enable but the colour match width: 0 = a cell colour matches on bits 3:0
  only, 1 = on bits 5:4 too; at entries 0-15 it changes nothing.
  Not used by Silma (reference build keeps it off): a blend-bit window mixed the same
  with 0x3A09 bit 7 on or off.
- Window 6 region can switch blending off or on for foreground / background inside it (0x3A21 bit 6, bits 3:2);
  window 7 can mask a region (0x3A21 bits 5:4, 0x3A07 bit 3). Window 7's special function is 0x3A09
  bits 6:5: 0 off, 1 blending type 3, 2 only the OSD inside the box of window 7 shows, 3 the OSD is clear inside it;
  reference build
  writes 3 with window 7 unused; Silma never writes it (regs.tsv P3A.09.win7_fn).
- So a modern "dark glass" panel is possible: one rounded window in a 6-bit colour, blended either as a
  window (type 1) or as the single blended palette entry, at the global level; text levels stay opaque. A single blend level serves every part of the
  OSD (alpha is never per window). Level 255 = almost only video (1/256 of the OSD stays); opaque is level 0.

## Fields measured one by one (BL-184)

Evidence id **** (2026-12-28): two bench runs on the RTD2556VD board with a DEBUG image whose OSD code is that of
main a36446e9. Each scene writes records, map words, glyphs and registers over the port with the DEBUG poke and
reads the display CRC (D CRC) of the still picture; a painter of our own computes the CRC of the picture the field
should give. "Computed" below means the two are equal; "solved" means that of all the pictures of a family tried only the one named
gives the CRC read. Every reading had one value, except the glyph past the end of the SRAM. The fields were first
learned from private material (the tags stay beside this id); this run checks them, it does not find them anew.

- Windows (computed): start and end 0-2047 bit by bit, ends exclusive; from 2048 on the box is cut at the panel's edge; colour
  6 bits; the 16 windows of the two groups at 0x200 + 4 k and 0x220 + 4 k with their corner words, sizes and corner bits. Order
  (solved, six boxes over each other), top first: window 9, group 0x220 from 7 down to 0, group 0x200 from 7 down to 0,
  window 3. Characters are over the groups.
- Shadow, button, border (solved, then computed for sizes 1-8): with `button` = 1 the frame is `sb_width` + 1 pixels
  wide and `sb_height` + 1 lines high, 1 at value 0. With w and h of that size and the record's box (x0, y0)-(x1, y1), the figure
  always fills (x0, y0)-(x1 + w, y1 + h). Type 0: box at the start, shadow w right and h down. Type 1: shadow left and below;
  2: right and above; 3: left and above; in 1-3 the box moves by w and / or h, so that the figure stays in the same place.
  Types 6 and 7: a frame of the border colour, the window colour in (x0 + w, y0 + h)-(x1, y1). Type 4: the same frame, left
  and top in the shadow colour, right and bottom in the border colour; at the top right and bottom left the line j of the corner
  has w - j pixels of the shadow colour first. Type 5: left and bottom in the shadow colour, top and right in the border
  colour, the diagonal through the other two corners. For frames higher than wide, types 4 and 5 draw something else (open).
  With `button` = 0 but type and sizes written the picture is not the plain window (open): write them as 0.
- Gradient (solved from single pixels): it acts on windows 0 and 5-9 and does nothing on windows 1-4. Byte 2 = 0x0F with level
  3 takes 12 from R, G and B every 8 pixels to the right and stops at 0. `grad_mode` bit 2 alone changes the picture of
  window 4 (open).
- Third run (2026-12-31, a probe image whose DEBUG poke reaches 0x3A07, 0x3A0C-0E, 0x3A17-19, 0x3A21-23, 0x3A33 and
  0x3A43; 195 scenes):
  - Gradient of window 5 (81 single pixels solved): byte 2 bits 2, 1, 0 let R, G, B change; every step makes the colour darker
    by `grad_level` (0 counts as 8) down to 0; a step is 1 pixel with byte 2 bits 4:3 = 0 and 2 pixels with 1, so 0x0F with
    level 3 takes 12 every 8 pixels. `gradient_dir` = 1 does the same line by line. `grad_mode` bit 0 leaves the colour as it is,
    bit 2 gives other colours, bits 1, 3 and 4 change nothing.
  - Map base bits 0-11, font base bits 0-13, both glyph offsets bits 0-8 (computed, each bit alone); 0x3A19 changes nothing with
    one map.
  - 12 x 18 cells: 1-bit, 2-bit and 4-bit glyphs are packed as one sub-glyph of a 24 x 36 cell (computed). A 1-bit cell of
    3, 5, 8 or 11 px leaves out ceil((12 - n) / 2) columns at the left; 13 and 31 px show the background past column 12.
    Open: widths 16 and 24. In a row of 19 or 24 lines the background follows below the glyph; 36 and 40 lines draw something
    else (open).
  - Windows 3 and 4 over the characters: 0x3A07 bit 0 and bit 1 (computed).
  - Blank cells with 0x3A33 bit 5 = 1 use bits 3:0 of their colour; bits 4:0 of that register change nothing (computed).
  - 180 degrees by hardware: 0x3A18 bits 7:6 alone change nothing; with 0x3A41 = 0x2F the row of cells is neither
    turned nor mirrored at its own place, nor 1, 2, 18 or 36 lines lower (other places not tried).
- Rows and cells: 255 rows, the end word, heights 2-64 (computed); height is 6 bits, the character count 7 bits: 128 cells
  draw none, 129 one, 192 as 64 (solved). Blank cells 6-255 px in all 63 colours (computed).
- 1-bit cells of 24 x 36 (computed at eleven widths from 4 to 31): the glyph is four 12 x 18 sub-glyphs of 9 words, as a 2-bit plane; index bit
  8 works. A cell of width n shows the left half in its first n // 2 pixels and the right half in the rest. Under 24, the same count of columns,
  ceil((12 - n // 2) / 2), is left out at the left of each half; over 24, the pixels past a half's 12 columns show the background.
- 4-bit cells of 24 x 36 (computed): packing in "Multi-bit glyphs".
- Clear (solved): the background of a cell is clear when its entry is 0: the 1-bit background, level 0 of a 2-bit cell, level 0
  of a 4-bit cell. A 2-bit cell looks only at the low three bits there: entry 8 (and 24 in a row with `pal16`) as colour 0
  is clear too, so `gen_osd_page.py` refuses it. Entry 0 as the foreground or at the levels 1-3 is drawn as entry 0.
- Transparency types at level 128 (solved, over white): 0 nothing; 1 windows with the blend bit; 2 those and all of the
  1-bit, 2-bit, 4-bit and blank cells; 3 those, the 1-bit background, level 0 of the 2-bit cell and the blank cell, not the levels
  1-15 of the 4-bit cell. A window without the blend bit never mixes.
- One-colour blending and window 7 (solved): "Window corners and blending".
- Window offset 0x3A32 (solved): one pixel or line a step, only the windows move.
- Double size (solved): every pixel twice; the origin moves as well: a page at (52, 50) stood at x = 200 with double width and at
  y = 106 with double height.

## Windows over the characters

- Windows 2, 8 and 9 with their priority bit set (regs.tsv `win2_over`, `win8_over`, `win9_over`) are drawn over the
  characters, at 0, 90, 180 and 270 (windows are placed by software at every orientation); without it under them.
  Over each other the higher number is on top (9 over 8, 9 over 2). A box is exact to the pixel, one column too: a
  fill drawn by a window gives the same D CRC as the same fill drawn by characters.
  Windows 3 and 4 do the same with 0x3A07 bit 0 and bit 1. (closes OF-OSD-WINPRIO)
- Whole-OSD fades (type 2): a window without the record blend bit stays opaque at every level, with it it fades like a
  character: the bar window at level 128 = the character fill at level 128. So `osd_blend`
  sets the bit (record byte 11) of the pill, the shown bars and the handle while the whole OSD fades and clears it at
  rest, where they are opaque on the see-through card. Before this the pill stood opaque in every fade. While a page
  program or a state list plays, the port is the player's: its last step writes the bits.
- Use: the fill of a slider and the value-edit handle (STYLE.md "Sliders"). `ip/osd/osd_bar.c` (code bank 5, DEBUG without DP
  bank 6; it reads the stream through osd_tile_read) draws them from the bar records of the page stream; no section list holds a bar or the handle. A step
  writes the record but its word 0 (shadow, border, gradient), which the page program wrote as zero.
- A window without a box must be OFF (record byte 11 = 0). With its enable bit on the chip draws an empty box too: one
  that is all zero, and at another place one with the end equal to the start in x, in y or in both, for windows 5 and 8,
  at 0 / 90 / 270. At 90 / 270 the all-zero box of window 5 without corner bits gives
  the same D CRC as the box from (0, 0) to (4095, 4095): everything below and right of the card's corner.
  So `osd_windows_blend()` writes the pill's byte only while the page shows a pill, and a fill of no more than its
  round end switches its window off. Before this the signal card and the quick card stood on a stretched background, and
  a slider at its least value drew one. Host tests: test_osd_player.c test_pill_off, test_empty_off.

## Fade timing

- The blend level, the transparency type and the overlay enable (0x006C, 0x008F, 0x3A0A) take effect at once, also
  in the middle of a frame: a level written while the active region is scanned shows one frame mixed from the old
  and the new level (D CRC outside both static values, 0-2 such frames per fade with writes at 16 ms timer ticks).
 No double buffer of these registers is known.
- So every fade write (level, type, overlay on / off) is made in the vertical blank: right after the display enable
  stop event, the end of the display active region (P00.05 bit 4, write 1 to clear; the interrupt enable bit 5 stays
  0, polled). The blank lasts the
  display V total minus the active height: 9 lines at N30 (dv_total_fs 1545 - 1536, about 190 us at 46.35 kHz)
  [spec/video/disp_plan.tsv]; the lines above the OSD box add to it. A write of the five registers of a
  step takes some tens of microseconds, so it ends inside the blank.
- The event is not an interrupt source (INT0 belongs to the receiver, spec/chip/rl6492/irq.tsv), and one frame (16.7 ms at
  60 Hz, 33.3 ms at 30 Hz) is far above the 5 ms handler limit. svc_osd therefore predicts the edge: the frame period
  comes from the input timing (frame sync: display frame = input frame), else from the panel's free-run rate
  (driver.tsv fade_freerun_us). Every write follows a busy wait that saw the event: the wait clears the flag,
  then polls it until fade_edge_wait_ms after the start of the main-loop pass, so an edge it sees is at most a poll
  old, and services that ran earlier in the pass shorten the wait, not the pass bound (../../docs/event_path.md
  section 8). A predicted edge comes 3.5 ms after the start of its pass at most, so its wait is never cut. A fade starts with
  such a wait in each pass until one sees an edge (the search; most of the time is waited, so the first edge
  comes in one or two frames); that edge takes the first level at once and gives the phase. From
  then on the timer is set fade_edge_guard_ms before the next predicted edge for the next wait; it fires one tick after
  its ms (kernel/k.h), so the pass begins fade_edge_guard_ms - 1 = 2 ms before that edge, also for a first edge just
  the guard away: with the timer a ms later there, 9 of 16 missed edges were such ones, a USB-C pass or an HDMI event
  of 1 ms before the wait was enough. Other services run first
  in that pass: with a guard of 2 ms, 106 of 638 waits at N30 began in the ms of the edge itself, and 23 of those missed
  it, so about one page change in 20 came 33 ms or more late; none of the 532 waits that began a ms earlier did.
  A wait that sees
  no edge leaves the level as it is (a held frame, never a torn one). After one missed predicted edge the next
  frame's edge is predicted from the same last one, so it costs one frame; the search, which took five windows and more
  there (a page up to 105 ms after it was ready, now 69), starts after a second one missed in a row (the frames moved). A polled
  flag alone does not give the phase: it is up to a pass old (the timer of a 1 ms poll fires 1-2 ms late, plus
  the other services of the pass), and a phase that late put the predicted window after the edge
  [with 1 ms polls 8 of 30 fades found no usable edge in fade_seek_max_ms and jumped to their end state; about one step in five waited a frame longer]. A fade that finds no edge (no
  display frames) ends at once after fade_seek_max_ms (a display under 20 Hz, two frames over 100 ms, may
  show the end state without a fade). The period is kept in 1/32 ms, rounded (60 Hz: 533 = 16656 us, 30 Hz:
  1067 = 33344 us); the error, under 16 us a frame, stays inside the guard over the 60 frames of the longest sum
  below. A fade that begins less than fade_predict_ms after the last edge a fade saw (the display frames run on
  meanwhile) predicts its first edge from that one as it does its later edges, and searches only when two waits
  in a row miss or the edge is older. So that it is never older on a shown page, the service looks at one edge every
  fade_keep_ms while nothing moves there (one wait of about 3 ms, no write); a missed one is tried again in the next
  frame until fade_predict_ms. Without display frames the looks end and the next key searches. Before this a key after
  more than 1 s of rest (a viewer who reads the page) searched, and 28 of 280 page changes came a frame or more late,
  now 1. A page that opens over the picture still searches. The step written at an edge is the one
  the time since the first write has reached (style.tsv
  fade_step_ms), so a frame longer than a step skips steps and a fade keeps its length. A key press during a fade writes
  the end state at once, outside this timing (USER Amendment 17: no queued animations).
- The brightness ramp of the backlight (../backlight.md "Brightness ramp") takes its steps from the same edges and
  the same timer: at the edges of a fade, else with edge waits of its own (predicted from the last edge seen, or
  searched). The step (2 ms) runs in the main loop pass after the edge, so the edge's handler stays under 5 ms. Its steps follow the time, so one after a wait without an edge is right too.
- The slider glide (next section) takes its steps from the same edges, before the ramp's, but not during a fade.
- Proof at N30 and N60 (2048x1536 at 30 and 60 Hz), 30 fades in each mode (fade-in and fade-out at the style's
  step, at 40 ms steps and at slow steps, each five times): every D CRC read is the CRC of a fade level, of the
  page or of the video, the levels come in order and every fade ends at the static page or video CRC; no frame
  mixed from two levels and no fade without levels. A read that takes the first bytes of one level and the rest
  of the next is one CRC read across the CRC register update, not a frame (it never repeats).
- The same proof at N30 with the wait counted from the start of the pass: 84 fade-throughs (value edit, compact card,
  menu opened over a page) and 96 cursor moves, no mixed frame and no fade without levels. N60 not repeated.

## Input gap (osd3 p5f)

- An input that goes away while a page is shown turns the overlay enable (0x006C bit 0) off: the chip does it, with the
  trip of the armed display watchdog (0x000C = 0xAE, `../chip/rl6492/seq/disp_fsync.tsv` step 31). No write of Silma does: the
  engine, the SRAM, the bases and the blend keep their values, and without the repair below the picture came back
  without the menu while svc_osd counted it as shown.
- Not the cause: the forced background alone (0x0028 bit 5), and the free run with the
  background forced that svc_disp writes at every park: with the watchdog byte left 0 the bit stays on over 3 of 3
  gaps of 0.5 s, with 0xAE it is off in the first read after the source goes. An overlay turned on during the gap
  stays on, over the black and the returned picture.
- svc_disp therefore posts EV_OSD_PARK with every park (after the watchdog is off, so no trip follows before the next
  show), and svc_osd writes the enable again a few passes later when a page is shown. The menu stays up over the black
  and over the picture that returns. A hidden page stays hidden, and a fade-in before its first step turns the
  overlay on itself, at its own level.
- Proof: tests/host/test_svc_osd.c test_park, test_svc_disp.c test_trip / test_glitch. Board at N30 with the menu open:
  after gaps of 0.2 / 0.5 / 1 / 5 s the D CRC is the menu's again, 4 of 4 (before: 0 of 4), and the enable reads on
  all through three gaps of 0.5 s. At N60, where the receiver has short gaps of its own, 44 of 44 cursor moves and 32
  of 32 slider glides without a gap during them show the menu, no mixed frame.

## Rotation

Use case: the panel is mounted at 0 / 90 / 180 / 270 degrees and the source already sends a rotated picture, so only
the OSD turns. Three hardware mechanisms and one software way exist.

- Auto rotation (the hardware way for 90 and 270): `0x3A41` bit 0 on, bits 5:4 direction (1 = clockwise, 0 =
  counter-clockwise; the reference names 1 "90"), bit 3 = turn the whole font library in place in SRAM (the hardware
  clears bit 3 when done; it runs only while the OSD engine runs; poll once per frame, up to 100 frames), bit 2 / bit 1
  = remap map A / B. Row totals for the remap: 0x3A3E (rows), 0x3A3F (map A rows), 0x3A40 (map B rows).
  - The remap walks the map as a GRID: every map row must hold the same count of one-cell words. Map row r becomes a
    panel column as wide as its row height, word c of each row a panel band as high as the cell width (24 for 24 x
    36 cells). CW: row 0 at the panel right, word 0 at the top; CCW: row 0 at the left, word 0 at the bottom. A full
    cell clear blank draws nothing in its band, a coloured one fills it. The walk covers the row total of 0x3A3E,
    read live every frame (0 = nothing drawn). A blank in map row 0 makes a band as high as its width, and word k of
    every row is drawn in band k, so the band heights look taken from row 0; an all-zero map word, in any row, moves
    or drops the words around it (at CCW it is a band of about 60 px on top). So: every word one cell wide, no zero
    words. [R7-R10]
  - Every walked map row must be at least 10 lines high: with a single walked row of 2 lines, or with the rows
    below the item at 2, 3, 4, 6, 8 or 9 lines, the characters of the page do not draw right (at 2, 4 and 8 lines none
    draws; windows do draw); 10 to 14, 16, 17 and 20 lines draw right. The walk ends at the row total: with
    0x3A3E = n only map rows 0 .. n - 1 draw and the rows behind them, of any height, change nothing. At CW the last
    walked row starts at the plane's left edge, so a smaller total moves the page there. Measured at 270; 90 is
    assumed the same.
  - Place at 90 / 270: cells and windows sit one panel pixel further right than the position registers say at 0 / 180
    (window offset 0x3A32 = 11 against 10).
  - Glyphs are uploaded upright and turned once by bit 3 after the upload, engine on: a 24 x 36 glyph pixel (gx, gy)
    then shows at (35 - gy, gx) of its 36 x 24 cell at CW. Upright glyphs under the remap without the turn draw
    scrambled.
  - Silma: 90 turns the viewer top to the panel left (the generator's `turn_window`, `osd_design.view_to_panel`), so
    Silma's 90 = CCW and 270 = CW (the reference's names are the other way round). `osd_orientation()` writes
    0x3A0B = 0x01, the totals (rows, rows, 0) and 0x3A41 = remap A + auto rotation + direction; the build turns the
    library after the upload (`osd_font_turn()`, svc_osd phase TURN) and shows the page when bit 3 reads 0. Every
    build uploads upright tiles again; 0 / 180 write the totals 0 and 0x3A41 = remap A.
  - Turned glyphs: a 24 x 36 glyph in the library after the turn, so also one written there on a turned page. The eight units of
    9 words stay (upper left, upper right, lower left, lower right sub-glyph, of each the low then the high bit plane), but a
    unit is one run of bits, the most significant bit of a word first (bit 7 of byte 2, the last one to the port, as in an
    upright glyph): 12 rows of 18 pixels. At 90 row k = pixel column
    11 - k of the upright sub-glyph, top to bottom. At 270 it is the same for the tile upside down, its sub-glyphs
    from the last to the first. 141 bits at 90 and 77 at 270, each found by the D CRC of one lit pixel.
  - After an engine stop the turn has to wait for a display frame edge: with the engine stopped for a state list
    (the "Lost writes" rule) and started again, a turn 0 or 3 ms after the start left glyphs of the list wrong in
    30 of 30 state changes, 25 ms after it in 4 of 30, 40 ms after it (more than one frame at 30 Hz) in 0 of 60, and
    with the engine never stopped in 0 of 30. A longer wait before the stop changed nothing. So svc_osd waits for
    the display V sync flag (`scaler_frame_seen()`, at most `fade_seek_max_ms`) between the start and the turn, after
    a list and after a build that stopped the engine (no built page was wrong without it; the wait is there because
    the cause is the same).
  - Turn back: 0x3A0B = 0 (map turn off), then 0x3A41 = the SAME direction bits + bit 3, auto rotation and remap off,
    gives every turned glyph back exactly; the other direction gives other glyphs, and a second forward turn turns
    the turned glyphs again (no idempotence). One turn ends within 20 ms (bit 3 read 0 at the first poll).
  - State lists at 90 / 270: the value-edit state and the compact cards upload tiles, which would land upright in
    the turned library, and loading both states' tiles with the page does not fit the SRAM (picture page: 136 + 25
    tiles, room for 7). So svc_osd plays such a list in a turn cycle with the overlay off (the fade-through, or a
    hidden page): turn back (`osd_font_back()`, polled like the build's turn), the list with upright tiles, then
    `osd_orientation()` + `osd_font_turn()` (polled), then the fade-in. About two turns (< 40 ms) more overlay-off
    time. The generator keeps the lists at 90 / 270 and checks that a list changes row heights only, never the
    rows or their word counts. The remap walks the row total `osd_orientation()` writes: every row of the program, or
    the rows of a compact card at 270 (edit record `walk`). The signal card's two heights are window writes only and play without the cycle.
  - The generator writes the 90 / 270 map as the grid (gen_osd_page.py `sram_rows` / `grid_cells`): a tile snaps to
    the nearest column of the tile lattice of the card's left edge (at most half a tile off), other columns are
    one-cell blanks in the colour under their middle.
  - Page proof (info page at 90 and 270, the generator's cells against the bench by 12 x 12 window probes with the
    colour table poked to one value): every probe as predicted, glyph pixels included; a tile pixel whose palette
    entry is 0 draws nothing. The CCW glyph turn is so checked at probe resolution only. [page proof]
  - Turn cycle proof: picture page at 0 / 90 / 270 through value-edit state, list, compact card, list, value-edit
    state, list: every D CRC read static, every list state the built page's CRC exactly (the `off` lists upload the
    list hint tiles again inside the cycle), the value-edit state repeatable.
    Release builds take 90 / 270 since.
  - A row of tiles draws other pixels when the map row the remap walks right before it is low: with 10 to 15 lines the
    row is wrong, with 16 and 17 right; the rows after it are right again. At 90 that is the row above it in the map,
    at 270 the row below it. So the rest of a text row and the gap row under it are one map row at 90 and 270
    (gen_osd_page.py `joined`; 17 + 12 lines are one row of 29): on the bench panel no text row has less than 17 lines
    before it at either. As two rows one of the two orientations was wrong: with the gap row last Signal, Exit, Back
    and the key hints at 90, with the gap row first the pages Menu and Settings at 270. The heights were shared out in
    eight ways on page Picture at 90, the good ones give the D CRC computed from emu2's frame; the same writes at 270
    changed nothing and say nothing about it. The emulator draws every split alike. With the
    joined rows every row of every page but the LED page's and all cards at 90 and 270 are right on the board, 94 of
    94 readings. Open: pages of other panels whose rows of text have a rest below 16 lines between them (13.3 inch
    1920 x 1080: 10).
  - Windows are NOT turned by the hardware and are not clipped to the turned map plane [R2]:
    software moves each window box (`turn_window`). Window offset (0x3A32) = 11 at 90 / 270, 10 at 0 / 180 (reference build's
    0x0A is the 0-degree value).
  - 180: 0x3A18 bits 7:6 = 11, 0x3A0B = 0x00, 0x3A41 = bits 5, 3, 2, 1, 0. These writes do not give the
    turned picture at the page's own place, and the hardware way is a known chip bug: 180 is
    done by software.
  - Not together: auto rotation, double width / height and font scale-up exclude each other. So a rotated OSD
    has no double size; large text on rotated panels needs 24 x 36 cells.
- Rotation while loading: 0x3A0B bits 7:6 (11 = 90, 10 = 270, 01 = 180) + bit 2 turn glyphs as they are written;
  raw glyphs go through the load unit with `OSD_FONT_LOAD` bits 1:0 = 11 (uncompressed through the unit). Bit 0 of
  0x3A0B then draws the map rotated (90 / 270 only).
- Software (build time; needs no rotation hardware): the font tool turns the glyphs, the generator writes the map in
  turned order (software turn: 90 -> cell (W - row - 1) + W x col, 270 -> (H - 1 - col) x W + row; 180 ->
  reversed order) and places the windows with the formulas above. 1-bit cells become 18 wide x 12 high (width field
  and row height allow it); 2-bit / 4-bit cells stay 12 wide, so turned multi-bit text is cut into 12 x 18 tiles
  from a turned strip. Double size stays usable. 180 is plain software: glyphs turned 180, map reversed, windows
  mirrored - the same cells, no new limits.
- Position origin: the position registers address the panel-frame top-left corner of the turned plane, with the
  window offset 11 at 90 / 270 ("Position" below).

## Position

The position registers (horizontal 0x3A06 bits 3:2 / 0x3A01 / 0x3A02 bits 7:6 in `position_step` units, vertical
0x3A00 / 0x3A02 bits 5:3 in lines) take the panel-frame top-left corner of the turned card: the generator places
the card in the viewer box (STYLE.md "Position", nine presets), turns that box to the panel frame
(`osd_design.view_to_panel`) and writes its top-left corner. At 90 the vertical origin is less by the part of the last
band that is wider than the card (`osd_design.band_rest`, "Rotation": the bands stack over whole tile widths, that part
first), else the card stands that much too far to the viewer's left (6 px on the bench panel until 2026-12-24)
[R5]. One rule holds at 0 / 90 / 180 / 270: at 0, 180 and 270 the menu at its
nine places, two more pages in a corner and every card give the D CRC computed for that place, pixel for pixel; at 90
the cards do, and the menu page differs from the computed picture by the same content at every one of the nine places,
so its place is right too. Every page carries a
place record (gen_osd_page.py `place_record`: a 9-byte preset map, byte = h index << 4 | v index, then 3 h + 3 v
origins); `osd_page_move` writes only these registers, so a preset change moves the card with the
same tiles, map and windows (the page hash stays, page_hash.md "Position beside the hash"). A shown page goes there as a
fade-through (`svc_osd_place()`, "Fade-through"): fade-out, the registers with the overlay off, fade-in, about 80 ms, so
the open question below is never seen; presets asked for on the way end in one move to the last [osd3 ux-tree].
A hidden page moves at once.

In a scaled mode the display window lies lower than at 1:1 by the plan's `dv_shift` (svc/svc_disp.c `disp_timing()`), and the
OSD does not follow by itself: its lines are counted from the display vertical sync (0x3A09 bit 4 = 0). With the fixed
0x3A2C = 4 every page stood that much too high: 7 lines at 1280x720, 50 Hz on 2048x1536, 0 at 2048x1536 itself.
So `disp_timing` gives the shift to the OSD driver with the timing (`osd_shift`), and the
driver writes 0x3A2C = 4 + shift; the places of the pages stay as they are. Bit 4 = 1
(display enable start) is no way out: the page did not follow the window then either, and stood 8 lines above the place
asked for in one start and 8 lines below it in another, in the same mode. The RL6492
does the same with 0x3A2C: with the fixed 4 the menu page stood `dv_shift` lines too high at two places (7 lines at
1280x720 50 Hz, 3 at 1920x1080 60 Hz, 2 at 2560x1440 30 and 60 Hz) and right where the shift is 0 (2048x1536, 3840x2160
with 4000 pixels a line, 1536x2048); with 4 + shift it stood right in all of them. Bit 4 = 1
was not tried on the RL6492.

Whether a position
write can tear a frame mid-scan is OPEN (OF-OSD-DBUF): `OSD_PORT_MISC` bit 7 (double buffer for position writes)
has reset value 1; Silma runs with `OSD_PORT_MISC` bit 7 = 0 [until OF-OSD-DBUF closes: a known-good value]. The check would be the OF-OSD-DBUF bench task: a move while shown by the DEBUG command `C5 0F`
(spec/debug_cmds.tsv OSD_PLACE) with the frame CRC watched for one torn frame.

## Loaded names (BL-281)

A page loads the tiles of every choice of an enum row, so that a change is map writes only. The picture page has no OSD
memory for the seven names of the row Colour, so the list page holds glyph slots for one name, and its tiles change with
the choice (tools/osd_design.py LOAD_CHOICES, tools/gen_osd_page.py load_row).

- Page program: it uploads the name of the built choice (`OSD_PG_LOAD_BUILT`). When the menu wants another one, the last
  steps of the program play that choice's section list: the name's tiles right-aligned in the row's slots, clear tiles in
  the slots a shorter name leaves. No map word and no window changes, and no other cell of the page uses the slots (the
  generator checks both). The row has as many slots as its widest name (Calibrated); the cells a shorter built name leaves
  are clear tiles, each in a glyph slot of its own (osd_design.py EMPTY_TILE) [Neutral stays the built name, so the page opens without a load at the default].
- Compact card of the row: only the row shows, so the glyph slots of hidden rows are free there. The `on` list uploads all
  names into them and every step through the choices is map writes, as with the other rows. The `off` list uploads the
  page's own tiles again, then the name of the choice now wanted.
- The value record of the row is an index record: value i = the cells of name i on the card, one more value = the cells of
  the list page (the menu value). Its `bar` field, 0 in every other index record, is the offset of the load table: per
  choice the offset of its section list (osd_tiles.h `OSD_PG_LOAD_*`). The row shows selected on the list page only, so its
  look comes from its colours alone ("Select records").
- Player: osd_page_choice() takes the choice wanted and keeps it over pages; ip/osd/osd.c load_start() starts the list at
  the end of a page program, of a value-edit state and of a card. At 90 / 270 the name loads while the font library is
  upright, before the turn. The owner may show the page only after the last step, so no wrong name shows.
  On the bench a name gives the same page by every way in, at all four orientations.
- A change while the list page stands (DDC/CI, or a reset): osd_page_choice() asks for a new
  build and svc_osd_choice hides the page and builds it again, as for a new orientation [a rare way in; a tile upload under a shown page would show half a name].
- The choice User is the values of the page White balance, also set over DDC/CI (spec/ddcci/README.md "User
  colours"). It was a name only until that page came (BL-511). A choice in brackets at the end of a row's list is still
  possible: it is loaded and drawn like the others, but the menu table counts it out (tools/osd_design.py key_choices).
- DEBUG DP images have neither the preset sRGB (ip/colour/srgb.h) nor the user colours (lib/colour_image.h): svc/svc_menu.c
  refuses the two choices and a key goes on to the next.
- The last choice, Calibrated, is the stored calibration table (spec/ddcci/README.md "Calibration table"). A key gets to it
  only while the board has a table (svc_calib_table(), values_put()); in an image without tables and on the RTD2556T board
  never. A stored Calibrated shows its name also without a table, as DDC/CI answers it [a boot reads the store before the table is checked; the name of another preset for that time would be wrong].
  On the board the page and the card with Neutral, Calibrated and User are the computed ones at 0 / 90 / 180 / 270, and the choice by keys gives the
  picture and the stored value of the same choice over DDC/CI, also after a supply cut.

## Input rows with a second HDMI connector

A board whose file has a section `[hdmi 2]` (tools/osd_design.py `board_second_hdmi()`) has two inputs in its one HDMI image, so its page stream and
its menu take the rows of spec/osd/menu_hdmi2.tsv: menu / Input `Auto | HDMI | Mini HDMI` before Picture size, details / Input, and the label
of the signal, no signal and refused cards. The rows, their value records and the consumer `input_sel` are those of the DP builds (next section);
the choice index is the select code there too (`SVC_INPUT_HDMI2` has the number of `SVC_INPUT_DP`, checked in svc/svc_osd_live.c). What the
select does is in spec/board/rtd2556t_97.md "Which connector is shown". A further input (DP, VGA) is a further choice at the end of each list.
With Auto the no signal card has the label HDMI, for both connectors [the port's kind is right for either].

## Input rows in DP builds (M4)

A DP build (the image of a board with a USB-C input) has two inputs (spec/dp/README.md "Input select"); every other build has one, and
its rows stay as menu.tsv has them: no input select, details / Input fixed text HDMI. The DP rows:

- menu / Input, on the first page above Menu (menu_dp.tsv column `before`): enum `Auto | HDMI | USB-C`, start value Auto, state normal; consumer `input_sel` (spec/menu/
  consumers.tsv), which hands the choice index to `svc_input_select()`: the same request as the debug command C5 40
  (`k_in_req`, 0 auto / 1 HDMI / 2 DP), so the menu and C5 40 never race (an earlier select not taken yet refuses the
  next one). The menu's value follows the select waiting or in force, also one asked by C5 40 (m4-23, below). USB-C
  is the board's port name; the receiver behind it is DP.
- details / Input: an enum line `HDMI | USB-C` with the shown input (`svc_input`), one value record like the polarity line (gen_osd_page.py ENUM_ROWS); never a dash: one input is always the shown one, and with
  nothing shown the line names the input the select points at (Auto: the last one shown).
- The signal card's label: the shown input, a choice `HDMI | USB-C` (menu_dp.tsv: the choices column of a live line
  names its label forms; m4-23, below).

Every choice's tiles stay loaded (menu.tsv vkind enum), so the DP rows need their own page stream: a DP variant of
the generated files (tools/gen_osd_page.py --tiles, tools/gen_keys.py: tiles, pool parts, menu_cfg), chosen by the
Makefile in DP builds only. The HDMI release, DEBUG and LAB images stay byte identical (build id aside).

Fit (tools/gen_osd_page.py pool sizes of main 57cd66b with the DP rows put into a scratch copy, text tiles
rendered by tools/osd_mockup.py tiles): the shared stream has 1297 bytes of pool room left (42223 of 43520 bytes in
pool banks 3 / 4, budget.toml); the DP rows need 45785 bytes (+3562: menu row 2911 of it, `HDMI | USB-C` alone
2444), 2265 bytes more than banks 3 / 4 hold. The bank 2 part keeps 2562 bytes below POOL_AT. So the DP variant
does not fit the two pool banks: the pool goes on in a third one [code bank 5 until 2026-12-23, bank 7 since, for both streams, docs/banking.md "Bank 7"; since BL-324 the tiles fit bank 3 again, "Text from single letters"], the DP variant headers win by include order, and the DP variant gets its own
page hashes.

Generator (m4-22): the DP rows are spec/osd/menu_dp.tsv, an overlay whose rows replace the menu.tsv row of the same
page, kind and label in place, or go before the row the column `before` names (tools/osd_design.py read_menu, INPUTS 'dp'); tools/gen_osd_page.py
--tiles --inputs dp writes variant/dp/ip/osd/ (osd_tiles.[ch], osd_letters.c, osd_linetab.c, osd_pool.c, osd_pool4.c, osd_pool7.c; same file
names and include paths as ip/osd/), with details Input as an enum record without a dash (INPUT_ENUM_ROWS);
tools/osd_mockup.py tiles writes the tiles of both input sets into the one tile file (the DP-only tiles after the
others; the one-input stream does not load them). The live rows of the DP details / signal pages are one cell wider (the value
column holds USB-C): their OSD_PG_SPAN_* defines differ from the one-input header.

Build (m4-22b): a DP build compiles variant/dp/ip/osd/osd_tiles.c, osd_letters.c, osd_linetab.c, osd_pool.c, osd_pool4.c and
osd_pool7.c in place of ip/osd/'s and puts -Ivariant/dp first, so every module that includes "ip/osd/osd_tiles.h"
(player, OSD service, live rows, menu) is sized by the DP header; the player reads the bank 7 part through
ip/osd/osd_pool7_read.c in every build (docs/banking.md "Bank 7"). tools/gen_keys.py writes the DP firmware menu
build/board/<board>/dp/menu_cfg.[ch] (menu.tsv + menu_dp.tsv + menu_audio.tsv: menu / Input enum Auto|HDMI|USB-C, start Auto);
-Ibuild/board/<board>/dp makes it the DP build's "menu_cfg.h".

Consumer (m4-22c): the DP stream has a value record for menu / Input (tools/gen_osd_page.py INPUT_ENUM_ROWS: an
enum setting, three choices, no dash), so the OSD shows each choice by map writes. consumers.tsv names
input_sel for the row; tools/gen_keys.py counts a consumer only through a row the menu has, so the
one-input menu (no such row) keeps its MENU_USE_* numbers and board_menu_use, and its header names the consumer
MENU_USE_ABSENT: svc/svc_menu.c's input_sel branch (svc_input_select() with the choice index = SVC_INPUT_*, checked
by a STATIC_ASSERT in svc/svc_input.c) is constant false there and the release / DEBUG / LAB images do not change.

Live Input lines (m4-22d): svc_input_named() (svc/svc_input.c) gives the input the lines name: the shown one; with
nothing shown the select taken (HDMI / DP), in auto the input shown last (HDMI before any); it returns the
choice index of the name itself (SVC_NAMED_HDMI 0 / SVC_NAMED_DP 1 = OSD_PG_INPUT_HDMI / OSD_PG_INPUT_USB_C, checked
by a STATIC_ASSERT in svc/svc_input.c). The details page's input row is a second choice row of the live pass
(svc/svc_osd_live.c choice_row: after the polarity row, one map write when it changed). tools/gen_osd_page.py
input_name_defs writes the input rows another variant has as OSD_PG_ROW_ABSENT (0xFF) into the one-input header, so
both branches are constant false there (OSD_ROW_HAS(), svc/svc_osd_live.h) and the release / DEBUG / LAB images do
not change.

Live rows with no measured timing (m4-22e, every build): svc_in.known (svc/svc.h) says whether svc_in holds a
published timing; the HDMI receiver sets it with its timing and clears it with every EV_IN_LOST (rx_input_gone()),
the DP build's input service clears it when nothing is shown (show_none()) and the DP receiver keeps its own copy's
flag the same way. svc/svc_osd_live.c info_values() takes no value without it, so the Signal page's input rows and the
polarity row show dashes after a loss or a select of an input with no source, instead of the digits of a timing that
is gone (spec/osd/info_fields.tsv "No measured timing"). The other fields of svc_in keep their last values (the HDMI
receiver's same-rate look at a level-2 return reads them). The Input line still names an input.

Signal card label and menu value (m4-23, DP builds): the signal card's first text row, the resolution, has the
input as its label. In
menu_dp.tsv the row's choices column lists the label's forms `HDMI | USB-C` (tools/osd_design.py label_choices: the
choices of a live line are label forms); osd_design place_label loads every form's tiles and pads the label with
clear blanks of the tile width up to the widest form, and tools/gen_osd_page.py label_records writes one value record
per orientation (value i = form i, no dash, built HDMI; label_scene: the form from the label's left edge, blanks
after it) named OSD_PG_ROW_SIGNAL_INPUT (INPUT_LABEL_ROWS; OSD_PG_ROW_ABSENT in the one-input header). The live pass
writes it after the card's delay row (svc/svc_osd_live.c choice_row, value svc_input_named(): the input svc_input
shows before svc_disp posts EV_OSD_SIGNAL). The firmware menu's Input value follows svc_input_asked() (the
request waiting in k_in_req, else the select in force) at every key sample (svc/svc_menu.c svc_menu_tick), so a C5 40
select moves the menu's value and the shown page draws it; a request of the menu itself reads back as the same value.
Both are constant-false branches in one-input builds (OSD_ROW_HAS(), MENU_HAS()), whose images do not change.

Host check (m4-27): build/host/test_svc_osd_dp (Makefile, part of host-core) compiles svc/svc_osd.c, svc/svc_osd_live.c
and tests/host/test_svc_osd.c as the DP build does (DEBUG, SILMA_DP, -Ivariant/dp first: the DP stream's header) with
svc_input_named() scripted in the test; the other host-core modules include no OSD header and keep their host form.
test_inputs checks the details page's and the signal card's input row after their own choice row (also with no
measured timing), that the first page has no live row, and in the one-input builds of the same
file (test_svc_osd, test_svc_osd_dbg) that none of them exists. The DP stream's own widths (spans, the refresh row's
3-cell Hz strip) come from its header, so the shared expectations use the OSD_PG_* names, not counts.

## Page stream of a second board

A page stream holds things of one board: the hint line of its key set (`../keys/hints.tsv`) and the LED page, which a board
without LEDs does not have (`../led_menu.md`). Every board of the firmware but the first one gets a stream of
its own. The stream of the first such row is `ip/osd/osd_tiles.*`; that of another one is in `variant/<board>/ip/osd/`, the
same file names, and its builds put `-Ivariant/<board>` first, as the DP builds do. With `-` the board takes the stream and
the menu table of the board `STANDIN` names.

    make osd keys                                                      # the streams and menu tables of every board
    SILMA_BOARD=rtd2556t_97 tools/gen_osd_page.py --tiles [--check]    # one board's stream

- The page numbers (`OSD_PG_PAGE_*`) belong to the stream: without the LED page every later page is one lower (so it was on
  the RTD2556T board until its LEDs were found, BL-578; today its pages from `details` on are two higher than the first board's,
  "Page of an interlaced input"). C code takes them from `osd_tiles.h` and never as a number; a test or a bench script needs the numbers of the image it talks to.
- The menu table `build/board/<board>/menu_cfg.[ch]` is made for the same pages, so the two change together.
- The build of the first board checks the streams of all boards (`osd_tables`), a second board's build checks its own. The menu
  service runs on both tables on the host (tests/host/test_svc_menu.c, target test_svc_menu_second).
- Only the first board has input variants (DP, audio). A second board that needs one stops the generator.

(tools/gen_osd_page.py 2026-12-27, map words packed): the RTD2556T board has 13 pages and 56925 bytes of stream (12
and 51769 before its LED page), the first board 13 pages and 56669 bytes (2026-12-26).

## Page of an interlaced input

A board with a frame memory (its file says `frame memory = used`: tools/osd_design.py `board_memory()`) has one page more,
`fields`, from the overlay `menu_mem.tsv` over `menu.tsv`. It stands in for the page Source (`colour`; `STAND_INS`): the same title, the
same first row (a row that two of these pages have is one value slot), then

| row | values | setting (`../settings/values.tsv`) |
|---|---|---|
| Source / Motion start | Fast, Clean | fields_way: Fast = 1 (and 0), Clean = 2 |
| Source / Turn picture | Off, 180° | picture_turn, the row and the value slot of the page `turn` below |

What the two of Motion start do: `../board/rtd2556t_97.md` "Two fields in the memory". No row names the page. The firmware (svc/svc_menu.c `source_page()`)
puts it in the place of Source when one of the two opens while an interlaced picture is shown out of the memory, and Source in its
place when none is; a page that is open stays until it is left [a row that did nothing would mislead, and a page that changes under the cursor too]. The row number that is selected stays the same; where the other page is shorter it is Back. Only images that use the memory have
that picture: every image of the board has the page in its stream, the others never open it.

The page is one of the two last ones of the menu set, so the pages after them (`details` and on) are two higher than on the first board.

## Rows of the analog input

The images with the analog input (`../vga/README.md` "Builds") have menus of their own: `tools/osd_design.py` INPUTS `vga` (beside HDMI), `vga_mute` (the
same without the audio output) and `dp_vga` (beside HDMI and USB-C). Two overlays make them.

**Names** (`menu_hdmi_vga.tsv`, `menu_dp_vga.tsv`): the rows of "Input rows in DP builds" with VGA as the last name: menu / Input
`Auto | HDMI | VGA` or `Auto | HDMI | USB-C | VGA`, details / Input, and the labels of the signal, no signal and refused cards. The choice index is
the select code in every image: `SVC_INPUT_VGA` is 2 beside HDMI alone and 3 with USB-C (checked in svc/svc_input.c). With Auto the no
signal card says `HDMI/VGA`, with three inputs `All inputs` [three names do not fit the card].

**The page** (`menu_vga.tsv`): `vga` stands in for the page Source (`colour`; `OPENS_FOR`) as `fields` does below, under the same title, but its
rows are its own:

| row | values | what it does |
|---|---|---|
| Source / Auto adjust | nothing, Adjusting, Done, Too dark, No change | `in_vga_auto()`: clock, phase and place from the picture |
| Source / Auto colour | the same | the levels, with a white in the picture |
| Source / Left / right, Up / down | 0 ... 100 | the place of the picture, 50 = the timing's own |
| Source / Clock | 0 ... 100 | samples of a line, 50 = the timing's own number |
| Source / Phase | 0 ... 63 | when a pixel is sampled |
| Source / RGB range | Auto, Limited, Full | the row of the page Source, one value slot for both: the setting acts on every input |

They are the VCP codes of `../ddcci/README.md` "Analog input", with the same ranges. The input keeps the numbers for each timing, not the settings store
under its own rows, so `../menu/consumers.tsv` names no store row. svc/svc_menu.c `source_page()` puts the page in the place of Source when one of the
two opens while an analog picture stands (`svc_vga_page()`), with the cursor on its first row; a page that is open stays until it is left. While it is open
one row is read back at each key sample, so the numbers an adjustment finds, or DDC/CI sets, come by themselves. When the picture goes, the page keeps what
it shows and takes no change. The two action rows: `../keys/README.md` "Action row".

HDR, VRR and AMD VRR are not on this page: an analog source has none. The page Signal of the image beside HDMI has no row VRR (`menu_hdmi.tsv`),
as the names of the inputs take its OSD memory: 65 words over at 90 degrees (`osd_design.layout_pages`). With three inputs the first page has 68 words
left, so the margin of that image is 48 (`style.tsv sram_headroom_dp_vga_words`): with more the menu would get smaller text than the cards.

Their page streams are not in the repository. The build makes one when it is needed (`tools/gen_pair.py osd NAME`, `build/pair/`), as for
another panel below, from the letters of `letters_inter.txt` and not from the tile files, so a change of a page needs no new files for them [three more copies of 50 KB for images that no board has yet]. The host tests take the names of the rows alone (`tools/gen_osd_page.py --names`). They pass in the emulator only.

## Page Source with a frame memory

The second page of that overlay, `turn`, stands in for Source in the same way, for every input that is not interlaced and for an interlaced
one that is turned, once the memory works (`svc_mem_state` is MEM_READY):

| row | values | setting (`../settings/values.tsv`) |
|---|---|---|
| Source / Turn picture | Off, 180° | picture_turn: Off = 0, 180° = 1 |
| Source / VRR | Off, On | vrr |
| Source / AMD VRR | Off, On | freesync |

What Turn picture does and which inputs it turns: `../board/rtd2556t_97.md` "Turned picture". Menu / Rotation turns the menu alone, this row the picture
alone [the menu of a panel hung upside down is turned already, by the question of the first start]. An interlaced picture is
turned one field at a time, so Motion start has nothing to choose then and the page is this one. Off is the only value a board without a memory, or with one that does not answer, can have: it
shows the plain page.

VRR and AMD VRR (`design:vrr`) are the rows that the images with the audio output have on their page Source. With either one On the
display follows the source; AMD VRR also offers the range in the EDID. A change is in force at its OK and makes the source start anew:
the picture and the menu go away for a moment. An interlaced picture is not followed, so its page does not have them.

The plain page is the one of a board whose memory does not answer, by a fault or because its chip has none
(`../board/rtd2556t_97.md` "Without an answer"), and of any board until its memory has been tried. `menu_mem.tsv` gives it the rows VRR and
AMD VRR, which need no memory, with the same two value slots: RGB range, VRR, AMD VRR, Back. An interlaced input has this page too
then, as on the first board. A board whose file does not say that the memory is used has neither page.

## Page stream of another panel

A build with another `PANEL=` than the board's own makes its stream in `build/pair/<board>-<panel>/osd/<menu>/ip/osd/`
(`<menu>` = dp, audio or one), the same file names; its folder comes first on the include path and its files take the place of the
committed ones in the module lists (Makefile `OSD_PDIR`). The menu table stays that of the board. The file `made_from` beside
them holds the hash of everything the stream could depend on: the next build takes the stream as it is while the hash is the same.
So does one for a panel of the same size, whose pages differ only in the name that the row Panel of the info page shows (the name
of the panel's file; letters that the tile file does not have come from `letters_inter.txt`). How the pages follow from the panel:
STYLE.md "A panel of another size".

## Audio page

The images with the audio output (`lib/audio_image.h` SILMA_AUDIO_OUT: every image but LAB) have a page Sound (page id
`audio`) behind the row `Sound` of the page Settings, and the row Volume on the first page [the volume is changed often, the output once]:

| row | values | setting (`../settings/values.tsv`) |
|---|---|---|
| Sound / Output | Off, On | audio: Off = 0, On = 2; the value 1 (never chosen) shows Off |
| Sound / Mute | Off, On | audio_mute (VCP 8D) |
| Silma / Volume | 0 .. 100 %, step 1 | volume (VCP 62) |
| Back | none | one page back (`../keys/README.md` "Page row and Back row") |

The settings store is the rows' only consumer (`svc/svc_audio_set.c`), so the menu, DDC/CI and the debug command show one
value; a value the store refuses (it has not loaded yet) stays as it was. Output On or Off gives the source a hot-plug
pulse of 200 ms (`../audio/README.md` S10), so the picture and the OSD go away and the menu comes back with the picture.
On the bench each state of the page has its own D CRC and the keys move the EDID, the stored values and the gain in use
[the page before BL-602 with its three rows].

The rows are an overlay like the DP rows: `menu_audio.tsv` over `menu.tsv` (tools/osd_design.py INPUTS 'audio'). A row
that menu.tsv does not have names in the column `before` the row it goes before; rows of a page that menu.tsv does not
have make a new page, which the stream puts after the setting pages. The generated files are in variant/audio/ (tiles,
pool parts, menu table) and spec/build/modules.tsv takes them under the condition `audio` (one input); the DP stream of
variant/dp/ has the same rows, then those of `menu_dp.tsv`. A LAB image has no such page. The same overlay
adds the row HDR (Off, On; store `hdr`, `../video/hdr.md`) to the page Source, below RGB range: it needs the served
EDID that can change, as the row Output does, and gives the same hot-plug pulse. The rows VRR and AMD
VRR (stores `vrr`, `freesync`, `design:vrr`) are there for the same reason. The hint of the page Sound is the short line at every size (vkind `short`): the long
one took 5 KB of the tile pool. Fit (tools/gen_osd_page.py 2026-12-23): the pages leave 501 words of the
OSD memory free (headroom 216); stream 87277 bytes, bank 2 part 433 bytes below POOL_AT (before the texts became letters, "Text from single letters"); bank 7 has a code reserve
of its own (budget.toml `bank7_code_reserve_audio_bytes`), for the DEBUG image of layout L1b holds the updater and the
audio code there.

## Interlaced sources

The timing record of an interlaced source holds one field (`../video/interlace.md` R1: 1080i is 540 lines). The OSD shows the
picture: the row Resolution of the page Signal, the signal card and the refused card give twice the lines with an `i` behind them
(`1920 × 1080i`), and the row Scan of the page Signal says `Interlaced`, else `Progressive`, a dash with no measured timing. Both ask
`svc_in.field` (svc/svc_osd_live.c interlaced()), which the HDMI receiver fills in every image, also where the display takes a field
for a progressive picture (`design:interlace`). An interlaced DisplayPort stream is refused without `bob`, so its card has dashes.

The `i` has no cell of its own, because a live run is right-aligned and its unit is fixed. `|i` in the unit column of menu.tsv gives
the row a second set of last digits with the `i` in the same cell (tools/osd_design.py row_mark). An even number of lines is all a
picture of two fields can have, so the set is `0 2 4 6 8` (MARK_DIGITS). Their value codes are OSD_PG_DIGIT_MARK + the digit, before the
codes of the unit strips. Scan is an enum record with a dash (tools/gen_osd_page.py SCAN_ROW), the last choice row the live pass
writes (svc/svc_osd_live.c choice_row).

## Row VRR of the page Signal

The images that follow a source with variable refresh on their one HDMI input (`lib/vary_image.h` HDMIRX_VARY_IMAGE) have one
more line on the page Signal, below Refresh: `VRR`, `Off` or `On`, a dash with no measured timing. It says what the source does now
(`svc_hdmi_varies()`, `design:vrr`), the rows VRR and AMD VRR of the page Source what the user allows: with both of them Off it is
always Off. The row is an overlay of its own, `menu_hdmi.tsv` over `menu.tsv` and `menu_audio.tsv` (tools/osd_design.py INPUTS
'audio'), because the DP stream has the rows of `menu_audio.tsv` too. It is an enum record with a dash like Polarity (tools/gen_osd_page.py
INPUT_FACT_ROWS), and the live pass writes it after that one (svc/svc_osd_live.c choice_row); the other streams name it
OSD_PG_ROW_ABSENT, so their images have no code for it. While the rate varies, the row Refresh keeps showing the timing
the display holds (the shortest frame at the lock) [a number that changes twice a second cannot be read].

## Slider glide

- `osd_page_value()` writes the number's cells at once and only notes the new fill end; `osd_page_bars(n)` moves every
  fill end n ease steps (STYLE.md "Sliders") and writes it: words 1-3 of the record of the bar window (and of the
  handle) and, when a round end fills or empties, its two map cells.
- svc_osd (`glide_go`, `glide_frame`) calls it right after a display enable stop on the timer of the fades and of the
  brightness ramp: one step at the first edge, then as many as the time since the last edge asks for. An edge wait
  that times out waits for the next one; without any edge for fade_seek_max_ms, with the backlight or the overlay
  off, and for the values the menu draws into a page that fades in, the fill end goes to its value at once
  (OSD_PAGE_BARS_JUMP): a page opens with its bars in place.
- A fade or a cursor move that has the timer keeps it: the glide stands still and goes on (after a fade-out: ends
  hidden) when the timer is free. The wait for the edge, the fade level and the bars together do not fit the 5 ms of
  one handler call. A state change list or a page program ends a glide: its last step draws the bars at their values.
- The end of a state list is split (driver.tsv compact_restore_us): the shown values go back one row per step, then the
  bars in a step of their own. A cursor move makes the bar colours ready in the key call and writes one word per bar
  whose row look changes, with the cells of the move.
- Cost: driver.tsv bars_step_us after the edge, glide_edge_us with the wait. Since the bars left bank 2 (BL-126 stage
  4c) each record comes through the bank 2 reader: about 95 us more a step (829 us at most), still well before the
  scan reaches the first bar row (driver.tsv bars_step_us).
- Proof at N30 (2048x1536 at 30 Hz): 80 glides at 0 / 90 / 180 / 270 (60 % of the range and one 1 % step, both ways; at
  0 and 90 also in value-edit state with the handle), D CRC read every 6 ms: every read is a still picture of one
  position of the ease series, in order, one position at the first edge, then two a frame, the last equal to the page
  built at the value; no frame between two positions. The first step comes 50-140 ms after the command (edge search),
  138 px then take 200 ms. In 2 of the 80 one frame shows the number half written: its cells go in with the key, not
  at an edge (as before). With the bar records read through bank 2 (the slower step) the
  same 80 glides pass again, 1 of them with the number half written for one frame.
- At 60 Hz (N60, Contrast at 0 degrees, 60 % of the range and one 1 % step) 80 of 80 glides with no receiver glitch
  during them are in order with no frame between two positions: one position a frame, 138 px in about 180 ms.
- A frame at N60 that is no position of the bar belongs to the input, not to the glide: the source has short glitches
  there. Each one parks the picture black for about 0.15 s with the page still up. The D CRC
  then shows the same page over black, and up to three frames that are neither: where the background goes on, where the
  frame sync starts again and where the background goes off. In 16 more glides and in 8 of 48 controls that move
  nothing (the value the slider has already) such frames came, each time with a glitch or a watchdog trip in the
  receiver and display counters, and in none of the 40 controls without one. The bar goes on in order over the black.
 The 12 of 80 glides of 2026-12-22 with one unknown frame at N60 are the same: with the
  still pictures over black every other frame from the first step on has its place, and the unknown one is where the
  background goes off.

## Fade-through (BL-185 item 5, osd3 p4)

- A value-edit or compact card state change (svc_osd_redraw_edit, the `on` / `off` lists of an edit record) writes whole
  rows, the pill and other windows and, for the compact card, the place: compact_step_us steps of up to 2.4 ms,
  several of them (driver.tsv). The vertical blank is about 190 us at N30 (Fade timing), so on a shown page these
  writes land in scanned frames: partial states, rows changing one by one, the window before the map (the tearing
  of BL-185 item 5).
- The engine is off while the list plays ("Lost writes").
- So on a shown page svc_osd plays such a change as a fade-through: it asks the player first
  (osd_page_edit_ask: the answers of osd_page_edit without a write, so the menu gets E_ARG / E_ORDER at once), fades
  the overlay out on the frame-timed levels above (style.tsv xfade_out_ms), starts the list once the overlay is off
  (osd_page_edit in the next step, then osd_page_step steps), moves the page to its place, and fades in (xfade_in_ms). The fades use the page fade weights (OSD_FADE_IN_W / OSD_FADE_OUT_W) at the
  shorter step times OSD_XFADE_IN_STEP_MS / OSD_XFADE_OUT_STEP_MS = xfade_*_ms / the steps, rounded
  (tools/gen_osd.py style_xfade). No SRAM, window or place write of the change happens while the overlay is on.
  [AUTO osd3 p4 2026-12-18]
- The fade-in's first edge comes from the fade-out's frames (Fade timing: fade_predict_ms): the state change between
  plays with the overlay off and the display frames go on unchanged. The search alone can miss the first edge of
  such a fade-in for fade_seek_max_ms when the passes are busy after a menu page build: the page then came at once,
  without its fade-in [N30: 1 of 84 fade-throughs; the service state after it: no step written, the page 100 ms after the fade-in's start]. [AUTO osd3 p5c 2026-12-18]
- A hidden page (overlay off, no fade) plays the change in the next steps. A change asked during a running fade
  (a redraw, which never ends a fade) gets E_ORDER and is drawn again later (svc_menu draw bits). A key press during
  the fade-out ends it (overlay off at once) and the list plays from the next step; during the fade-in it shows the
  new state at once (USER Amendment 17). A hide during a fade-through: the list still plays, hidden, and no fade-in
  follows; a show during the fade-out: the fade-in waits for the list's end. A rebuild drops the fade-through. A
  request for the state shown (osd_page_edit_ask E_OK, osd_page_edit plays nothing) still fades out and in: the
  firmware menu never asks one (svc_menu keeps the mode the OSD shows); the compact card's row and mode are taken
  only when osd_page_edit took the list (a list refused after the fade-out leaves them).
- The signal card's height change (card_height, window writes of its delay row's record) is not a fade-through:
  it plays in place as before. A cursor move is not one either: it is written in one go after a display enable
  stop ("Cursor move" below).
- A page change of a shown page is not a fade-through any more (until BL-623 it was): next section.
- Proof: tests/host/test_svc_osd.c test_xfade and edit_played (no osd_page_edit before the fade-out ends, list and
  move with the overlay off, fade-in after; shorter fades than the page fades; hide / show / key during it),
  test_osd_player test_edit (osd_page_edit_ask answers, nothing written). emu2 (DEBUG image, picture page, edit at
  0 / 180, compact at 0, value + compact of Contrast at 180): every osd_page_edit / osd_page_step entry after the C5 0E
  command saw the overlay off (6-84 list calls per change), the end hashes are the pinned edit / list / compact ones;
  the key call svc_osd_redraw_edit is now 105-196 us (it only asks), the list start step (osd_page_edit with the `off`
  value_swap) 1569 us, under edit_step_us. Bench D CRC proof (method:
  every CRC read a fade level, the page or the video) on compact collapse / restore at N30 and N60: open (osd3 p5).

## Page change (BL-623, every way through the menu shall feel at once)

- From one menu page to another nothing fades and nothing goes dark. The card stays; at one frame edge the old page's
  text, pill and bars go, the next page loads behind the empty card, and at another frame edge all of it comes. A
  fade-through held the screen for two fades, and the engine wait with them.
- The first edge (svc_osd page_whole / fade_end, player osd_page_shut()): the first row command (SRAM word 0) and the row
  total of the turned map become 0, the windows 1 - 9 are cleared, window 0 stays. The menu pages have one card
  width and place but heights of their own: the card keeps the old page's height up to the second edge. The old page keeps its page id up to there and takes nothing of the new one:
  value and edit answer E_ORDER (the menu draws them on the built page), a select is kept for the build.
- While the page is shut the player loads tiles, map and values as ever, with every window record sent to no byte
  (a rounded corner byte passes: the same on every menu page) and
  the first row command, the position, the colour table and the corner registers left alone. The engine runs on, so the
  build skips the engine set-up and engine_wait_ms.
- The second edge (osd_page_unshut()) comes when the program has played, the menu's row has moved and the menu has no
  value left to draw (svc_menu_draws(); not later than fade_seek_max_ms). A cursor move that starts while the page loads
  is written at once, nobody sees the page yet. The call that finds all of this done does the long part at any time of a
  frame (osd_page_ready(), ready_us): the records of the pill and the bars with their last byte 0, so they are in their
  places but off, and it reads what the edge needs: the first row command, the card's record, the bars that show a fill,
  the place (osd_page_move()). A value drawn after it makes the next pass do it again.
- The call at the edge only writes (unshut_us): the first row command, the card's record, the row total, the position,
  the last bytes of the pill and the bars. The blank is short, 9 lines = about 190 us at N30, and the overlay's first line
  follows it closely where the card stands high. With the reading done at the edge (1.5 ms) each page change at 90 degrees
  showed one mixed frame on the board. So no frame holds half a page and no value jumps in later.
- A key press ends neither wait: at most one frame, and the end state between two edges would be a torn frame. Another
  page asked while one loads starts its load behind the same card. A change back before the first edge shows the old
  page again without a build. A hide turns the overlay off and the page is made whole before the next fade-in. A build
  refused at its start turns the overlay off: an empty card never stays.
- The quick card and the signal card stand at another place and have another size: from them to the menu the overlay goes
  off at the first edge and the menu fades in. A page that opens with the overlay off, or a new orientation, writes its own
  card as before (osd_page_unhide()). Hidden, a page change is a build and the next show fades in.
- Load of a page [emu2 profile 2026-12-28, picture page at 0 / 180]: 110 / 156 ms, before BL-623 about 200 / 260 ms.
  The byte loops of the text (clear, letter columns, plane turn, port) were three quarters of it and are in assembler now
  (ip/osd/osd_text_run.c).
- At 180 degrees a tile goes to the port turned, straight from the buffer it was put together in (`osd_text_right_back`,
  `osd_text_left_back`, `osd_tile_turn`), since 2027-01-01 (BL-726); before, it was turned in the buffer first. All 18 pages of
  the USB-C image: 83.9 ms a load in the mean, 100.6 before, the longest step 1330 us, 1608 before, the same pictures
  [emu2, cycles without interrupts].
- Time from the finger to the whole page = debounce of the key (`../keys/README.md` "Press kinds") + the press itself
  (to the release, but for Back, Exit and the closed menu) + one frame edge + the load + one frame edge.
- Proof: tests/host/test_osd_player.c test_shut (all menu page programs: nothing but the card while shut, no window on after
  osd_page_ready(), then the same OSD memory, windows and palette as the plain way), tests/host/test_svc_osd.c test_pagechange and test_xfade_edge.

## Lost writes (BL-602)

- While the engine reads the rows of the OSD, a byte written to the glyph memory can be lost: the old byte stays, the
  address goes on, the next bytes are right. It hits a tile that is being scanned at that moment, so it shows as a few wrong
  pixels in one letter, and they stay until the tile is written again. The overlay does not matter: the engine reads with
  0x006C bit 0 = 0 too.
- In that run a byte was lost when the next one followed too soon. Cards drawn wrong by the time from one byte to the next
  (of 24): 12: 19, 17: 13, 20: 8, 23: 10, 29: 1, 38: 0. The unit is processor cycles (4 clocks each, 21.925 a us), not clocks as
  this line said until BL-749: the same pause loops in today's code give 7, 17, 29 and 41 cycles in the emulator as the shortest
  time at the first, third, fifth and last pause of that row. [N30]
- The time alone is not the cause. With the engine on, 0 wrong at every time tried: 25 tiles that every row of the shown page
  holds at 5 to 80 cycles from byte to byte (USB-C at 30 and 23 Hz, HDMI at 30 Hz), the page's map cells at 8 to 80 cycles
  (USB-C at 60, 30, 24 and 23 Hz); one byte written wrong on purpose changes the D CRC. So the losses needed one more
  condition, and it is NOT KNOWN: the rules below stay.
- So the engine is off (0x3A02 bit 0 = 0) while a state change plays (svc_osd change_step) and while a page is built with the
  overlay off (build): 0 of 48 cards wrong, every frame between the two states one of the five of the fades, and no
  longer time at 0 and 180. At 90 and 270 the font library turn after it waits for a frame edge ("Rotation"). An origin below the frame (V = 2047) does not help: 25 of 48 wrong.
- Behind the empty card of a page change the engine runs on: the first row command is 0, no row is read.
- Map cells written on a shown page (a value, the cursor, the bottom line) leave 44 cycles or more from byte to byte
  (`OSD_PORT_HOLD()`, ip/osd/osd_port.h). The factory firmware keeps about 135 display clocks between two writes to this memory,
  so its time in cycles grows as the display clock falls. At the slowest clock a plan can have, 76.8 MHz, they are 39 cycles,
  so one fixed time serves every mode. It is a margin, no mend of a fault seen: 100 value steps and 104 cursor moves at
  83.5 MHz (23 Hz) gave 0 wrong before BL-749, with 33, 23 and 9 cycles, and 0 wrong after it.
- The letters of the bottom line go out at 13 cycles or more (ip/osd/osd_text_run.c), under the limit. What
  guards them: the cells of the line are blanks until all its letters are written, so no row holds these tiles meanwhile.
  Compact cards with the engine on and 7 cycles: 0 of 24 wrong. 20 tiles of a shown line written
  once at the slower pace of the debug pokes: 0 of 10 lines wrong at 0 and at 90 degrees.
- The RTD2556T board has the same menu code, the same processor clock and the same rule in its factory firmware; its own count was
  not made.
- The emulator loses no byte: only the board shows this (D CRC of the card against the drawing).

## Pressed row (BL-623)

- A press that acts at its release shows at once: at the next frame edge the pill takes the colour of the card's track
  (palette `fill`, svc_osd_press(), osd_page_press(): one byte of the pill's window record), and its own colour again when
  the key has given its event. Without it the first change on the screen waited for the finger to go up.
- Only on a page that stands (no fade, page change, cursor move or value change under way) and has a pill.
- Proof: tests/host/test_osd_player.c test_press, tests/host/test_svc_osd.c test_press.

## Menu page ready (the menu came too late)

- The page set in the OSD SRAM is one page. A page not built yet needs its tiles uploaded (the picture page about
  0.3-0.4 s), and after a start, a signal card or the quick card that time passed after the key press.
- So while the menu is closed and nothing shows, svc_osd_prebuild() builds the page the menu opens with, hidden
  (overlay off), in the same bounded steps: asked by svc_menu at every key sample, done once per page set that was thrown
  away, not while a card shows or fades, and only with the backlight lit (display frames run). A key press during
  that build shows the page when it ends.
- A page the caller chose (svc_osd_page) stays built when it is hidden. EV_OSD_SHOW shows the chosen page also when
  another one was made ready.
- The cost: the quick card and the signal card build their own page each time they come (about 0.1 s, as after any
  menu page before). [AUTO osd3 menu1 2026-12-19]
- Proof: tests/host/test_svc_osd.c test_prebuild, test_svc_menu.c test_exit; emu2 and bench times in the run log.

## Cursor move (BL-185 item 5, osd3 p4b)

- A cursor move (select records below) writes the old row and the new row in their new looks: the ink bytes of their
  labels, every cell of their value records, and the corners of the pill. Read, composed and written in one handler
  call it would run through scanned frames: rows half in the old look, the pill before the value cells.
- So the player makes a move ready first and writes it later, at a time the owner picks (ip/osd
  osd_page_select_prep, osd_page_select_lists, osd_page_select_put; osd_page_select() is the three in one call).
  prep finds both select records and composes both rows' value cells in their look after the move in the tile
  buffer; lists adds the runs of both labels and the corners of the pill (no port write); put writes the pill, then
  the two rows (one stream read of each row's word addresses), port writes only. From prep to put the verbs that share
  the tile buffer answer E_ORDER (value, digits, edit, select); the menu draws them again later (svc_menu draw bits).
  The player's static checks keep both row blocks and the pill inside the tile buffer.
- svc_osd (svc_osd_select in READY): the key call makes the rows, the next EV_OSD_STEP reads the lists, then the
  fade timer waits for a display enable stop: predicted from the last edge seen when that is less than
  fade_predict_ms old, as a fade's first edge (Fade timing), else searched with one bounded wait per pass
  (OSD_MOVE_SEEK_WAIT_MS = fade_edge_wait_ms - 1 = 3 ms: the put follows in the same call, wait + put within
  select_edge_us; a predicted edge comes within 3.5 ms). The put runs right after the edge it saw, and that edge predicts the next one. The search alone,
  with waits of 3 ms and 2 ms between them, missed three edges in a row at N30 and the move was written in the middle of a frame
  [1 of 16 moves, one mixed frame]; now the next wait begins one tick after the last
  one ended (a soft timer fires one tick after its ms, kernel/k.h). Bench at N30, 80 moves each, half of them
  1.3 s or more after the move before: 4 mixed frames with the search alone, none now; a predicted move shows within
  86 ms of its command (164 ms before), a searched one within 152 ms.
  One move at a time: a row selected meanwhile follows when the move ends; a running fade has the timer and its end predicts the move's edge; a show
  (EV_OSD_SHOW) of a hidden page writes a move not written yet before its fade-in; hidden,
  or no edge for 2 x fade_seek_max_ms (no display frames): written at once (hidden: in the step after the lists). A
  rebuild drops the move. The live pass waits for the move's end. The menu's row after a build is the same move with
  the overlay off: a build makes it during the engine wait (engine_wait_ms; the wait's end waits for a move not written
  yet, so no font turn and no overlay before it). A change state and a compact card keep the selection: the steps at
  the end of their lists draw every row again as it shall look now ("Select records").
  osd_page_select() (the three parts in one call) stays for tests and tools;
  the firmware no longer calls it.
- Tear-free by time: the put ends within select_put_us after the edge. The blank is about 190 us at N30
  (Fade timing) and the lines above the OSD box add to it: the card's top is at least the style margin from the panel
  edge (style.tsv margin_share: 46 of 1536 lines) and the first row a cursor reaches lies below the title row, so a
  move's first written word is more than 100 lines (1.1 ms at N60, 2.1 ms at N30) after the end of the active
  region. Bench D CRC proof (one frame old look, the next new, none between): open (osd3 p5).
- Proof: tests/host/test_osd_player.c test_select_split (every select record there and back: prep and lists write no
  port data, put = the fresh layout of osd_page_select, the E_ORDER guards,
  osd_page_open drops a move), test_svc_osd test_select / test_move (the parts per call, the put after a seen edge,
  no edge, a row during a move, fade-out / fade-in during it, hidden, the seek limit, refused lists, rebuild). emu2 (DEBUG image, firmware menu C5 1F 03 / 02 at 0 and 180;
  DEBUG DP at 0): prep in the key call, lists in a step, one put with all 121 port bytes (124 DP), its handler call
  holds the seen edge wait; page hashes = the host layouts; the edit fade-through unchanged. Times: driver.tsv
  select_prep_us 2500, select_lists_us 1200, select_put_us 1200, select_edge_us 4700 (one call before: 3366 us).

## Select records (BL-185 item 3, osd3 p2)

The firmware menu selects a row only where the OSD can show it selected. Every page program with a menu.tsv
`selected` row (every page of the menu) carries a select table (directory OSD_PG_AT_SELECT, tools/gen_osd_page.py
select_rows): the row the program builds selected, the number of rows, how many of them (the first ones) the menu can
select, then one record per row: where its glyph cells outside the value records stand (`runs`: first word, count,
role) and the corners of the pill on it. The colours of a 2-bit cell are in bytes 0 and 2 of its map word
(char_cmd.tsv) and its glyph number in byte 1, so a row changes its look with its tiles and its map untouched: the
player writes one of these bytes alone over a run of words (OSD_PORT_WOPT_BYTESEL_B0 / _B2, "Access ports").

A row has one of three looks, and a cell one of three roles; look and role give the ink (`osd_ink` in
ip/osd/osd_tiles.c, from the ramps of style.tsv):

| Look | When | Label | Value and slider |
|---|---|---|---|
| list | the row is not selected; also the row being changed, and the row of a compact card (STYLE.md "Highlight only in the menu") | normal text | value colour |
| selected | the row is selected and the pill is on it | text on the pill | text on the pill, the slider's track in the card colour |
| other | another row is being changed | value colour | value colour |

The cells of a value record are stored as one byte per cell, the glyph number, or 0xFF for a clear blank; `role` in the
record gives their colour (a record with labels and values in it, the lines of the no signal page, tells them apart by
bit 7). osd_value_cells (code bank 2) makes the map words of any value in any look from them. So the stream holds
no second copy of a row for the look when it is selected, and no list per row for its change state.

Change state: a page with rows that have a value holds one edit record for all of them (row byte EDIT_ANY, 0x7F).
Its lists are empty since the bottom line comes on its own ("Bottom line"); osd_page_step draws one row per call in its look
(rows_draw), and the pill goes with it. osd_page_edit(row) begins the change of whichever row, selected or not, and the
selection is kept over it and over a compact card, whose list blanks the other rows and whose end writes the page
as built, with every row drawn again after it.

The generator lays each page out with no row selected, with each row selected and with each row being changed, at the
first, the menu's, a middle and the last value (tools/osd_design.py select_menu), and refuses the page when the rule
above does not give the same OSD memory to the byte, or when a selection changes the cell mode, origin, card size, map
rows, tiles or any window but the pill [AUTO osd3 ux-build 2026-12-28; before it the stream held two section lists and a second look per row, and lists per row for the change state]. The stream lost 14.8 KB of 56.9 KB (one
input), 16.2 KB of 60.9 KB (sound) and 16.4 KB of 61.9 KB (two inputs) with it.

Proof: tests/host/test_gen_osd_page.py test_select_table and test_cell_codes read the stream as the player does;
tests/host/test_osd_player.c plays it: test_select and test_select_split (every record at 0 / 90 / 180 / 270 against a
fresh layout with that row selected, from tests/host/gen_osd_player_expect.py; back = the built page; a value in the
selected look; the guards), test_edit (every row with a value in change, on, a value, off), test_colour_names;
test_svc_osd test_select, test_svc_menu test_cursor.

svc/svc_osd.c svc_osd_select keeps the menu's row: the build plays it after the program, before the engine starts (no
visible move), and a new page opens with its built row. svc/svc_menu.c selects at the open, a page change and every row
move. tools/gen_keys.py fw_pages makes every item with a select record selectable (same rule as select_rows, and a
consumer on main; since osd3 m3-rows the stream holds no pill for a row without a consumer).

Section lists stay in the stream (osd3 p3b): an edit, compact or select list (a count byte + section entries) is not
copied into the player's directory. list_load (ip/osd/osd.c) reads the count and the list's LAST entry (when that
reads, the whole list lies in the stream), sec_begin reads the entry of each section when it starts into the
directory's first entry. So OSD_PG_DIR_BYTES (XDATA directory and the stride of every program directory in bank 2)
holds the most sections of one program (OSD_PG_SEC_MAX 9, DP 8), and a list may be longer (OSD_PG_LIST_MAX 23: the
value-edit `on` list of Brightness: 14 tile runs, 8 row-word runs, the pill window off). Before this the directory
was sized by the longest list (204 bytes): DEBUG DP XDATA went 12 bytes over its limit with the no-pill edit lists of
osd3 p3. Size (osd3 p3b): directory 204 -> 92 bytes (DP 84), bank 2 stream part 25212 -> 22524 bytes (DP
26039 -> 23159). Proof: tests/host/test_osd_player.c (the edit, compact and select lists of up to 23 sections against
a 9-entry directory; test_edit_broken cuts the read of the last entry). emu2 (debug
and DEBUG DP images of 2b62e15b): value-edit state of Brightness at 0 and 180 = the host layout = test_osd_design
PINNED_EDIT_BOARD of that stage (no pill, thumb), back = the list page; compact card at 0 / 180 (with and without
changed values) =
the host compact scene (the row in its look with no row selected, gen_osd_page card_compact); quick card at 0 = host;
menu cursor moves at 0 / 180 and DEBUG DP at 0 = host. Times: driver.tsv edit_step / compact_step / restore rows.

## What reference build does

`write_sets.md` lists the order and values: palette at 495 ms, offsets at 503 ms, OSD hidden and windows cleared at
1866 ms, rows / bases / map at 1867 ms, fonts through the decoder 1868-2173 ms, windows and text 1900-2173 ms,
position 2199 ms, engine on 2233 ms, overlay on 2266 ms.
