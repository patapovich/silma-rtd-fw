<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Aspect setting: how the picture size is chosen (design:aspect)

The aspect setting chooses which window of the panel the input fills. Every mode goes through the same line-buffer
mode policy (lib/mode_policy, design:mode-policy): the setting only changes the *requested* window; the policy then
finds the best window the line buffer can show and grades it. No mode is refused because of the setting: an input
the policy can show under one mode it can show under every mode (the requested window only moves the grade).

## Values (spec/video/policy_limits.tsv aspect_*)

| id | name | requested window |
|---|---|---|
| 0 | Full | the whole panel (stretch) |
| 1 | Keep aspect (Auto) | the largest centred window with the display aspect of the source (pillar box / letter box); default (aspect_default) |
| 2 | 1:1 | the captured size unscaled (pixel repetition removed), centred; an odd size is rounded to the nearest even size, half to even as the reference model (one pixel or line scaled); a source wider or taller than the panel is cropped at the centre, never scaled down |
| 3 | Integer | height N x lines, N = the largest whole factor with N x lines <= panel height; width from the display aspect (as Keep aspect) |
| 4 | Integer square | height as Integer; width N_h x captured width, N_h = round(N x pixel aspect), lowered until it fits the panel width |
| 5 | Zoom | as Keep aspect; when the line buffer cannot keep the aspect, the panel is filled by cropping the sides of the source (its centre, e.g. 75 % of a 16:9 width on the 4:3 panel) instead of the squeezed whole picture; full height; works with every source |

Integer and Integer square with N x lines odd crop one line (window heights are even). If the next factor N + 1 fits
with at most 10 % of the lines cropped, that crop is a candidate too (counted as crop in the grade). A source taller
than the panel (N = 0) is planned as Keep aspect.

Integer and Integer square are built with the flag `aspect_integer` = 1 (spec/video/policy_limits.tsv; USER
2026-12-16: in the shipped image). The integer request and grade take ~1.3 KB of code bank 4 next to the OSD tile
pool; lib/video_timing moved to code bank 5 to make the room (docs/banking.md). With the flag 0 both ids are accepted
and planned as Keep aspect (the host tests then compare the integer vectors to the Keep aspect decisions).

## Display aspect of the source (DAR), in this order
1. HDMI AVI InfoFrame picture aspect M1:M0 (data byte 2 bits 5:4, CTA-861): 01 = 4:3, 10 = 16:9
   (spec/video/avi_fields.tsv pic_*). The receiver passes the field as read (policy_limits pic_*: 0x10, 0x20);
   00 (no data) and 11 (reserved) count as not sent. A DP input has none.
2. SD formats (480 / 486 / 576 active lines with 704 / 720 captured pixels): 4:3.
3. Low-resolution sources (at most 300 active lines): 4:3.
4. Otherwise square pixels: captured width : active lines, of an interlaced input those of both fields.

The active format (R3:R0, A0) and bar data are not used yet (later: a capture crop before the request).

## Line-buffer limits that decide the result
Frame sync fixes the vertical scale S = window height / captured lines to a narrow band: DV total = V total(in) x S
must reach the panel's DV floor and stay under its line-rate and V-blank limits (spec/video/panel_limits.tsv).
Horizontal sizes are free. So:
- Keep aspect of a 16:9 source with a standard timing (720p, 1080p) cannot letter box out of the line buffer: the policy's
  fallback is the whole panel (grade "reshaped", same window as Full). With the tall-blank 1080p60 timing of the EDID (V
  total 1500) the 2048 x 1152 letter box is exact. A board with a working frame memory letter boxes the standard timings
  too: "Out of the frame memory" below.
- 1:1 is exact only when the source V total reaches the DV floor (native 2048 x 1536; 1920 x 1080 with V total
  1560). Otherwise the smallest window in the band with the aspect kept is shown (grade "resized"). Of a source larger
  than the panel the middle is shown, 2560 x 1600 cut to the pixel on both boards (on the RTD2556T,
 on the RTD2556VD). A cut picture that is scaled too (3840 x 2160, 1536 x 2048) begins at the right
  line and pixel as well.
- Integer is exact where N x lines is in the band: 640 x 480 and 720 x 480 (3x), 320 x 240 (6x), 1024 x 768 (2x).

## Out of the frame memory (RTD2556T board)
Where the line buffer would change the shape of the picture (grade "reshaped" or worse) and the setting asks for the
shape, an image with a working frame memory shows the asked window with bars above and below:
`lib/mode_policy.c` `own_lines()`, `POLICY_OWN_BARS`. The picture is written into the memory as it comes in and read in less
time, so the panel has lines left for the bars. How it is timed: `spec/board/rtd2556t_97.md` "The driver", item 13.

