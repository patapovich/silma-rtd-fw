# Silma OSD style v2

The look of the Silma OSD on every panel a Silma board drives: calm, clear, modern (settings overlays of current TVs,
cameras and phones). Not modelled on any other firmware: the OSD facts in this directory say what the block can do,
this file says what Silma does with it. Numbers live in `style.tsv` (rows with their reasons), colours in
`style_palette.tsv`, page text in `menu.tsv`, value ranges in `../menu/values.tsv`, key sets and hint lines in
`../keys/`, test panels in `panel_profiles.tsv`; `tools/osd_design.py` turns them into rows, cells and windows for one
panel; `tools/osd_mockup.py` renders the glyph tiles and the mockups. Nothing here names a panel.

Look status: the card blend is proven (OF-OSD-ALPHA closed 2026-12-15, the panel-colour windows
mix with the video, text stays opaque); OF-OSD-TRANSP (palette entry 0 clear in text cells) has its fallback in "Colour".

## Size: physical, from the panel's density

Text size is an angle at the eye, not a pixel count (INTERFACES.md L13).

- Viewing distance (an estimate to tune on the bench panel): `view_mm = 350 + 0.5 x diagonal_mm` - 44 cm for
  a 7" display, 47 cm for 9.7", 52 cm for 13.3", 69 cm for 27". Small panels are held or stand closer; desk monitors
  sit at arm's length. No measured source: a straight line through these two typical uses.
- Capital height of item text: target 20 arc minutes, never below 16 (ISO 9241-303 preferred / minimum), and never
  below 11 pixels (`cap_px_min`: in the font specimens of the earlier font work, 2-bit glyphs below 11 pixels lost
  their stroke shapes). `cap_px = view_mm x tan(arcmin) / 25.4 x ppi`, `ppi = hypot(w, h) / diagonal`.
- Hint text: item size in the dim colour (0.85 x until 2026-12-29: one size = every letter once in the flash). Title: item size in the dim colour (USER U10 (b)
  2026-12-16: a calmer hierarchy, map words only); it stands out by its place and the space under it.
