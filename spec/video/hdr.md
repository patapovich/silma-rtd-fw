<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# HDR input: Off by default, tone map with On (design:hdr)

The panel is SDR (8 bits per component, an SDR peak luminance and a gamut near sRGB). Silma cannot show HDR; with
the setting **HDR = On** it accepts an HDR signal (PQ or HLG transfer, BT.2020 colorimetry) and maps it into the
panel's SDR range in the display colour stages (design:colour). With **HDR = Off** (the default, USER
2026-12-17) nothing changes from today: the EDID advertises no HDR, a source sends SDR, and the colour stages stay as
the colour service sets them. Status: the setting (`hdr` of `spec/settings/values.tsv`), the EDID blocks, the read of the
DRM InfoFrame and the chain are in every image with the user colours and an audio output (`lib/colour_image.h`
`SILMA_HDR_IN`: no LAB, no DEBUG DP image), set by a menu row. The packet memory is a belief until an HDR source has
sent to the board (OF-HDR-SLOT).

## The setting

| value | EDID | receiver | colour stages |
|---|---|---|---|
| Off (default) | as today: no HDR static metadata block, no colorimetry block | DRM InfoFrame not read | as for any SDR input |
| On | both blocks below and YCbCr; luminance bytes for a measured panel (below) | DRM InfoFrame read in every packet look (130 ms) | the linear-light chain of the transfer function while the source says PQ or HLG; the SDR picture otherwise |

The menu row is Settings > Source > HDR: Off / On (spec/osd/menu_audio.tsv) [beside RGB range, a value set once per source]. A DEBUG DP image has the row and refuses the change. A change of the setting changes the
EDID, so it ends with the hot-plug pulse of an EDID change, as any other EDID setting. With On and a source that
sends SDR (EOTF 0 or no DRM InfoFrame), the picture is the SDR picture.

The picture of an HDR signal: the chain below is the whole colour path. The colour preset, the gamma choice, Contrast,
saturation, hue and the user colours do not act on it and come back with the next SDR signal: their values are measured
against an SDR white, and the chain needs every code up to the panel's peak. White is D65. The input range and Sharpness act
as always, before the chain. A change of the transfer function is no input event: the picture stays and the tables change in
two blanks with the panel's own gamma between them, as another gamma choice does.

The USB-C / DP input (BL-532): the same setting, the same chain. What differs is how the source hears of it and how the
signal says it ("Over DisplayPort" below). An input that is not shown keeps its transfer function for the moment it is.

## Over DisplayPort (DP images)

- EDID: the copy for the USB-C input keeps both HDR blocks (`ip/ddc/ddc_dp.c`, `spec/edid_m0.md`). Of the colorimetry block it
  offers BT.2020 RGB only: that input offers no YCbCr yet (BL-529).
- DPCD: with the blocks in the EDID the receiver says revision 1.4 and "colour format in the VSC packet" (0x02200 = 0x14, 0x02210
  bit 3), and that these extended cells count (bit 7 of 0x0000E and 0x0220E); without them the cells are as before
  (`spec/dp/dpcd_caps.tsv`, `dprx_caps_hdr()`). A source has no other place to say BT.2020 in: MISC0 has no code for it.
- Transfer function: the DRM InfoFrame comes in a secondary data packet of type 0x87, whose first two data bytes are the
  InfoFrame's version (1) and length (26); the 26 data bytes follow. Packet slot 0 of the receiver keeps it
  (`ip/dp_rx/dp_sdp.c`, `spec/chip/rl6492/seq/dprx_sdp.tsv`). `svc/svc_dp_hdr.c` looks every 130 ms as the HDMI side does, with the same
  2 s without a packet before the picture is SDR again.
- Colour format: a source that names it in the VSC packet sets bit 6 of MISC1, and MISC0's format bits do not count. The receiver
  takes the VSC packet's bytes 16 and 17 from registers and translates them to the codes of MISC0
  (`ip/dp_rx/dp_stream.c` misc_read()), so what follows knows one form. A laptop sets
  the bit for BT.2020 also when the DPCD does not offer the packet, and sends none then: with both
  registers at 0 MISC0's format counts all the same. Without the offer (setting Off) MISC0's format counts whatever the
  registers hold: no packet comes that would put them right (dprx_caps_vsc). The registers keep the
  last packet, so each new link resets them.
  YCbCr with a BT.2020 matrix takes the BT.2020 rows of `design:ycc`; 4:2:0 is refused as before.
- Proof: PQ at 8 and 10 bits and HLG at 8 bits from a laptop, display CRCs as computed, and the setting changed while the
  source sent PQ.

## DRM InfoFrame (Dynamic Range and Mastering)

Packet type 0x87, version 0x01, length 26 data bytes. Fields Silma uses (data byte n = the n-th byte after the
checksum byte):