- One display frame for each input frame: nothing is torn, repeated or left out, and one frame is kept, not two.
- Variable refresh works with it from 60 Hz down to 53.3 Hz.
- Delay (reckoned): the picture's last line follows its input at once, its first line comes about 4 ms later than out of the
  line buffer at 60 Hz, 10 ms at 24 Hz. On the average half of that.
- Keep aspect, 1:1 and Integer gain by it. Full and Zoom stay as they are, for the user asked for the whole panel, and
  so does every picture the line buffer shows in its shape ("resized" too).
- The memory's speed is limited, so 1920 x 1080 at 60 Hz is stored with 1664 of its 1920 columns and 1920 x 1200 at 60 Hz
  with 1592; 1080p50 and slower, 720p, 1366 x 768 and 1680 x 1050 are stored whole. No line is lost.
- A source with more lines than the window has (2560 x 1440, 2560 x 1080, 3840 x 2160) gets them too: the scaler takes the lines
  away before the memory, which then holds the window's. Columns stored: 2560 x 1440 at 60 Hz 1416 of the 2048 shown, 3840 x 2160
  at 24 Hz all. Both were whole on the board, still and moving; 2560 x 1080 at 60 Hz has
  1608 columns.
- An interlaced input (480i, 576i, 1080i) gets them too, still or moving. 1080i without a picture aspect in its InfoFrame counts as 16:9.
  Both fields put together have to scale up, so 1:1 and Integer show 1080i as Keep aspect does, 2048 x 1152. All columns are stored.
  1080i and 480i were whole on the board, still and moving, 576i and 1080i50 moving too.
- A picture turned by 180 degrees gets them too. A picture that comes again and again with a fault out of the memory is
  turned over the whole panel instead.
- A source that is on when the monitor starts is shown over the whole panel until the memory is ready, and then with bars.

| input, Keep aspect | without a frame memory | with one |
|---|---|---|
| 1280x720, 1920x1080, 1366x768, 2048x1152 | 0,0 2048x1536 reshaped | 0,192 2048x1152 |
| 720x480, 720x576, AVI 16:9 | 0,0 2048x1536 reshaped | 0,192 2048x1152 |
| 1920x1200, 1680x1050 | 0,0 2048x1536 reshaped | 0,128 2048x1280 |
| 2560x1440, 3840x2160 | 0,0 2048x1536 reshaped | 0,192 2048x1152 |
| 2560x1080 | 0,0 2048x1536 reshaped | 0,336 2048x864 |
| 1080i; 480i and 576i with AVI 16:9 | 0,0 2048x1536 reshaped | 0,192 2048x1152 |

## Grades (as the policy reports them, lib/mode_policy GRADE_*)
exact (window as requested), near (within 3 %, silent), resized (aspect kept, other size), reshaped (the fallback
style: the panel width, aspect changed), last (anything else that still shows the picture).

## Changing the setting
A new value posts EV_DISP_ASPECT to the display service. With a plan held it plans again from the held input
timing and sets up the display like a mode change of the same input (stream update: DPLL in place, eDP stream, no
link training, receiver untouched); the picture is black for that set-up, the backlight stays on. A change while a
set-up runs takes effect when that set-up would show its picture; a change in a glitch or a quiet input takes
effect when the picture returns. A plan that failed with the input still locked is made again with the new value.
A return of the same timing after a loss with a new setting or a new AVI picture aspect is a new set-up, not the
fast return. Without a plan the value is only stored; at power-on the setting is the default. The user sets it
with the row Picture size of the first menu page (spec/osd/menu.tsv: Fit = Keep, Fill = Zoom, Stretch = Full, 1:1, Integer,
Square = Integer square): OK opens the compact card, UP / DOWN step through the choices, each one planned at once. The settings store
keeps the id (spec/settings/values.tsv aspect) and gives it to the display service at the load; a picture already
planned with another setting is planned again. DEBUG builds also have the debug command C5 42 (spec/debug_cmds.tsv DISP_ASPECT),
which neither the menu nor the store sees.

## Test vectors (computed with the reference policy model: modes tests/host/aspect_grid.tsv, tests/host/policy_vectors.h)
Window x, y, w, h on the 2048 x 1536 panel; standard timings at 60 Hz unless said.

