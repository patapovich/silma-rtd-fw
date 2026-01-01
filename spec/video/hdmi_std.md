<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# The HDMI input against the standard

Each rule that HDMI 1.4 or CTA-861-F puts on a display with the word "shall" and that
firmware can keep or break, read 2027-01-02 for both boards. The electrical rules (levels, eye, jitter, impedance) are at the end.
HDMI 2.0, read the same day, adds rules for clocks above 340 MHz, for its own data block and for 4:2:0; the EDID offers none
of the three. What it asks of a display without them has a table of its own below.

## What the EDID says

`tests/host/test_edid_feat.c` test_standard() asks the rows marked T about the bytes of every set of the menu's blocks, on both boards;
test_edid_caps.c asks the mode policy about every listed format.

| rule | section | here | proof |
|---|---|---|---|
| EDID 1.3 with a CTA extension of version 3 first, no version 1 or 2 | 1.4: 8.3, 8.3.1 | yes | T |
| one HDMI block in the first extension | 1.4: 8.3.2 | yes, of 7 bytes | T |
| a physical address of its own for each input that has its own EDID | 1.4: 8.7.3 | 1.0.0.0; the second connector of the RTD2556T board 2.0.0.0 (till 2027-01-02 it said 1.0.0.0 too) | test_ddc_second |
| a clock limit above 0 when clocks above 165 MHz or deep colour are taken | 1.4: 8.3.2 | 260 and 225 MHz | T |
| 36 bits with any deep colour; RGB in each depth | 1.4: 6.2.4 | 30 and 36 bits on the PCB800869 (till 2027-01-02 only 30), none on the RTD2556T board | T; 12 bits shown |
| every offered depth with every offered format, up to the clock limit | 1.4: 6.2.4 | the depth is unpacked before the measure, so a format is the same at each depth (`design:hdmi-deep`) | 10 and 12 bits at three formats on a board, not at each |
| 640x480 at 60 Hz; 480p with 60 Hz formats, 576p with 50 Hz formats | 1.4: 6.2.1 | VIC 1, 2, 3, 17, 18 | T, test_edid_caps |
| 720p or 1080i at 60 and at 50 Hz of a display with HDTV | 1.4: 6.2.1 | VIC 4, 19 | test_edid_caps |
| a short video descriptor for each format of the standard taken | 1.4: 8.3.6 | yes, except formats the policy does not show | test_edid_caps |
| the 4:3 or 16:9 form first that the panel has | CTA 4.1, 7.2.2 | 4:3 first | T |
| the image size of a detailed timing gives the aspect of its picture | CTA 7.2.2 | yes (till 2027-01-02 the letterbox timings had the panel's) | T |
| both forms of YCbCr or none | 1.4: 6.2.3, 8.3.6 | none; both with HDR On | T |
| YCbCr when another input of the display takes it | 1.4: 6.2.3 | the USB-C input does not offer it either (`../edid_m0.md`) | - |
| basic audio with any audio; audio on the HDMI input when another input has it | 1.4: 7.3 | the setting Audio is one for both inputs; 32, 44.1 and 48 kHz | T |
| the underscan bit when computers' formats are shown whole | CTA D.2 | set (till 2027-01-02 it was not) | T |
| true words in the video capability block | CTA 7.5.6 | both range bits: the AVI fields Q and YQ are followed (`design:range`, `design:ycc`) | host test of the service |
| native detailed timings counted from the first one | CTA 7.5 | 1 | - |

Not rules, and left: the standard timing 2048x1536 at 60 Hz is a formula timing of 267 MHz to a reader that does not find the detailed one;
a source may not send more than the clock limit (`design:edid-caps`). Latency fields, content types and 3D are optional and not offered.

## What the firmware does

| rule | section | here | proof |
|---|---|---|---|
| hot plug high only while the EDID can be read | 1.4: 8.5 | low from the reset until the EDID is checked; a fault keeps the NACK | `../board/pcb800869.md` |
| a low pulse of 100 ms or more when the EDID changes | 1.4: 8.5 | 200 ms (RX_HPD_LOW_MS) | - |
| hot plug high only while the source's +5 V is there | 1.4: 8.5 | **no**: no image looks at the +5 V. On the PCB800869 the pin meant for it (FE05) reads 0 with the +5 V on, and was never read without it; on the RTD2556T board no such pin is known | open (OF-5V) |
| DDC reads at 0x50; the segment pointer only above 256 bytes | 1.4: 8.4 | the EDID has 256 bytes | - |
| the EDID cannot be written from outside | CTA 7.2 | not known: the chip serves it from RAM, and no register for a write protection is known | open |
| DVI until the source shows HDMI | 1.4: C.3 | yes, 130 ms (`ip/hdmi_rx/mac.c`) |  |
| video formats in limited range but 640x480, computers' formats full | 1.4: 6.6 | yes, unless the source names one | `design:range` |
| BT.601 up to 576 lines, BT.709 above, when the source names none | 1.4: 6.7.1 | yes |  |
| every packet of the standard taken without harm, unknown bytes left alone | 1.4: 5.3 | packets without a use are not stored | - |
| deep colour left after four fields without a depth code | 1.4: 6.5.3 (should) | 200 ms (`design:hdmi-deep`) |  |

## What HDMI 2.0 asks of a display without its new features

| rule | section | here | proof |
|---|---|---|---|
| no answer at DDC address 0x54 without the status and control channel | 2.0: 10.4.3 | the slave is off by its enable bit (never-write rule M1B.SCDC.ADDR); the RTD2556T board's first receiver has no such block, the second one's is off | gate; 0x54 was not asked on a board |
| its own data block only with one of its features, and the block of HDMI 1.4 always | 2.0: 10.3.2 | only the block of HDMI 1.4 | T |
| no 4:2:0 picture without the 4:2:0 blocks | 2.0: 7.1.2 | not offered; an AVI that says 4:2:0 is refused | host test of the service |
| the field YQ not looked at with RGB; reserved values of Q and YQ mean the default | 2.0: 7.3 | yes (`glitch_avi_fmt()`) | host test of the service |
| audio and video latency told in the EDID | 2.0: 10.6.1 | **no**: the fields are optional in HDMI 1.4, which is what the EDID declares. The PCB800869 has no frame memory, so its picture is late by lines and not by frames | - |
| its InfoFrame (3D, sound of many streams) | 2.0: 10.2 | not stored, as every packet without a use | - |

## What needs test gear

Levels, termination, eye and jitter tolerance, skew, capacitance of the DDC and CEC lines, the 50 mA limit on the +5 V line and the hot plug's
1000 ohm are the board's and the chip's. Nothing here measures them: a compliance lab does, with a protocol analyser and a pattern
source for the packets that no source at hand sends. What the boards have shown is that they lock and count no errors with the sources and
cables of the bench.

## If HDMI 2.0 is ever turned on

Silma leaves it off: the slave for the 2.0 data channel, scrambling and its detection (`../chip/rl6492/seq/rx_mac_init.tsv` steps 22 to 25). The maker's
receiver in a media player chip has it on. What its driver does, in our words (`PUB:bpi-w2/hdmiHdmi.c@6e6aefc3`), not tried on any Silma board:

| step | why there | register of the PCB800869's chip |
|---|---|---|
| the source's byte 0x20 of the data channel is read at each new input: bit 1 = the clock is 1/40 of the bit rate, bit 0 = scrambled | the lock needs the ratio before it starts | P02.39 / P02.3A |
| input scrambled: descrambling on by hand, not by the detection | - | P02.00 `scram_en` |
| input scrambled: HDMI set by hand instead of found | no sound without it | P02.CA[00] `mode`, `msmode` |
| input scrambled: P02.CA[00] bit 5 off, on again without scrambling | wrong RGB colours with it | P02.CA[00] `dvi_aclk_mode` |
| three failed measures and the source never wrote the ratio bit: the other ratio is tried | a source that sends above 340 MHz without saying so, or a lost write | - |
| the data channel's memory is cleared when the input is let go | the last source's ratio would count for the next one | P02.38 `scdc_rw_rst`, `scdc_ronly_rst` |

## Error correction of the packets

P02.CA[02] (P71.CA[02] on the RTD2556T board) is 0x4E: correction on. Two more bits that the maker's other receiver sets stay 0, as in the factory firmware:

- bit 4 `enrwe`: the sound is smoothed when a packet has more bit errors than can be corrected. For a link with errors; none is known to need it.
- bit 5 `spcss`: who makes the channel status of an SPDIF output. No Silma image uses one.

Bit 0 is 0 too: an InfoFrame that cannot be corrected is stored like a good one, and the firmware has to look at its error flags. It does for the HDR and the
variable refresh packets, not for the AVI InfoFrame (open, BL-786).
