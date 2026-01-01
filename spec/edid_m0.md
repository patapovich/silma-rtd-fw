# Silma EDID for the HDMI input (M0)

The 256 bytes are in `edid_m0.hex`, made by `make edid` from the board's EDID table and the panel's
file (`design:edid-caps`). This page is about the board's own pair (`hw/tested.conf`); a build for another panel makes its
bytes in its own folder. M0 copies them to DDC RAM 1 (XDATA E180-E27F); the hardware serves them at
0x50 on the HDMI DDC. Both checksums are valid (base block byte 0x7F = 0x53, extension byte 0xFF = 0xA7;
SHA-256 of the 256 bytes `a302505d51e88e494a854d0c89b2744a2a1d79e3584bcce27e6e0d5f2437eba2`).
2026-12-14: the six interlaced VICs (5, 20, 6, 7, 21, 22) left the video data block: the image's mode policy
refuses interlace until it has a deinterlacer, and the EDID lists only what the policy shows (`design:edid-caps`).
2026-12-16: a bob image (`POLICY_BOB` 1, `spec/video/policy_limits.tsv` bob, `design:interlace`) serves
`spec/edid_bob.hex` instead: these bytes with the six VICs back after VIC 34 (video data block 0x52, CTA DTD offset
0x22, extension checksum 0x4A); the generator picks the file by the flag; the host tests check the form of the build (the bob form: test_edid_gen, test_edid_caps 18 VICs and test_mode_policy PASS in a POLICY_BOB 1 tree, 2026-12-16).
2026-12-29: a board with a frame memory has both forms in its `edid_bytes.c` (`tools/first_edid.py --full`): its images that use the memory offer the
six interlaced VICs, which come out of the memory (`board/rtd2556t_97.md` "Two fields in the memory"), the others do not.
2026-12-30: the images that use the frame memory also name the VESA timings of 70 to 75 Hz, which they show at the panel's own 60 Hz
(`board/rtd2556t_97.md` "Frame memory", 8). Bytes against the tables below: 23-24 = AD CF (720x400@70, 640x480@72 and @75, 800x600@72 and
@75, 1024x768@70 and @75, 1280x1024@75 besides), 30-31 = 71 4F (1152x864@75), 60 = 4C (V up to 76 Hz), and the checksum. The larger
pictures at 75 Hz, stored with fewer columns, are not named. Only with the board's own panel. The preferred timing stays the
first one, 60 Hz; a source that picks the fastest rate by itself shows 10 to 15 frames a second fewer than it sends.
2027-01-01: the two native timings have pixel clocks of 198.00 and 167.00 MHz in place of 197.27 and 164.39, with a longer H blank
(`design:edid-clocks`): computers whose HDMI output makes only the clocks of a list had left them out. The old timings are still taken.
2027-01-01: the HDMI block says 250 MHz in place of 225 on this board (`spec/monitors.tsv`), and the range limits follow: 2048x1536 at 60 Hz fits
with 10 bits a colour. The same day the block got 30-bit colour for good (byte 97); before, only the setting HDR = On
brought it.
2027-01-02: the preferred timing has an H blank of 160 pixels and 204.68 MHz; the one with 198.00 MHz stays, as the second 60 Hz timing in
place of the 1680x1050 letterbox, and 50 Hz has 198.00 MHz and a blank of 516 in place of 167.00 and 114: a laptop had left out every
native timing with a blank of 136 pixels or less (`design:edid-clocks`). The HDMI block says 260 MHz, for the first one with 10 bits a colour.
2027-01-02: five places read against HDMI 1.4 and CTA-861-F (`video/hdmi_std.md`): 36-bit colour beside the 30 bits, the underscan bit, the video
capability block, and in the three letterbox timings the height of the picture in place of the panel's.