| field | data byte | bits | values | use |
|---|---|---|---|---|
| EOTF | 1 | 2:0 | 0 SDR gamma, 1 HDR gamma, 2 SMPTE ST 2084 (PQ), 3 HLG; 4-7 reserved | picks the tone map; 0, 1 and reserved = SDR path |
| descriptor id | 2 | 2:0 | 0 = static metadata type 1; others reserved | the bytes below only with id 0 |
| display primaries | 3-14 | - | x, y of three primaries, 16 bit each, LSB first, unit 0.00002 | not used (the gamut matrix assumes BT.2020) |
| white point | 15-18 | - | x, y, unit 0.00002 | not used |
| max mastering luminance | 19-20 | - | cd/m2, unit 1 | tone map knee choice (later) |
| min mastering luminance | 21-22 | - | unit 0.0001 cd/m2 | not used |
| MaxCLL | 23-24 | - | cd/m2 | tone map knee choice (later) |
| MaxFALL | 25-26 | - | cd/m2 | not used |

A source ends HDR by sending EOTF 0; CTA-861 lets a sink keep the last frame's values for about 2 s when the
InfoFrames stop. Silma takes "no DRM InfoFrame for 2 s" as SDR (the same rule).

## AVI InfoFrame colorimetry

Two fields beside the ones of `spec/video/avi_fields.tsv`: data byte 2 bits 7:6 (C1:C0, 11 = extended) and data
byte 3 bits 6:4 (EC2:EC0, 101 = BT.2020 Y'CC, 110 = BT.2020 RGB or YCbCr). They pick the matrix of a YCbCr signal
(`design:ycc`), not the tone map: PQ and HLG are with BT.2020 primaries, so the transfer function alone selects the gamut matrix BT.2020 -> panel.

## Receiver capture

The HDMI receiver keeps the AVI InfoFrame in its packet memory (read through P02.CD / P02.CE). For other packet types
it has four reserved packet slots whose type is programmable: P02.CA port 0x43 (slot 0), 0x44 (slot 1), 0xA4
(slot 2) and 0xA5 (slot 3). The reference build writes slot 0 = 0x82 (AVI) and slot 1 = 0x03 (the
General Control Packet) and never writes slots 2 and 3. Slot 2 takes the variable refresh packets (`design:vrr`). Slot 3 takes the DRM InfoFrame, type 0x87.
The interrupt enables are port 0xB5 bits 3:0; Silma polls instead.

Packet memory (of slot 3 the status, version and EOTF bytes are proven; the rest is belief):

| area | addresses | content |
|---|---|---|
| AVI InfoFrame | 0x00-0x10 | status byte, version, length, checksum, data bytes 1-13 (Silma reads data bytes 1-5 at 0x04-0x08) |
| slot 0 / 1 / 2 | 0x4E-0x6C / 0x6D-0x8B / 0x8C-0xAA | 31 bytes each, as slot 3 |
| slot 3 | 0xAB-0xC9 | 0xAB status, 0xAC version, 0xAD length, 0xAE checksum, 0xAF-0xC9 data bytes 1-27 (DRM InfoFrame: 0xAF EOTF, 0xB0 metadata descriptor id, 0xB1-0xC8 primaries, white point, mastering luminance, MaxCLL, MaxFALL) |

The status byte holds the error flags of the packet (bits 4:0 a two-bit BCH error in the header or in one of the four
blocks, bit 5 a checksum error); the type byte is not stored (packet memory map). Port 0x00
bit 6 (pis3) is set when a slot 3 packet arrives and is cleared by writing 1: the look
reads and clears it, then reads the slot when it was set (`spec/chip/rl6492/seq/rx_pkt_watch.tsv` steps 14-19), so a source that stopped
sending is seen as stopped; a source that ends HDR sends EOTF 0. The deep colour code of the General Control Packet is P02.B4.

## Bit depth (OF-HDR-DEPTH)

Most HDR sources send 10 bits per component (HDMI deep colour). Silma's receiver accepts 8, 10 and 12 bits (`design:hdmi-deep`; every
image of the RL6492 but LAB; 10 and 12 shown right on the board by a DEBUG image). The
HDMI vendor block of the PCB800869's EDID declares 30-bit and 36-bit colour (byte 6 of the block, bits 4 and 5; `spec/monitors.tsv`),
with HDR On and with HDR Off: the dither shows ten bits of an SDR picture as well. The line buffer keeps ten bits of the
twelve; they are declared because a display that takes any deep colour has to take 36 bits (6.2.4). The RTD2556T board declares none:
its receiver refuses them. The USER took 8 bits as the first stage.