- Text em (font pixel size) = cap / 0.7275 (Inter: cap 1490 of 2048 units, `font_inter_metrics.tsv`).
- The cell height caps the text: the first cell mode that reaches the minimum wins, so a panel can stay below the
  target. Achieved capital height (board key set, `mockups/budget.tsv`): bench 9.7" 2048 x 1536 16.8 arc minutes
  (em 33; the cell 24 x 36 allows em 35 = 17.8, the panel's `em_max` holds it at 33, see below; target 20), 7" 800 x 480
  18.5, 10.1" 1280 x 800 20.4, 13.3" 1920 x 1080 20.0, 27" 2560 x 1440 20.2, 10.1" 1200 x 1920 20.1, 31.5" 3840 x
  2160 20.0. The host test prints this per profile and orientation.
- On a dense panel the memory sets the text size, not the density: the text shrinks one em step while the largest
  page (with its hint line) does not fit (section "Memory"), so the size depends on the key set's hint line and on
  the rows of the largest page.
- `panel_profiles.tsv em_max` holds a panel's text at a size of its own (0 = none). Bench 2048 x 1536: 33 with every
  key set (osd3 p6c 2026-12-19). The slider as a window frees enough OSD memory for em 35 in the menu pages,
  but the live pages reach em 34 at most: the two sets would share no text tile and need 3.1 KB more than the tile
  pool banks hold. A larger size for every page is a decision of its own (flash room first).

## Rounding

Every length derived from em (padding, gaps, pitch, pill, margin, track thickness, slider handle) is rounded
half up to whole pixels: `floor(x + 0.5)` (`osd_design.rnd`). One rule everywhere; the generator and any second
implementation give the same layout.

## Cell mode

The chip draws glyphs in 12 x 18 or 24 x 36 cells (one mode for the whole OSD) and can double every pixel (limits.tsv).
The generator tries, in this order, and takes the first that reaches the minimum size AND fits memory and panel:

1. 12 x 18, single; 2. 24 x 36, single; 3. 12 x 18, doubled; 4. 24 x 36, doubled.

Native cells are sharper than doubled ones (a doubled anti-aliased edge is a 2-pixel step). Inside a mode the text
starts at the target size (capped by the cell: ink of the used characters + one spare line must fit the cell height,
a digit must fit the cell width) and shrinks one em step at a time towards the minimum while the pages do not fit.
A page that fits at no size is a build error that lists, per mode, why (`LayoutError`); it is never clipped.
90 / 270 orientations skip the doubled modes (auto rotation excludes double size, README "Rotation").

## A panel of another size

The tiles of the pages are drawn for one size of panel (`tiles_*.txt`). A panel with the resolution and (within 2 %) the
diagonal of a drawn profile shows those pages. For any other panel the build makes the pages from the panel's file
(`osd_design.made_profile`, `tools/gen_pair.py osd`), by the rules of this page and these:

- Letters: `letters_inter.txt` holds every letter of the pages at every text size from em 16 (`cap_px_min`) to em 35 (the
  cell's largest). The tiles are put together from them without a font renderer; the drawn tiles come out pixel for pixel the
  same (tests/host/test_panel_sizes.py). A page text with a new character needs a new letters file
  (`tools/osd_mockup.py letters`); the same test names a missing one.
- Cell mode 24 x 36, single, always: the player puts texts together in that cell only. On a coarse panel the text is smaller than
  the cell and stands in more space.
- One text size for the menu and the information pages at every orientation, so that they share their letters.
- A panel so dense that the largest text stays near the minimum of 16 arc minutes may go down to `cap_arcmin_dense` (12): 7"
  1920 x 1080, 7.9" 2048 x 1536.
- The stream may be no larger than the committed one of the same menu in bank 2 and in the last pool bank, which hold other
  things too. While it is larger, or a page cannot be made at a size, the text goes one size down.
- On a low panel the short card at 180 degrees may sit up to one margin further in than the margin.

Text sizes this gives (first board, one input, tests/host/test_panel_sizes.py, before the step down for room): 13.3"
1920 x 1080 em 27, 10.1" 1920 x 1200 34, 10.1" 1280 x 800 23, 15.6" 1366 x 768 17, 9.7" 1024 x 768 20, 19" 1280 x 1024 16.
Refused: 800 x 480, 1920 x 515 (the menu does not fit) and more than 2048 lines (the OSD's vertical position ends there).
No such panel has been seen by eye.

## Font

Inter Regular 4.1 (SIL OFL 1.1, `third_party/inter/`: licence, copyright line, font file hash), 2-bit anti-aliased
(4 levels), FreeType light hinting. 2 bits, not 4: each cell picks its own 4 colours, so the states below need no
extra ramps, and a 24 x 36 tile costs 72 words, not 144 (in the specimens of the earlier font work 2 and 4 bits looked
alike from a capital height of 26 px; small panels use 12 x 18 cells where 4 bits would fit and is a later option).
9 x 18 1-bit stays only as the fallback of a chip without multi-bit glyphs.

Proportional text on fixed 2-bit cells: every label is rendered whole into a strip and cut into cell-wide tiles
(`('s', text, em, align, i)`); a label that is right-aligned is rendered flush right in its tiles. Live numbers use one
centred digit per cell (`('d', digit, em)`) in a fixed count of digit cells (unused leading cells are clear blanks),
plus text strips (unit, separators), so a value change rewrites map words, never glyphs. Every choice of an enum item
has its tiles loaded with the page.

Where tiles come from: the firmware build does not run FreeType. A host step renders the tiles of one panel profile,
`tools/osd_mockup.py tiles PROFILE A spec/osd/tiles_PROFILE_A.txt` (font from `$SILMA_INTER_TTF`, hash checked),
and the file is committed per profile with the OFL notice in its header; the build reads the committed file of the
board's profile and fails when it is missing. The tile file header records the FreeType and Inter versions.

## Memory (limits.tsv: 10240 words for row commands, map and glyphs)

- only the SHOWN page's tiles are loaded. A page change (and an orientation change) turns the OSD off, loads
  the next page's map and tiles, and turns it on again: no tearing, no double buffer (the bench page uses about 10000
  of 10240 words; two pages do not fit). The largest page bounds the memory.
- A page holds the tiles of every value its items can show (enum choices, digits, the five slider tiles) and tile slots
  for the widest text of its bottom line ("Bottom line"); every text of it is loaded into the same slots.
- Headroom (`style.tsv sram_headroom_words` 216 = 3 tiles of 24 x 36, 2.1 %; 48 in the image with three inputs, `sram_headroom_dp_vga_words`): every page of the worst key
  set x orientation x edit state leaves at least 216 words free, so a longer string or one more tile shows up as a
  build error while there is still a margin, not at the last word. Build error when the largest page's tiles + map
  exceed 10240 - 216 words or 256 tiles (2-bit index range). Over the memory, the text first shrinks one pixel at a
  time towards the readable minimum, then the page tries its short forms (`menu.tsv label_short`, short hint); over
  the viewer, the short forms come first. Before smaller text two steps are tried: the last row in its short form (`Back` for
  `Back (or hold)`), then, on the pages Signal and About, one short name after another, the one that saves the most cells first
  (`osd_design.short_steps`) [a name in full words is worth more than one word saved in all of them]. The host test
  prints the worst case of every profile.
- The words are counted as the generator makes them: equal pieces of two texts share a tile (`osd_design.page_tiles`), and at
  90 / 270 every map row has a word for each column of the card (`osd_design.map_words`), which is the larger map.
- Open (menu UX review 2026-12-16, H6): this check counts glyph slots and map words only. The stream generator
  (tools/gen_osd_page.py) also needs room in the bank 2 part of
  the stream and room in the tile pool banks, and refuses on the bench profile three key sets this check accepts
  (rocker5: pool banks, buttons3: bank 2, buttons5; rocker3 and buttons6 build; tried before 2026-12-29). Until the
  layout uses the stream's own checks, a change that grows the text or the records is proven by a stream build
  (`tools/gen_osd_page.py --tiles`; to try another key set, set it in the board's file in hw/boards/ in a scratch copy).
- The bench panel's pages since the page tree (2026-12-23): every page in its long forms at em 33. SRAM words of 10024
  (10240 less the headroom), with `osd_design.layout_pages`: Silma 4650 (DP 5961, audio 5021), Picture 9235, Colour settings 7175 (with the row HDR 7760), White balance 7359, LED
  9628, Menu 7227, Settings 5420, Audio 4043, Panel & system 9281, refused card 5627. Signal is the fullest page since it has the
  row Scan (2026-12-30; map at 90 / 270 counted): 9985 (DP 9697, with VRR 9827), with short names. One long settings page had
  needed short forms (`Sharp`, no "hold back" in the hint). The row
  Colour holds the tiles of its shown name only, the others load when they are wanted (README.md "Loaded names"). A choice
  of one digit (Sharpness 1 .. 4) is drawn with the digit cell of the number rows, centred in its cell, so it needs no tile
  of its own.
- Flash: every tile set the build ships (`osd_design.flash_sets`): the landscape set (0, and the chip-rotated 90 / 270
  when the portrait tiles are equal) and the portrait tiles not in it, each tile once (no turned set: the 180 page
  turns the upright tiles at upload), for every key set (a build ships the board's one; the worst counts). Raw `tiles x 72 x 3` bytes each in 24 x 36
  mode; in flash zero-run packed (tools/gen_osd_page.py zr_pack), a text as letters (README.md "Text from single
  letters"). The host test checks what the bench profile needs with the worst key set against the pool banks
  (`budget.toml bankN_*`, `osd_design.flash_check`): the tiles that are no text and all letters and texts; the page
  programs come on top (tools/gen_osd_page.py stops a build whose stream does not fit).

## Grid and spacing (em = item text size)

| what | value | note |
|---|---|---|
| line pitch | 1.6 em (at least the cell height, at most the chip row height 64, limits.tsv "row height") | row height = pitch: text in the cell, the rest is space |
| panel padding | 1.0 em sides, 0.8 em top and bottom | split optically, see "Vertical metrics" |
| label to value | at least 2 em | values right-aligned |
| panel width | 20 em, pages and cards | "One width" |
| title gap | +0.5 em under the title | |
| group gap | +0.35 em | above the information pages and above Back / Exit ("Page tree") |
| bottom line | 0.4 em above, item size, dim | "Bottom line"; short form on narrow panels |
| icon | one cell, 0.45 em before the label | first page only ("Icons") |
| every gap between rows | at least 10 lines | a lower map row takes all text away at 90 / 270 |
| the map row before a row of text at 90 / 270 | at least 16 lines on the bench panel | a lower one draws other pixels in that row; the generator joins a gap row to the rest of the row above it |
| a row above the cell height | cell height, or cell height + 10 and more | at 90 / 270 the lines below the cell are a map row of their own (as above) |
| margin to the panel edge | max(1.5 em, 3 % of the shorter side) | floating card |
| corners | panel 0.75 em, pill 0.45 em, rounded to the chip sizes 8 / 16 / 32 | windows 0 and 5 |

`style.tsv` gives the reason of every number.

### Vertical metrics (the quick card text sat high)
- Cell: the text tile, cell height lines; the glyph baseline sits where the ink span of the menu characters is centred
  in the cell (tools/osd_design.py baseline_row). A row of line pitch height shows the cell at its top, the rest of the
  row is space below the cell.
- Optical centre of a row = the middle of the Inter cap height (baseline - cap / 2), not the cell middle. The slider
  track and the selection pill are centred on this line (one line for label, track, value and pill).
- Card padding is optical: the gap from the card top to the cap top of the first row equals the gap from the baseline
  of the last row (hint or item) to the card bottom. The card keeps its height (2 x 0.8 em around the rows); only the
  split between top and bottom moves. Rounding leaves at most one line of difference (bottom side).
- Compact edit card (USER Amendment 15; since 2026-12-29 with the bottom line in the row under it, "Bottom line"): the item's row alone, centred on the item's optical line (the cap middle
  of its first row; a stacked slider item half a row lower) with the card padding of the page split around it; the
  row in the normal state, no pill ("Highlight only in the menu").
- Numbers per profile at 0 degrees (lines; generated from style.tsv + Inter metrics, quick card of the bench key set):

| profile | cell | em | cap | baseline | cap middle (track, pill) | track lines | pitch | quick pad top / bottom | optical gap top / bottom |
|---|---|---|---|---|---|---|---|---|---|
| lp097qx1 (bench) | 24x36 | 33 | 24 | 27 | 15 | 11..18 | 53 | 37 / 15 | 40 / 41 |
| p7_800x480 | 12x18 | 17 | 12 | 13 | 7 | 5..8 | 28 | 24 / 10 | 25 / 25 |
| p101_1280x800 | 24x36 | 23 | 17 | 24 | 16 | 13..18 | 36 | 20 / 16 | 27 / 28 |
| p133_1920x1080 | 24x36 | 27 | 20 | 25 | 15 | 12..17 | 46 | 30 / 14 | 35 / 35 |
| p27_2560x1440 | 24x36 | 24 | 17 | 24 | 15 | 12..17 | 36 | 21 / 17 | 28 / 29 |
| p101_1200x1920 | 24x36 | 34 | 25 | 27 | 15 | 11..18 | 54 | 39 / 15 | 41 / 42 |
| p315_3840x2160 | 24x36 | 33 | 24 | 27 | 15 | 11..18 | 53 | 37 / 15 | 40 / 41 |

## Colour

One accent, neutral greys, no gradients, no borders, no bevels, no shadows (`style_palette.tsv`):
card 14 17 1C (the panel, the one blended colour: 85 % opaque, "Transparency"), text F4 F6 F9, dim A0 A8 B4
(values, hints), off 5C 64 70 (disabled), accent 25 63 EB (selection pill), fill 5A 8C F5 (slider fill: a lighter
tint of the accent, base entry 7), track 34 3A 44.
Anti-aliased levels: (clear, 1/3 mix, 2/3 mix, text colour), mixes in linear light over the window colour under the
text (rows 8-15, values in page_hash.md). Chip pairing rule: entries of levels 0 + 3 share bit 3, levels 1 +
2 too, so base colours are 0-7 and mixes 8-15. Level 0 = entry 0 = clear: the cell is transparent and the window
under it shows, so text cells never cover a rounded corner.

### Contrast (WCAG 2 luminance ratio; `style.tsv contrast_*`, checked by the host test)

The floors hold for the opaque card colour (and the accent pill); over a bright picture the 85 % blend of the card
lowers them, which is outside the floor (OF-OSD-ALPHA decides the level). Dim and off text never sit on the accent:
there are no dim / off mixes over the accent in the palette, so a ramp of that pair is a build error (tested).

- Text and values on their background at least 4.5:1 (WCAG AA for normal text; the card floats over any picture):
  text on card 16:1, dim on card 7.5:1, text on accent 4.8:1 (the old accent 40 9C FF gave 2.6:1 and was darkened).
- Accent (pill) on the card at least 3:1 (WCAG non-text contrast): 3.5:1.
- Disabled text on the card at least 3:1 (WCAG exempts it; Silma keeps it readable): 3.0:1 (no margin: a palette
  edit that darkens `off` fails the test).
- Slider fill on its track at least 3:1 (`contrast_fill_min`, WCAG 2.2 SC 1.4.11 non-text contrast: the fill end is
  what shows the value): fill on track 3.5:1, fill on card 5.6:1; selected: text fill on the card-colour track 16:1.
  The accent itself on the track gave 2.2:1, hence the lighter fill tint. The empty track against the card (1.6:1)
  is decoration, and a disabled slider (off fill) is exempt like disabled text.
- Selected row (USER Amendment 7, AUTO osd edit cue 2026-12-14): the empty track against the pill at least 2:1
  (`contrast_track_pill_min`) AND the fill against the track at least 3:1. Computed (WCAG luminance L, ratio
  (L1 + 0.05) / (L2 + 0.05)): pill = accent, L 0.153; fill = text, L 0.913. A track LIGHTER than the pill (the
  "translucent white" idea) needs L >= 2 x (0.153 + 0.05) - 0.05 = 0.356 for 2:1 and L <= (0.913 + 0.05) / 3 - 0.05 =
  0.273 for 3:1: both cannot hold. A DARK track holds both: the card colour gives track / pill 3.48:1 and fill /
  track 16.6:1. So the 16 hashed palette entries suffice (no palette extension, page hash stays v2). The handle
  (text colour) on the pill: 4.77:1. Host test `test_contrast_floors` checks all three and the impossibility.

### Transparency (USER U5 2026-12-16; osd3 ux-look 2026-12-23)

The row "Transparency" of the page Menu has three choices: High = `blend_opacity` 0.85 (the default, the look since
2026-12-15), Low = `blend_opacity_low` 0.92, Off = opaque. The user picks on the own picture what no single number can
give: more of the picture, or more contrast. Contrast over a white picture (the worst case; the blend mixes the card
colour only, text and pill stay opaque):

| Transparency | card over white | text | dim | pill on card | slider track on card |
|---|---|---|---|---|---|
| High | 36 39 3D | 10.7 | 4.8 | 2.2 | 1.0 |
| Low | 26 29 2D | 13.5 | 6.1 | 2.8 | 1.3 |
| Off | 14 17 1C | 16.6 | 7.5 | 3.5 | 1.6 |

[from the level curve]

### Fallbacks if the bench says no

- OF-OSD-TRANSP fails (entry 0 is not clear in text cells): text cells take the colour of the window under them
  (ramps start with the card colour, or the accent in the pill), and the corner rows of the card hold no text
  (padding is larger than the corner radius already), so the card still has round corners.
- No blend (Transparency Off, C5 0D 00): the card is opaque (opacity 1.0); nothing else changes.

## States

| state | label | value | slider | marker |
|---|---|---|---|---|
| normal | text | dim | track, fill-tint fill | - |
| selected | text on accent | text on accent | card-colour track, text-colour fill | accent pill (window 5) behind the whole row |
| editing a value | text | dim | track, fill-tint fill, text-colour handle at the fill end | NO pill (rule below); the handle; the OTHER rows' labels take the dim colour (map words only); no blinking |
| disabled | off | off | track, off fill | - |

Highlight only in the menu (21:43, osd3 track: "en halua korostusta ollenkaan muualle
kuin menun puolelle"): the accent pill marks ONLY the cursor row of a menu list (state selected). A value being
adjusted (the editing state of the full page, the compact card, the quick card) has NO pill and no accent
colours (no text on accent; the slider fill keeps its normal tint), whether it was opened by a centre press from the
menu or by a side press with the menu closed. On the full page the handle at the fill end is its only marker;
the compact and quick cards show the adjusted row alone and draw no handle (osd3 p3). The "editing a value" row
of the table above follows it: the edited row
keeps the value and slider colours of the normal state, its label stays text while the other labels dim. The compact
card shows its row in the normal state with the pill off, so the quick card (state normal) and the compact card of
Brightness are one picture in one box (BL-185 item 4). [USER; osd3 p3: tools/osd_design.py item_roles / list_scene,
tools/gen_osd_page.py edit_page / compact_scene, ip/osd vrec_look (no row counts as selected while a value-edit
state or a compact card is up: the value records draw the not-selected look, VALUE_FIELDS alt); proofs
tests/host/test_osd_design.py PINNED_EDIT*, test_gen_osd_page.py test_card_compact, test_osd_player.c
test_edit / test_compact_look]

Cursor moves (BL-185 item 3): the cursor reaches every item the firmware menu can select, not only the menu.tsv
`selected` row. A move rewrites only the two rows' map words and the pill window, no tile upload (README.md
"Select records").

Page fades (USER Amendment 17, 2026-12-15): a page fades in over fade_in_ms and out over fade_out_ms (style.tsv),
the whole OSD, text too, at one ramped level with an ease-out curve (fast first), in steps of fade_step_ms; then
the card blend again. Each level goes in during the vertical blank, so every frame shows one level, never a frame
mixed from two (README "Fade timing"); a frame shows the step the time has reached, so a fade keeps its length at
any rate. The times are short (the menu came and changed too slowly): at 30 Hz a page fade is three
levels, a fade-through two each way. A key
press during a fade ends it at once (no queued animations).

Fade-throughs (BL-185 item 5, osd3 track): the change between the menu list and the value-edit state or the compact
card (both ways), and a page change while the OSD shows (a menu page over the quick card or the signal card,
another page of a shown menu), is a fade-through: the OSD fades out over xfade_out_ms, the change is written while
the overlay is off, and the new state fades in over xfade_in_ms (style.tsv; the page fade curve, faster). Such a
change rewrites whole rows, windows and the card's place, far more than one vertical blank holds, so a change
written on a shown page tears; under the fade nothing half-written is ever seen. A key press during a fade-through
ends the running fade at once, and the change itself still plays. A page change builds the new page under the fade
("Memory" above: one page's tiles fit), so its overlay stays off for the build too. Everything else has no
animation: a value, a cursor move and the quick card's value change at once.

## Page tree (U3 / U5, 2026-12-23, 2026-12-28; `menu.tsv`)

The menu opens on the page `Silma`: first what is changed often, each with its value, then the doors to the rest. No
setting has two places, but for Brightness, which the closed menu changes too. A page is at most three doors from the first
one [BL-602; before, the first page was a list of doors only and Brightness took two more presses].

| page | rows |
|---|---|
| Silma | Brightness, Volume (images with the audio output), Input (DP builds: Auto, HDMI, USB-C), Picture size, Colour mode; the doors Picture, Settings, Signal; Exit |
| Picture | Contrast, Sharpness, Gamma, Saturation, Hue, the door White balance, Reset picture; Back |
| White balance | Temperature, Red / Green / Blue gain, Red / Green / Blue offset, Reset white balance; Back |
| Settings | the doors Source, Sound (images with the audio output), Menu, Status lights (boards with LEDs), System; Back |
| Source | RGB range; HDR (images with the audio output); VRR, AMD VRR (those and a board with a frame memory); Motion start (an interlaced picture out of a frame memory: README.md "Page of an interlaced input"); Turn picture (any other input, with a frame memory: README.md "Page Source with a frame memory"); Back |
| Sound | Output, Mute; Back |
| Menu | Rotation, Position, Transparency, Close after (10 s, 15 s, 30 s, 60 s, Never), Notifications; Back |
| Status lights | Brightness, With picture, No picture; Back (`../led_menu.md` "Page and rows") |
| System | Rocker direction, Power saving, the door About, Reset all settings; Back |
| Signal, About | read-only lines; Back |

- The words say what the user sees, not how it is made: `Picture size` and not Aspect, `Colour mode` and not Colour, `Fit`
  and not Keep. `Source` is the device that sends the picture, `Input` the connector it comes in by.
- The row Volume is in force while Sound / Output is On; it can be set before [a second program of the page without the row costs 10 KB].
- A page row ends in a dim `›` at the value edge; it opens the page whose title is its label (`../keys/README.md` "Page row
  and Back row"), so the name the user chose stands on top of the page that comes.
- The last row of every page is the way out: `Exit` on the first page, `Back` on the others, also on the read-only pages,
  which are built with it selected. BACK (the held press) does the same from any row, and a key held `menu_close`
  (`../keys/timing.tsv`) closes the whole menu from any page.
- A small gap (`style.tsv group_gap_em` 0.35) sets the doors of the first page and the way
  out of every page apart from the rows above: the eye finds the last row without a line or a second colour.
- Every menu page has the width of section "One width", so the card does not jump from page to page.
- A page is built with the row that has a value-edit state selected (Brightness, Volume, Position), else with its first
  row; the menu selects its own first row before the page shows (README.md "Select records").
- A row comes with the code that takes its value, never before it: a row that does nothing is worse than a missing one

## One width (USER U9 2026-12-16; osd3 ux-look 2026-12-23)

Every page of the menu and every card (quick, compact, signal, no signal, reset, refused) is `menu_w_em` 20 em wide, so
nothing jumps when one takes the place of another; only the height follows the content. When a page of the set needs
more, all pages of that set take its width (`osd_design.build_mode`, second pass). The menu pages and the live set
(info pages, signal cards) are laid out apart, so on some panels the two differ by a cell or two; on the bench panel
both are 666 px. A viewer narrower than 20 em gets the least width its rows need.

The signal card therefore shows the resolution and the refresh in two rows, `HDMI` / `2048 × 1536` and `Refresh` /
`59.94 Hz`: in one row they needed 786 px, and the menu at that width put labels and values too far apart.

## Navigation and keys

The bench board PCB800869 has key set **rocker3** (a 2-way rocker with a centre press; its file in `hw/boards/`
is the build's source, and `tools/osd_design.py` takes the default key set of a board from it): UP / DOWN move, the
press opens a page or starts the change of a value (rule 7), held = back one page / close, held on = the whole menu
closes; an idle menu closes after the time of the row Close after of the page Menu
(`../keys/README.md` "Idle close"). The way back stands in the last
row, `Back (or hold)` ("Bottom line"). The bench pins and mockups use rocker3.

The menu sees only logical events (MENU, UP, DOWN, LEFT, RIGHT, OK, BACK, POWER); each board names its key set in
`hw/boards/<board>.conf` (`../keys/keysets.tsv`: rocker5, rocker3, buttons3, buttons5, buttons6). The menu states and the
fallback rules for the smallest key sets are in `../keys/README.md` ("Fallback rules", rules 1-7): without LEFT /
RIGHT, OK starts editing a value and UP / DOWN change it, OK or BACK leaves; without a BACK key, a long press of OK is
BACK; with three buttons, + is UP, - is DOWN and the menu key is OK (held: BACK). Every key set reaches every page,
row and value (proved by tests/host/test_osd_menu.c).

No silent choice (osd3 track: the row now called Rotation did nothing on the release image): a press on an
enabled row always does something the user sees; the menu never offers a choice that is then refused. A value row
opens its edit state (rule 7); there a choice its consumer refuses in this build (Rotation 90 / 270 did so in release
builds until 2026-12-18) is skipped in the direction of the step, so the steps go over the choices taken only; when no other choice is taken the row keeps its value. [USER;
svc/svc_menu.c choice_put; proof tests/host/test_svc_menu.c test_every_row: a press on every enabled row with 90 /
270 refused]
The row's text follows the choice taken: every enum row the firmware menu enables has a value record in its page
program at every orientation (tools/gen_osd_page.py ENUM_SETTINGS), so the row never keeps its built text while the
setting has moved on (it said 0° at 90 / 180 / 270 until 2026-12-18). [USER; proof tests/host/
test_gen_osd_page.py test_fw_enum_rows_have_records, test_svc_menu.c test_every_row]

Hint line: generated from `../keys/hints.tsv` for the board's key set and the menu state (list / edit), never fixed
text (`menu.tsv` hint row `{keys}`). Arrows are glyph names there (`{up}` ...), drawn as the font's arrows. The short
form is used when the long one does not fit the card or the memory.

### Bottom line (BL-602, 2026-12-29)

- The last line of a menu page says what the row under the cursor is for, one short sentence. It comes when the viewer rests on a
  row for a quarter of a second and goes with the cursor: a walk through the rows shows none and waits for none.
- While the value of a row is changed the keys that change it stand before the text: "{up}{down} Lower = warmer. Changes gains". A
  row whose choices do different things says what the choice shown does, a new text for each choice (`lines.tsv` column
  `choice`): on Picture size "Whole picture, right shape", on Colour mode "Yellowish, for the evening".
- `lines.tsv` has the sentence of every row. A row without one fails the build, so does a row with texts for some of its choices
  only, and a sentence wider than the card.
- The compact card of a picture row has the same line under the row, so the card says what the setting does where its
  effect is watched. The brightness card of the closed menu has none.
- The row Back names the held key that does the same from any row (`hints.tsv` state `back`: `Back (or hold)` on the board's
  rocker). The first page has Exit and no such words.
- Words of the sentences: what the viewer sees, never a signal name; `50 = as it comes` names the value that changes nothing;
  `Press = use` stands where the value is in force at the press only (spec/keys/README.md "In force at the press").
- How it is drawn: README.md "Bottom line".

## Sliders

Every number item (Brightness, Contrast, later volume ...) shows a horizontal slider WITH its number; enum
items (Colour, Input, Aspect, Rotation, Sharpness ...) keep text values; Position shows a picture ("Position" below).
The rows of the page White balance are numbers without a slider (menu.tsv vkind `plain`): a page has bar windows for two
sliders, a slider beside the longest label would make every page of the menu 72 px wider ("One width"), and the picture
beside the card shows the effect. Each is changed on its compact card, like the second slider of a page. The row Temperature shows kelvin: the value counts hundreds, and the unit `00 K` begins with
two zeros, drawn in digit cells so that they stand like the digits before them.

- Track: dim (`track`), thickness 0.22 em made even, centred on the middle of the capital letters of the row. Fill:
  `fill` (the accent's lighter tint, 3:1 on the track) from the left end up to the value. No handle in the list
  state (the fill end and the number show the value).
- The fill is a WINDOW over the characters (README.md "Windows over the characters"; osd3 p6c 2026-12-19), so it ends
  at any pixel: windows 2 and 8 for the number items of a page in menu order (two at most, build error), between the
  two round ends of the track, which are tiles. Tiles of a track: left end and right end, each empty or in the fill
  colour, and an empty middle = 5 per page, whatever the value step.
- Fill end (`osd_design.bar_px`, the player's rule, integers): nothing at the least value, the whole track at the
  greatest, every value between them on the straight part: round end + round half up of (value - min) / (max - min) x
  (track - 2 round ends). So each 1 % step moves it, also next to an end (2-3 px on the bench panel's 240 px track).
- Edit cue (USER Amendment 7, AUTO osd edit cue 2026-12-14): in value-edit state the edited slider has a
  handle centred on the fill end (kept inside the track ends): an upright bar, window 9, above the fill
  (`slider_handle_w_em` 0.18 x `slider_handle_h_em` 0.67 em made even, at least the track + 4 lines high; 6 x 22 px at
  em 33), level 3 of the slider ramp = text colour; the other rows' labels dim (text -> dim, 16.6:1 -> 7.5:1 on the
  card). It moves with the fill, pixel by pixel. Before p6c it was a round thumb of tiles in half-cell steps; a
  window other than 0 and 5 has no rounded corners, so a round one cannot move by single pixels. [osd3 p6c]
- Glide: a new value shows its number at once; the fill end (and the handle) goes there in short eased steps, one at
  every display frame edge: each step a third of the way left, at least a pixel (`slider_glide_div` 3), as many steps
  as 16 ms parts of the time passed (`slider_glide_ms`), so it takes the same time at 30 and 60 Hz: 80 % of the way in
  about 60 ms, a 1 % step in two or three frames, the whole track settled in about 200 ms. A new value on the way
  turns the glide. Steps fall on the frames of the brightness ramp, so bar and backlight move together. Hidden, in a
  page that fades in, or with the backlight off, the fill end is at its value at once. [osd3 p6c; README.md "Slider glide"]
- Round ends: radius = thickness / 2 with the corner rule of the windows (`corner_cut`), so the track ends look like
  small copies of the card corners.
- The in-row track is at least `slider_cells_min` 5 cells and 7 em long; its length does not depend on the value step.
- Number: right-aligned at the card's right text edge, in its fixed digit cells + unit, as exact value.
- Drawn at run time (silma-osdnum 2026-12-16): the stream holds no cells per value. A number item's record holds the
  SRAM word of each track and digit cell, its glyph numbers (digit 0-9, blank, the five slider tiles) and its bar
  record (window, axis, track box, colours); the player composes a value's cells (ip/osd osd_value_cells) and its
  windows (ip/osd/osd_bar.c) from them. The generator proves both rules on every value of every orientation against
  the page image and the scene's windows (`gen_osd_page.compose_cells`, `bar_words`).
- Layout: label left, slider in the middle, number right, in one row when the card can be that wide on the viewer
  (label + 0.75 em + track + 0.75 em + number); else the slider takes its own row under the label, as wide as the
  card text area. `osd_design.list_scene` decides per page from the available width (viewer minus margins).
- Selected row: the pill covers the whole row, slider and number included, on a page as on every other row. The slider's
  track takes the card colour and the fill the text colour on the accent pill (text on
  accent 4.8:1, card on accent 3.5:1). An edited row has no pill: track and fill as in the normal state, the handle in
  the text colour ("Highlight only in the menu").
- Value change: rewrites only the digit cells of that row that change, the bar window, and a round end when it fills
  or empties (no tile upload); `osd_design.value_change(scene, label, value)` lists them (row, cell index,
  new cell) for the driver generator, and the host test proves that writing them gives the page of a fresh layout at
  the new value (every value, up and down). A value outside min..max is a build error (the menu clamps first; an
  empty range min == max too). A key repeat (125 ms, `../keys/timing.tsv`) rewrites at most cells + digits words.

## Variants and the default

A floating card is the style (confirmed by the user 2026-12-14). B (edge rail) and C (bottom bar) were dropped from
the tools (they would need their own slider, edit-state and hint layouts and tests; the user kept them only if
they cost nothing). Their earlier mockups stay in the run's mockups directory for reference.

## Orientation (0 / 90 / 180 / 270)

The source sends an already turned picture; only the OSD turns. The layout is built in the viewer frame: 90 / 270
swap the panel's width and height (portrait page set, its own fit and memory check), 0 / 180 use the landscape set.
180 is done in software (`osd_design.scene_180`): rows and cells reversed, tiles turned by 180 (a tile set of its
own), a clear blank in front of each row so it ends at the card edge, a row taller than the cell split into a clear
row above + a cell-high row, windows mirrored with their corner bits swapped. The host test checks that this page
renders exactly the turned picture. 90 / 270 use the chip's auto rotation (no double size). Every image starts at 0
(`OSD_ORIENT_DEFAULT`); the row "Rotation" of the page Menu changes it at once. Both page sets
must fit, otherwise the build fails. Every build takes all four (release since 2026-12-18: the value-edit state and the
compact cards play in a font library turn cycle at 90 / 270, README.md "Rotation"), so the item cycles 0 / 90 / 180 /
270, and its text shows the orientation taken (an enum value record, map words only: the four choices' tiles stay
loaded at every orientation).

## Position (a setting; default chosen by the main session)

Row "Position" of the page Menu: one of nine presets relative to the VIEWER (`osd_design.PLACES`, setting value = index):
top-left, top, top-right, left, centre, right, bottom-left, bottom, bottom-right. No free pixel position: every
preset is universal across panels. The card keeps the margin (`margin_em` / `margin_share`) from the edges it is
anchored to and is centred on the other axis. Presets follow the orientation: the viewer box is placed first, then
turned to the panel frame (after a 90 degree turn "right" is still the viewer's right). The position registers
take the panel-frame top-left corner of the turned card (spec/osd/README.md "Position",
); the horizontal corner is rounded down to `position_step`, up when that would eat the left
margin, so a card edge can be up to 3 px further in than the margin. Every preset x profile x orientation x page
must fit (build error otherwise; the host test loops all). A change while the menu is open moves the card at once:
position registers only (ip/osd `osd_page_move`), the same tiles, map and windows. The shown card fades out, moves with
the overlay off and fades in at its new place (README.md "Position"), so no frame shows it cut or in two places.

The row's value is a picture, not a name: a small screen outline with a filled mark at the preset's place (two cells wide
and one row high, drawn by `osd_design.place_tile` in the row's own colours). Nine names would cost the tiles of nine
words, and "bottom left" is slower to read than a mark in a corner. The picture is in the viewer frame, as the
presets are. OK opens the row's edit state as on every value row (`../keys/README.md` rule 7): the pill goes, the other
labels dim, UP / DOWN step through the presets with the card moving at every step, OK or BACK end it.

A compact card is a part of the plane of the page its row is on. At 180 / 270 the rows below its item come first in that plane,
and the origin registers hold no negative value. So at 180 those hidden rows are folded to 2 lines per map row
(tools/gen_osd_page.py `compact_fold`: row heights only), and at 270, where the remap draws no such low row, the remap
walks only the rows down to the item and one row of the card's padding (`compact_cut`, spec/osd/README.md "Rotation").
The card keeps the margin of its preset like the quick card (it sat up to 376 px too high). The signal
card without its row Scaler delay (Notifications On, not On + delay) has no such fold: at 180 / 270 it may sit up to a quarter of the margin further in
(5 px on the 13.3" 1920 x 1080 panel, 0 on the bench panel). A hidden row draws nothing, whatever value it shows: every value cell
of the other rows is blanked, also the cells only a longer value than the built one fills.

Default `style.tsv osd_position` = bottom_left (right, vertically centred, before). A board whose settings
hold a place keeps it: a place the user chose cannot be told from the old default.

The row Notifications ("Signal card" before, a name nobody looked for) switches the three cards that come by
themselves: the signal card, the No signal card and the refused card. Cards that answer a key come always: the quick card, the
No signal card after a key wake, the reset card and the cards of the first start.

## Quick card (rocker +/- with the menu closed)

A small brightness-only card (menu.tsv page `quick`: label, slider, number; no title, no hint) shows while the
closed-menu rocker changes the brightness and hides `quick_hide` of spec/keys/timing.tsv (the one source of this time) after the
last step. Its own default place is
`quick_position` = bottom (centre), like the volume / brightness card of phones and desktops. The other cards always share
it: the signal, No signal, refused and reset cards and the compact edit card [the setting that put them at the place of the menu went with BL-602; its record byte counts the cards of the first start now]. The compact card could stand at any of
the nine places (tests/host/test_gen_osd_page.py test_card_compact_places: 7 panels, 4 orientations), but at a top place at
0 / 90 degrees lower than the margin, for the page's rows above the edited one come first in the OSD memory and the origin
holds no negative value. Its value and range are those
of the first page's Brightness (tools/gen_keys.py checks the range). Its tiles come from the same tile pool (no
tile of its own); the OSD memory headroom and the bank 2 room are checked with it on every profile.

One box with the compact card (USER U9 (a) 2026-12-16, menu-ux REVIEW.md M11): the quick card is as wide as the
menu pages and the compact edit card is as high as the quick card, so going from the quick card to the compact edit
of the same Brightness keeps the box (width, place, bottom edge; at 90 / 270 within one position step). The signal
cards have the same width ("One width").

## Info values (info view, signal card, scaler delay)

The pages Signal and About (read-only) and the signal card show the rows of `info_fields.tsv`; values come from
the timing the receiver publishes, never from the EDID. While the page shows, only digit cells and short text strips
change (map writes, no tile load), about twice a second. Formats (digits before / after the point, unit after one
space; `×` between sizes, `/` between totals, `·` between two values of one row):

| value | format | example | why |
|---|---|---|---|
| resolution, panel size | whole numbers; an interlaced source has an `i` behind the lines of its whole picture | `2048 × 1536`, `1920 × 1080i` | the way such a format is named |
| scan | word | `Progressive`, `Interlaced` | always there, so the answer does not hang on knowing what the `i` means |
| refresh | 2 decimals, Hz | `59.94 Hz` | tells 59.94 from 60.00; the HDMI clock carries its count step (about 27 kHz), so the second decimal can be off by one hundredth (info_fields.tsv refresh) |
| pixel clock | 1 decimal, MHz, rounded half up | `148.5 MHz` | the HDMI count step is about 27 kHz: a second decimal would be false precision; rounded, never cut (148497 kHz = 148.5) |
| H frequency | 1 decimal, kHz | `67.5 kHz` | |
| H / V total | whole numbers | `2200 / 1125` | |
| polarity | sign per sync | `H+ V+` | |
| VRR (images that follow an HDMI source) | word | `On` | the source varies its rate now; the setting is on the page Source |
| backlight | whole percent | `75 %` | as the Brightness slider |
| scaler delay | 2 decimals ms, whole lines in brackets | `0.15 ms (10 lines)` | |
| no measured timing | dashes | `– × –` | after a loss or with nothing shown the input rows never keep the old digits (info_fields.tsv "No measured timing") |
| not published yet | row hidden | - | a row whose source is open is removed from the page (USER Amendment 16), never a dash or a guess; Mode / Colour / Signal (OF-INFO-HDMI-MODE, OF-INFO-COLOUR, OF-INFO-SIGNAL) return when the receiver owner publishes the facts |

### Live digits (OF-OSD-TNUM, AUTO osd info split + digits 2026-12-14)

- Static numbers (panel size, profile values) are drawn whole inside their text strip, with Inter's own spacing.
- Live digits (values that change while the page shows) sit one per 24 px 2-bit cell, centred in the cell: a 2-bit
  cell has no width field (open fact OF-OSD-TNUM), so the tabular advance is the cell. No 1-bit digits (no
  anti-aliasing).
- A decimal point is no cell of its own: the digit before it is a digit+dot tile ("30.", "98.") so the value reads
  as one word ("30.00 Hz", not "30. 00 Hz").
- A live value is right-aligned as a whole inside the run of cells of its widest value (blank cells on the left,
  never inside the value); the unit strip follows the run.

Scaler delay: the label is "Scaler delay", never "input lag". It is the delay from the input's V sync to the panel's
V sync that the firmware programs (`lib/info_calc` info_scaler_delay()), recomputed at every new plan. The panel's own
response time and the source's delay are invisible to the firmware and are not included, so the time a person sees
is longer than this value. On the signal card the delay is a setting ("Notifications" On + delay, default off).

Signal card: input and resolution, refresh (`HDMI` / `2048 × 1536`, `Refresh` / `59.94 Hz`) for about 3 s after every new lock
or mode change (not on a glitch or tune return of the same picture), setting "Notifications" On / Off (default On,
USER Amendment 10; release builds booted it Off until 2026-12-19; spec/osd/driver.tsv card_default_release /
card_default_debug), at the quick card's place. Vertical placement (USER
2026-12-14): equal padding above and below; the text row is centred on the card by its optical centre (the middle of
the cap height of the text, not of the cell), any slider track on the same line.

No signal card: `HDMI` and `No signal`, at the same place and with the same setting as the signal
card, `nosignal_card` (spec/power/pwr_timing.tsv, 1 s) after the picture went. It stays until a picture (its signal card
takes the place) or until power saving turns the panel off (BL-602; before that it went after 3 s and left a black panel
with no word). In DP builds the label is the input select: `HDMI`, `USB-C`, or `HDMI/USB-C` with Auto [a value record holds 16 cells, so no spaces and no `+`]. With one of two inputs chosen the display looks at that one only, so the
card has one more line, how to get to the menu to change it (`../keys/hints.tsv` state `input`); with Auto, and in
one-input builds, the card has no such line. Not over a shown menu, and not with the backlight off (a start without a
source). The wording names no reason: a pulled cable and a source that sends nothing look the same to the firmware
(spec/power/power.md PWR.5V, PWR.CLK). An input outside the mode list is a signal, so it never shows the No signal
form. The same card's last form, `Settings` and `Defaults`, answers a settings reset (spec/keys/README.md
"Settings reset at power-on") and goes after 3 s.

Refused card (design:refusal-card): `HDMI` (the shown input) / `Unsupported`, `Resolution` / `2048 × 1536` and `Refresh`
/ `100.00 Hz` (as measured), the range the display takes, `Accepts` / `23.00 - 75.00 kHz`, and the line `Set the source
to another mode`, after a new lock or mode the mode policy refused; in the signal card's place and with its setting; with
the backlight off it waits for the light. It stays like the no signal card. An input outside the mode list, which is not
measured, has dashes for the size and the rate. The range row reads `Accepts` with its unit, Hz for the refresh rate and
kHz for the line rate; `Size limits` and `Total limits` in whole pixels and lines have no unit; `Timing` has a dash, when
no range explains it. The range is written with `-`: the font has no en dash tile.

A card that stays gives way to the menu, to the quick card and to the reset card, and comes again half a second after
they went, unless a picture came meanwhile. The firmware looks twice a second whether it is still true (`svc/svc_osd.c`
stay_true()).

## First start

After the first power-on of a board, and after every settings reset, three cards come once a picture is on the lit panel, in
place of the signal card (after a reset: after the reset card). A menu drawn sideways or a rocker mounted the wrong way
round is then set right by a push, without a menu to read (`svc/svc_start.c`):

| card | text | place | keys |
|---|---|---|---|
| 1 | `Is this text upright?` / `Yes = press   No = push the rocker` | centre | a push of either side turns the card a quarter turn (Rotation), a press keeps it |
| 2 | `Push the rocker up` / `That side = top.   Press = skip` | centre | the side pushed becomes up (Rocker direction); only on boards with a rocker |
| 3 | `Ready to use` / `Press = menu   {up}{down} = brightness` | quick card place | goes after 6 s or with the first key, and that key acts: the viewer tries what the card says and it works |

The second lines are texts of the key set (`../keys/hints.tsv` states `upright`, `side`, `closed`), so a board with buttons names its
buttons. Nobody answers for 15 s: the card goes, comes once more at the next start and then never (a display built
into something without keys in reach shows it twice). The store value `start_cards` counts this; it is written as the card
comes, so a power cut before an answer is no answer. A dark panel ends the cards. No other card comes over them. A DEBUG
image shows them only after a settings reset: a measurement would find them on its picture. A wrong answer can be mended in
the menu: Menu > Rotation, System > Rocker direction.

## Portrait and small panels

Narrow viewers reflow: the slider moves under its label, then short labels and the short hint (`menu.tsv
label_short`, `hints.tsv text_short`), then smaller text down to the minimum, then a larger cell mode; the text never
goes below the minimum.