| input | Full | Keep aspect | 1:1 | Integer |
|---|---|---|---|---|
| 640x480 DMT (800 x 525) | 0,0 2048x1536 | 0,0 2048x1536 exact | 76,58 1894x1420 resized | 64,48 1920x1440 exact |
| 720x480 CEA, AVI 4:3 | 0,0 2048x1536 | 0,0 2048x1536 exact | 76,58 1894x1420 resized | 64,48 1920x1440 exact |
| 720x480 CEA, AVI 16:9 | 0,0 2048x1536 | 0,0 2048x1536 reshaped | 0,0 2048x1536 reshaped | 0,48 2048x1440 exact |
| 1280x720 CEA (1650 x 750) | 0,0 2048x1536 | 0,0 2048x1536 reshaped | 0,0 2048x1536 reshaped | 0,0 2048x1536 reshaped |
| 1920x1080 CEA (2200 x 1125) | 0,0 2048x1536 | 0,0 2048x1536 reshaped | 0,0 2048x1536 reshaped | 0,0 2048x1536 reshaped |
| 1920x1080, V total 1500 (EDID DTD) | 0,160 2048x1214 resized | 0,192 2048x1152 exact | 28,208 1992x1120 resized | 28,208 1992x1120 resized |
| 1920x1080, V total 1560 | 0,184 2048x1166 resized | 0,192 2048x1152 exact | 64,228 1920x1080 exact | 64,228 1920x1080 exact |
| 1920x1200 CVT-RB (2080 x 1235) | 0,0 2048x1536 | 0,0 2048x1536 reshaped | 0,0 2048x1536 reshaped | 0,0 2048x1536 reshaped |
| 1600x1200 DMT (2160 x 1250) | 0,0 2048x1536 | 0,0 2048x1536 exact | 28,22 1990x1492 resized | 28,22 1990x1492 resized |
| 2048x1536 (2128 x 1545) | 0,0 2048x1536 | same | same | same |
| 1919x1080, V total 1560 (odd width) | 0,184 2048x1166 | 0,192 2048x1152 | 64,228 1920x1080 | 64,228 1920x1080 |
| 384x224 (CPS1, pr 4, 2048 x 262) | 0,42 2048x1450 | 56,42 1934x1450 | 138,104 1770x1328 | 128,96 1792x1344 |
| 256x240 (PAL, pr 5, 1705 x 312) | 0,118 2048x1300 | 156,118 1734x1300 | 226,170 1594x1196 | 224,168 1600x1200 |
| 320x287 (pr 4, 1760 x 312, 50 Hz) | 0,0 2048x1536 | 0,0 2048x1536 | 70,52 1906x1430 | 66,52 1914x1430 (one line cropped) |

The Integer column is the plan of the shipped image (`aspect_integer` = 1).

Zoom differs from Keep aspect only where Keep aspect is reshaped (11 of the 62 grid rows; window 0,0 2048x1536, the
captured width cropped at the centre):

| input | Keep aspect | Zoom: captured width x lines |
|---|---|---|
| 1280x720 CEA (1650 x 750) | 1280x720 squeezed | 960x720 |
| 1920x1080 CEA (2200 x 1125) | 1920x1080 squeezed | 1440x1080 |
| 1920x1200 CVT-RB (2080 x 1235) | 1920x1200 squeezed | 1599x1200 |
| 1680x1050 (1840 x 1080) | 1680x1050 squeezed | 1399x1050 |
| 1366x768 (1792 x 798) | 1366x768 squeezed | 1024x768 |
| 720x480 / 720x576 CEA, AVI 16:9 | 720 wide squeezed | 540 wide |
| 2560x1080, V total 1560 | 0,206 2048x1124, 2560 wide | same window, 1967 wide |

## Sources and tall-blank timings (belief until bench)
This is about the line buffer; a board with a working frame memory does not need such a timing.
Keep aspect and Zoom show an exact letter box only with a source V total of at least 1553 x active lines / window
height (1456 for 1080 active lines in the 2048x1152 window, 971 for 720): the bars must fit in the source's own V
blank, the line buffer holds only a few lines (frame sync). Every CTA timing (any rate) has a standard blank, so only
a detailed timing (DTD) with a tall blank gives the letter box; spec/edid_m0.md lists them next to the CTA VICs.

| source class | reads the EDID DTDs | gets the letter box | otherwise |
|---|---|---|---|
| PC OS (Windows, Linux KMS, macOS) | yes: lists every DTD; the preferred DTD is the native 2048x1536 | when a 16:9 mode is chosen and the DTD 1920x1080 is used for it (belief: per driver which of DTD and VIC 16 wins) | Zoom or Full |
| Raspberry Pi (KMS) | yes | as PC | Zoom or Full |
| Raspberry Pi (legacy firmware modes by number) | rarely (CEA / DMT numbers) | no | Zoom or Full |
| MiSTer | sets its own timing (ini mode line), no EDID needed | with a tall-blank mode line written by the user | Zoom or Full |
| game consoles, media players | no: CTA VICs only | no | Zoom or Full |