The content follows the mode evaluation of 2026-12-05: list only timings the board shows frame-locked on its line
buffer (23-65 Hz), the native panel timing first, tall-blank timings so that sources that read detailed timings can
letterbox exactly, and the CTA formats that consoles and players need. Nothing in this EDID comes from the factory
EDID.

## Base block (bytes 0x00-0x7F)

| offset | bytes | field | value |
|---|---|---|---|
| 00-07 | 00 FF FF FF FF FF FF 00 | header | fixed |
| 08-09 | 4D A6 | manufacturer | "SMF" (Silma firmware); not in the PNP ID list of 2026-12-05; to be settled before any release (`design:edid-caps`) |
| 0A-0B | 56 25 | product code | 0x2556 |
| 0C-0F | 00 00 00 00 | serial | none |
| 10 | 00 | week | not given |
| 11 | 24 | year | 1990 + 36 = 2026 |
| 12-13 | 01 03 | EDID version | 1.3 |
| 14 | 80 | input | digital |
| 15-16 | 14 0F | screen size | 20 x 15 cm (active area 196.608 x 147.456 mm, rounded) |
| 17 | 78 | gamma | 2.2 |
| 18 | 0E | features | no DPMS claims; RGB colour; sRGB default colour space; preferred timing in DTD 1; continuous frequency (GTF) bit clear |
| 19-22 | EE 91 A3 54 4C 99 26 0F 50 54 | chromaticity | sRGB primaries and D65 white (R 0.640/0.330, G 0.300/0.600, B 0.150/0.060, W 0.3127/0.3290) |
| 23-25 | 21 08 00 | established timings | 640x480@60, 800x600@60, 1024x768@60 |
| 26-35 | E1 40 A9 40 90 40 81 40 81 80 01 01 01 01 01 01 | standard timings | 2048x1536@60, 1600x1200@60, 1400x1050@60, 1280x960@60 (all 4:3), 1280x1024@60 (5:4); 3 unused |
| 36-47 | DTD 1 | preferred timing | 2048x1536@60.00, pixel clock 204.68 MHz, H total 2208 (front porch 48, sync 32, back porch 80), V total 1545 (3, 5, 1), H sync +, V sync -, 197 x 147 mm |
| 48-59 | DTD 2 | 16:10 letterbox | 1920x1200@60.00, 189.70 MHz, H total 2080 (48, 32, 80), V total 1520 (3, 6, 311), H +, V -, 197 x 123 mm: the picture without the bars |
| 5A-6B | 00 00 00 FD 00 17 41 0F 66 1A 00 0A 20 20 20 20 20 20 | range limits | V 23-65 Hz, H 15-102 kHz, pixel clock up to 260 MHz, no secondary timing formula |
| 6C-7D | 00 00 00 FC 00 "Silma HDMI" 0A 20 20 | monitor name | Silma HDMI |
| 7E | 01 | extension blocks | 1 |
| 7F | 53 | checksum | sum of bytes 0x00-0x7F = 0 mod 256 |

## CTA-861 extension (bytes 0x80-0xFF)