TMDS clock = pixel clock x 1.25 or x 1.5. The EDID's limit is 260 MHz for the PCB800869 and 225 MHz for the RTD2556T board (`spec/monitors.tsv`). It leaves:

| mode | pixel clock | 10 bits | 12 bits |
|---|---|---|---|
| 1280x720 at 60 Hz, 1920x1080 at 30 Hz | 74.25 MHz | 92.8 MHz | 111.4 MHz |
| 2048x1536 at 30 Hz | 98.6 MHz | 123.3 MHz | 147.9 MHz |
| 1920x1080 at 60 Hz | 148.5 MHz | 185.6 MHz | 222.8 MHz |
| 2048x1536 at 60 Hz, preferred | 204.7 MHz | 255.9 MHz: on the PCB800869 only, inside the receiver's top row (225-340 MHz) | 307.0 MHz: above both, inside the top row |
| 2048x1536 at 60 Hz with the shorter blank, and at 50 Hz | 198.0 MHz | 247.5 MHz: the same | 297.0 MHz: the same |
| 2560x1440 at 60 Hz | 241.5 MHz | 301.9 MHz: the same | 362.3 MHz: above the receiver |
 The display path is 12 bits wide and the dither
carries the extra bits to the 8-bit panel either way.

## EDID with HDR On (7.5.13, 7.5.5)

Two extended-tag data blocks in the CTA extension (the padding of spec/edid_m0.md holds them):

| block | bytes | meaning |
|---|---|---|
| HDR static metadata | `E3 06 0D 01` | tag 7, length 3, extended tag 6; EOTF byte: SDR gamma (bit 0), PQ (bit 2), HLG (bit 3); static metadata type 1 (bit 0) |
| HDR static metadata, luminance | +3 bytes: `E6 06 0D 01 2C 2C 53` | desired max luminance, max frame-average, min luminance of the panel, only from a meter reading of the panel (11:43): `[measured light]` of `hw/panels/<panel>.conf`. A panel without that part has the four bytes above and the source uses its default. Codes (7.5.13): max = 50 x 2^(code / 32) cd/m2, 2C = 129.7 for the 129 read, the frame average the same (the backlight has no zones); min = max x (code / 255)^2 / 100, 53 = 0.137 for 0.139 |
| colorimetry | `E3 05 C0 00` | tag 7, length 3, extended tag 5; BT2020RGB (byte 3 bit 7) and BT2020YCC (bit 6): an HDR player may send only YCbCr |

They stand behind the audio blocks and in front of the HDMI block (`build/board/<board>/edid_feat.c`). The flags byte 0x83 gets
bits 5:4, YCbCr 4:4:4 and 4:2:2, which BT2020YCC needs; without HDR they stay 0 (`design:ycc` says why). BT2020cYCC
(constant luminance, byte 3 bit 5) is not declared: the matrix is the one of BT2020YCC.

## Colour stages (design:colour)

First stage (recommendation taken): the tone map is a code-to-code table in the output gamma
table (1025 nodes x 14 bits per channel, the load): PQ or HLG code -> linear light -> tone
curve with its knee below the panel peak -> the panel's SDR encoding; the 3x3 colour matrix converts BT.2020
primaries to the panel primaries on the encoded values (an approximation; exact only in linear light). The matrix
stage sits before the output gamma table, so it multiplies PQ or HLG codes. Computed for test colours of the BT.709
gamut at 100 and 203 cd/m2 (the linear-light BT.2020 -> panel matrix, white kept at the panel's own white,
compared with the same matrix applied to the codes, both through the same tone curve, CIELAB difference against the
panel white): the full matrix on PQ codes misses by a mean of 10.6 and up to 33, no matrix at all by 10.5 and up to
28, half of the matrix (identity + 0.5 x (matrix - identity)) by 7.3 and up to 17 (HLG: 7.9 / 7.6 / 4.7). So the first
stage uses half of the matrix (plan a: the half matrix first, then the linear-light chain):
the preset UHD_HALF of `spec/colour/matrices.tsv` before the curve, the input gamma stage off (the matrix then keeps
the whole-code rule). The right gamut conversion needs the linear-light chain
below. Every table is
computed (host code, a generator), so the D CRC model predicts all 48 bits through it on the bench patterns without
an HDR source.

The curves (`spec/colour/curves.tsv`, tools/gen_colour_curves.py, `ip/colour/colour_curves.c`):

- Input: node k is the stage code x = 4k; the signal value E = x / 4080 (an 8-bit 255 = 1.0, clamped above).
- **PQ**: the BT.2390 EETF in the PQ domain from the source peak (1000 cd/m2 while the InfoFrame's
  luminance is not used) to the panel peak (129 cd/m2), black 0;
  then the PQ EOTF. Signal above the source peak clips at the panel peak.
