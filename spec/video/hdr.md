<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# HDR input: Off by default, tone map with On (design:hdr)

The panel is SDR (8 bits per component, an SDR peak luminance and a gamut near sRGB). Silma cannot show HDR; with
the setting **HDR = On** it accepts an HDR signal (PQ or HLG transfer, BT.2020 colorimetry) and maps it into the
panel's SDR range in the display colour stages (design:colour). With **HDR = Off** (the default, USER
2026-12-17) nothing changes from today: the EDID advertises no HDR, a source sends SDR, and the colour stages stay as
the colour service sets them. Status: spec only; no code, no emulator model, no bench reading yet.

## The setting

| value | EDID | receiver | colour stages |
|---|---|---|---|
| Off (default) | as today: no HDR static metadata block, no colorimetry block | DRM InfoFrame not read | as for any SDR input |
| On | both blocks below; luminance bytes only once measured (below) | DRM InfoFrame and AVI colorimetry read in every pass | tone map table and gamut matrix while the source says PQ or HLG; SDR tables otherwise |

The menu row (Picture, "HDR": Off / On) belongs to the menu owners (spec/menu); a change of the setting changes the
EDID, so it ends with the hot-plug pulse of an EDID change, as any other EDID setting. With On and a source that
sends SDR (EOTF 0 or no DRM InfoFrame), the picture is the SDR picture.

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
byte 3 bits 6:4 (EC2:EC0, 101 = BT.2020 Y'CC, 110 = BT.2020 RGB or YCbCr). BT.2020 selects the gamut matrix
BT.2020 -> panel; any other colorimetry keeps the SDR matrix. Rows go to avi_fields.tsv with the code that reads them.

## Receiver capture (open: OF-HDR-SLOT)

The HDMI receiver keeps the AVI InfoFrame in its packet memory (read through P02.CD / P02.CE). For other packet types
it has two reserved packet slots whose type is programmable (P02.CA port 0x43 slot 0 type, 0x44 slot 1 type; the
reference build writes 0x82 = AVI and 0x03 = the General Control Packet) and their interrupt enables
(port 0xB5 bits 3:0). Where a slot's packet lands in the packet memory, how many bytes it keeps (the DRM InfoFrame
needs 3 header bytes, the checksum and 26 data bytes) and whether a slot can be given type 0x87 while AVI stays read
are open (OF-HDR-SLOT). The deep colour code of the General Control Packet is P02.B4.

## Bit depth (OF-HDR-DEPTH)

Most HDR sources send 10 bits per component (HDMI deep colour). Silma's receiver accepts 8 bits and its EDID declares
no deep colour. First stage (recommendation taken): HDR On at 8 bits per component (sources
that support it, e.g. the bench Pi with max bpc 8); 10-bit deep colour reception is a later receiver item, after
which the HDMI vendor block also declares 30-bit colour with HDR On. The display path is 12 bits wide and the dither
carries the extra bits to the 8-bit panel either way.

## EDID with HDR On (7.5.13, 7.5.5)

Two extended-tag data blocks in the CTA extension (the padding of spec/edid_m0.md holds them):

| block | bytes | meaning |
|---|---|---|
| HDR static metadata | `E3 06 0D 01` | tag 7, length 3, extended tag 6; EOTF byte: SDR gamma (bit 0), PQ (bit 2), HLG (bit 3); static metadata type 1 (bit 0) |
| HDR static metadata, luminance | +3 bytes, length 6 | desired max luminance, max frame-average, min luminance (CTA coded values) of the panel: only from a meter reading of the panel (11:43); without it the bytes are left out and the source uses its default |
| colorimetry | `E3 05 C0 00` | tag 7, length 3, extended tag 5; BT2020RGB (byte 3 bit 7), BT2020YCC (bit 6) |

## Colour stages (design:colour)

First stage (recommendation taken): the tone map is a code-to-code table in the output gamma
table (1025 nodes x 14 bits per channel, the load): PQ or HLG code -> linear light -> tone
curve with its knee below the panel peak -> the panel's SDR encoding; the 3x3 colour matrix converts BT.2020
primaries to the panel primaries on the encoded values (an approximation; exact only in linear light). Every table is
computed (host code, a generator), so the D CRC model predicts all 48 bits through it on the bench patterns without
an HDR source. A linear-light chain (an input gamma table before the matrix) is a later option; its table format is
not in this spec.

## Proofs

- Tone map table: C5 49-style DEBUG load on the Pi patterns, D CRC = model (no HDR source needed).
- Receiver: the bench Pi sends the DRM InfoFrame (the KMS connector metadata property) with a known EOTF and
  luminance; a read-only peek of the slot memory equals it (closes OF-HDR-SLOT).
- EDID: host test of the generated EDID with On / Off; the bench reads the EDID back.