| offset | bytes | field | value |
|---|---|---|---|
| 80 | 02 | tag | CTA extension |
| 81 | 03 | revision | 3 |
| 82 | 1C | DTD offset | detailed timings start at 0x80 + 0x1C |
| 83 | 81 | flags | bit 7: the whole picture of a computer's format is shown (underscan); no basic audio, RGB only (no YCbCr), 1 native DTD |
| 84-90 | 4C 10 04 1F 13 02 03 11 12 01 20 21 22 | video data block | VICs 16, 4, 31, 19, 2, 3, 17, 18, 1, 32, 33, 34; no native flag; no interlaced VIC (`design:edid-caps`) |
| 91-98 | 67 03 0C 00 10 00 30 34 | HDMI factory-specific data block | IEEE OUI 00-0C-03, physical address 1.0.0.0, 30-bit and 36-bit colour and no other option (byte 97: a display that takes any deep colour has to take 36 bits, 6.2.4; `video/hdr.md`; the other board: 00), max TMDS clock 260 MHz |
| 99-9B | E2 00 CA | video capability data block | a source may send RGB and YCbCr in the range it names in the AVI InfoFrame (`design:range`, `design:ycc`); computers' and video formats are always shown whole |
| 9C-AD | DTD | 16:9 letterbox, 60 Hz | 1920x1080@60.00, 198.00 MHz, H total 2200 (88, 44, 148), V total 1500 (3, 5, 412), H +, V +, 197 x 111 mm |
| AE-BF | DTD | 16:9 letterbox, 50 Hz | 1920x1080@50.00, 165.00 MHz, same totals as the 60 Hz one |
| C0-D1 | DTD | native, 60 Hz, once more | 2048x1536@60.00 (59.998 Hz), 198.00 MHz, H total 2136 (16, 32, 40), V as DTD 1, H +, V - |
| D2-E3 | DTD | native, 50 Hz | 2048x1536@50.00 (49.982 Hz), 198.00 MHz, H total 2564 (48, 32, 436), V as DTD 1 |
| E4-FE | 00 ... | padding | zero (27 bytes) |
| FF | A7 | checksum | sum of bytes 0x80-0xFF = 0 mod 256 |

## The copy of the USB-C input (DP images)

`ip/ddc/ddc_dp.c` writes the bytes above to DDC RAM 0 with nine bytes of the base block and its checksum changed, and
without the HDMI block of the extension. EDID 1.3 has no field for the depth, so the copy is EDID 1.4. Two more bytes
change because 1.4 gives their old value another meaning.

| offset | HDMI | USB-C | why |
|---|---|---|---|
| 13 | 03 | 04 | revision 1.4 |
| 14 | 80 | B5 | digital, 10 bits a component, DisplayPort. The input also takes 12 and 16 bits, but the line buffer keeps ten |
| 18 | 0E | 06 | bits 4:3 are the display's colour type in 1.3 (01 = RGB) and the encodings a digital input takes in 1.4 (01 = RGB and YCbCr 4:4:4, 00 = RGB only); the DP input takes YCbCr too, but no source that sends it has been tried, so it is not offered |
| 64 | 00 | 01 | range limits only; 1.4 allows 00 (default GTF) only with feature bit 0 (continuous frequency) set |
| 77-7B | "HDMI" 0A | "DP" 0A 20 20 | name "Silma DP" |
| 7F | 53 | 72 | checksum |
| 83 | 81, with HDR on B1 | 81 | YCbCr is not offered on this input, as in byte 18; for the same reason the colorimetry block, there with HDR on, has the BT.2020 RGB bit only (80 instead of C0) |
| 82 | 1C | 14 | detailed timings start at 0x80 + 0x14, 8 bytes earlier |
| 91-98 | HDMI block; the two HDR blocks in front of it stay with HDR on (`video/hdr.md`) | left out | it describes an HDMI link (physical address, TMDS limit) and belongs to EDID 1.3; a laptop takes the same modes and sound without it |
| 91-DB | (99-E3) | the video capability block and the four DTDs | the same bytes, moved down by 8; DC-FE are padding |
| FF | A7 | 99 | checksum |

SHA-256 of the 256 bytes: `4a941da092ef1396fc2369459a41c8ec1ce4bef23851b9e3cf64d5242d3466e4`.

With the setting `vrr` or `freesync` On (`design:vrr`) three more bytes and the checksum change, and the source reads the
EDID again (HPD pulse):