- **HLG**: the inverse HLG OETF per channel and the system gamma of a display of the panel's peak
  (below 400 cd/m2 1.2 x 1.111^log2(peak / 1000), about 0.88 at 129, BT.2100-3 note 5f), applied per channel (no luminance weighting: the first stage).
- Output: the panel's SDR encoding, a 2.11 power law of L / panel peak (tone_panel_gamma), as a 12-bit code with 1.0 = 4080 (the
  identity table's white); the node value is the code times 4 (14 bits).
- Storage: one knot every 4 nodes (one per 8-bit input level, so an 8-bit source meets the exact knots), as one-byte
  steps from the knot before; the nodes between are the linear interpolation rounded to the nearest code; the
  generator refuses a curve whose interpolation misses the exact curve by more than two codes (`curve_dbg_tol`). Two curves, 514 bytes.
- Proof command: `C5 49 08 v` (DEBUG images) loads curve v (0 PQ, 1 HLG) on all channels and turns the stage on;
  the D CRC of the bench patterns follows from the generator's node values (`--nodes`).
- First stage together: `C5 49 13 v` (COLOUR_HDR, DEBUG images) loads curve v with the output gamma stage left off,
  then the half matrix, and writes both stage enables in one vertical blank (no frame with one stage only); the D CRC
  follows from the matrix's whole-code result through the curve's nodes (the order matrix -> output gamma:
  ). Both chains and both forms of the command give the computed values on the bench patterns.

The chain of the setting (`ip/colour/srgb.c`, `ip/colour/sathue.c`): the linear-light chain below in the form of the preset
sRGB: the same input gamma tables, the output gamma as runs of steps (`hdr_og()` of tools/gen_colour_curves.py, at most one
code off as every table) and the matrix with D65 kept as white, scaled so that no channel passes 1.0
(`COLOUR_HDR_MATRIX`). 863 bytes for both curves.

The linear-light chain (the second stage of plan a), all three tables of the PCM form (`spec/colour/pipe.tsv` ig_*,
matrix_*, pcm_latch_*; `spec/colour/curves.tsv` lin_*):

- **Input gamma**: signal code to linear light, 1.0 = 4000 on the 12-bit scale (the end node lies past the 8-bit
  white and must fit 12 bits, or HLG white would come out low). PQ: the PQ EOTF over the source peak
  (1000 cd/m2, clipped above); HLG: the inverse OETF (scene light). 129 nodes on the uniform 32-code grid, stored with
  4, 2 or 0 extra fraction bits by two thresholds, each the last node that fits its scale.
- **Matrix**: the full preset UHD in linear light; with the input gamma in the path its result keeps fractions of a code
  near black, each product cut to 1/512 code before the sum.
- **Output gamma**: PQ: the same BT.2390 tone map, from linear light, then the panel encoding (2.11); HLG: the system gamma
  per channel and the panel encoding. The 74 latch words serve the inputs below 32 codes (the positions of
  ), the table nodes the rest.
- Storage: the input gamma as its 195 stream bytes and two thresholds, the latch words as they are, the table as knots
  every 2 nodes up to node 40 and every 4 after it; the generator keeps the two-code limit above. 1218 bytes for the
  two curves.
- Computed error against the right conversion (the same test colours and measure as above, an 8-bit source,
  every table and rounding step modelled): PQ mean 0.6, up to 1.2, HLG mean 0.2, up to 0.5; the first stage in the
  same model 7.7 / 30 and 4.5 / 14.
- Proof command: `C5 49 14 v` (COLOUR_HDR_LIN, DEBUG images): the three tables loaded, the three enables in one
  vertical blank; an input gamma that is on goes off a blank earlier, because its table has no second buffer.
  `C5 49 09 00` ends it with `C5 49 00`. The chain gives the computed D CRC.

## Proofs

- Tone map table: C5 49-style DEBUG load on the Pi patterns, D CRC = model (no HDR source needed); the linear-light
  chain the same way, against the values without the matrix and of the first stage.
- Receiver: a source sends the DRM InfoFrame with a known EOTF and luminance; a DEBUG copy of the slot memory equals
  it, or the picture follows the source (done). The bench Pi cannot be that source: its HDMI output (Pi 3 A+, vc4 KMS) has no HDR
  metadata, colorimetry or bit depth property. The bench laptop's HDMI output sends it, at 8 and 10 bits; a Pi 4 / Pi 5 should. A MiSTer sends 8 bits as far as our notes know.
- The chain of the setting: `C5 49 1F v` (COLOUR_HDR_IN, DEBUG images) publishes the transfer function v by hand; the path from
  there on is that of a source, and the D CRC follows from the generator's tables (`--hdr`, `--ig`).
- EDID: host test of the generated EDID with On / Off; the bench reads the EDID back.