| offset | Off | On | why |
|---|---|---|---|
| 18 | 06 | 07 | continuous frequency: a Linux source reads the range limits of an EDID 1.4 only with this bit, and without them it offers no variable refresh. It may then add standard modes inside the range by itself |
| 5F | 17 | 39 | lowest V rate 57 Hz: the longest frame of a source is one of 1/57 s then, and its blank stays under the panel's edge of 2.416 ms at every listed mode, 640x480 and 720x480 the longest (2.32 ms) |
| 60 | 41 | 44 | highest V rate 68 Hz: Linux takes a display for variable only with more than 10 Hz between the two. The input itself refuses a rate above 65.5 Hz as before |
With audio on, the audio and speaker blocks (`lib/edid_feat.h`) stand in front of them, so the code looks for
the first vendor block instead of a fixed place; a later vendor block (`design:vrr`) stays.
tests/host/test_dp_path.c makes the copy from the board's bytes, without and with audio, and checks every byte of it.

## Tall-blank timing not listed: 1280x720 (design:aspect, 2026-12-16)
A 1280x720@60.00 detailed timing with a tall blank (99.00 MHz, H total 1650 (110, 40, 220) as CTA 720p, V total
1000 = 750 x 4 / 3 (5, 5, 270), H +, V +) gives Keep aspect and Zoom the exact 2048x1152 letter box at y 192 with
the panel timing of the 1920x1080 tall DTD (DH 2160, DV 1600; host vectors, tests/host/aspect_grid.tsv A720t). It is
not listed: the CTA block of the bob image (six more VICs) has no room for a fifth DTD next to the AMD VRR block
that `design:vrr` keeps room for (the host test with a VRR range fails in the bob form), and the sources that read
detailed timings pick 1920x1080 or the native timing before 720p. It goes in, in place of the 2048x1536@50
DTD, if the user asks for it.

## A panel of another size

The timings above are those of the board's own panel, 4:3 with 2048x1536, and for that panel the table is used as it stands. For
another panel, `tools/edid_fit.py` changes the list when the resolution is another one or the panel's limits do not show every
listed timing; the names, colours and data blocks stay:

- DTD 1 is the panel's own resolution with 160 pixels of H blank (80 where that does not fit) and the shortest V total the panel takes, at 60 Hz, or at the
  fastest whole rate below it that the panel's limits and the TMDS limit of the HDMI block allow; a second one at 50 Hz.
- Tall-blank timings for pictures wider than the panel (from 1920x1200, 1920x1080 at 60 and 50 Hz, 1680x1050, 1600x900, 1280x800, 1280x720, none
  wider in pixels than the panel): the shortest V total that leaves bars in place of a stretched picture, plus 1/25. A 16:9
  panel has none.
- The VICs, established and standard timings are those of the table that the panel shows, inside its range limits; standard
  timings larger than the panel go. The panel's own resolution is a standard timing when one can say it.
- The range limits come from the panel's file as above; the highest line rate also covers every listed format, because the chip
  makes a larger picture smaller.

"Shows" is the line-buffer test of the mode policy, written a second time in Python; tests/host/test_panel_sizes.py makes the
lists of 13 made-up panels and lets the C policy judge every entry and every format left out. No such list has met a real source.

## Checks every image build runs

- byte sums of both blocks are 0 mod 256;
- every DTD lies inside the range-limits descriptor (V 23-65 Hz, H 15-102 kHz, at most 260 MHz) and below the
  260 MHz TMDS limit of the HDMI block;
- every VIC (a row of `spec/video/cta_vics.tsv`, also at 1000/1001 rate where CTA-861 has it) and every DTD gets a
  plan from the image's mode policy with the panel geometry, for each aspect setting (tests/host/test_edid_caps.c,
  `design:edid-caps`);
- every established and standard timing has its DMT row (`spec/video/dmt_timings.tsv`) or a detailed timing, a plan
  from the mode policy, and lies inside the range limits (tests/host/test_edid_caps.c);
- `edid_m0.hex` equals a fresh derivation from the board and panel tables, and this file states its SHA-256
  (tools/gen_edid.py --check);
- the bytes in the image equal `edid_m0.hex` (E0.4 reads them back at 0x50 in the emulator, B0.2 on the bench).
