# Audio (milestone MA): facts

RL6492 has one digital audio unit for every input. The HDMI receiver and the DP receiver each extract audio
samples from their stream; either one feeds the shared audio clock (a PLL that regenerates the sample clock),
the digital volume block, the stereo DAC and the analog outputs. PCB800869 wires the DAC to a 3.5 mm jack and to
a 2 x 2 W speaker amplifier whose mute is pin 81. No Silma image has played audio yet; the reference build plays a
stream it is sent (O6), although every EDID in use declares no audio. Design: `design:audio` (docs/design_notes.md).
Board rows: `spec/board/pcb800869_audio.tsv`. Open facts: `spec/open_facts.md` OF-AUD-*.

HDMI-1.4b section 7 (audio clock regeneration: N, CTS and the
recommended N table) and (audio data block, speaker allocation block, audio infoframe, IEC 60958
channel status) are the public standards. Register notation: `P02.CB` is page 02 address CB; `P02.CA[8B]` is
port register 0x8B of the HDMI audio port (index P02.C9, data P02.CA).

## The audio unit (chip facts)

| key | fact |
|---|---|
| A1 | One audio unit for all inputs: the HDMI MAC (page 02, shared by the HDMI inputs) or the DP receiver (page B6) feeds the audio PLL, the digital volume block (page 08), the DAC (page 06) and the analog output pins |
| A2 | Source select: P0B.00 bit 0 picks the MAC (1 = HDMI) and P02.AB bit 0 picks the clock source of the audio PLL (1 = HDMI). The register database calls both bits reserved |
| A3 | The HDMI audio registers are a port: an index write to P02.C9, then data at P02.CA. Reading a port register needs the index write, so no port register can be read through the reference build's debug slave without a write |
| A4 | Sample-rate detect: P02.CA[8A] holds the detector controls (enable, automatic load of the clock codes, rate-changed and no-audio flags); P02.CA[8B] bits 3:0 give a rate code: 0 none, 1 = 32 kHz, 2 = 44.1 kHz, 3 = 48 kHz, 4 = 64 kHz, 5 = 88.2 kHz, 6 = 96 kHz, 7 = 128 kHz, 8 = 176.4 kHz, 9 = 192 kHz, 10-15 = eight and sixteen times the base rates. The detector is off after reset and needs its set-up first (`spec/seq/rx_audio.tsv`): internal sine generator off, 44.1 and 48 kHz reported apart (the reset value merges them), a 2 ms window, the count limits for that window |
| A5 | P02.CA[8C] / [8D] give a 12-bit count of the audio packets in the window of [8C] bits 6:5 (0-3 = 1-4 ms); writing [8C] bit 4 takes the last count into the count bits. In the 2 ms window fs = count x 500 Hz: the limits 0x28 / 0x4C / 0x5C / 0x70 stand for 20 / 38 / 46 / 56 kHz |
| A6 | Audio clock regeneration: CTS at P02.CA[52], [53] and [54] bits 7:4, N at P02.CA[54] bits 3:0, [55] and [56] (20 bits each). The standard ties them to the TMDS clock: 128 x fs = f_TMDS x N / CTS; the recommended N is 4096 / 6272 / 6144 for 32 / 44.1 / 48 kHz at the common TMDS clocks. The CTS follows the source's real audio clock, not the nominal rate: a source seen on the bench runs 860 ppm slow (CTS 98717 for a nominal 98632), and sends about 34.2 kHz with the N of 48 kHz in the first 2-3 s after some starts |
| A7 | IEC 60958 channel status of the stream at P02.CA[57]-[5B]; the audio infoframe sits in the packet store (P02.CD index, P02.CE data), its coding-type nibble at store offset 0x15 |
| A8 | Stream status, direct (readable through any debug slave): P02.CB bit 6 = AVMUTE from the source, bit 4 = the stream is not LPCM, bit 2 = FIFO overflow, bit 1 = FIFO underflow |
| A9 | A hardware watchdog (P02.CA[31] bits 2:1) mutes the output by itself when the FIFO fails; it is armed only while audio plays (its flags are cleared first, then both bits are set) |
| A10 | Mute paths of the receiver: output enables at P02.CA[30] (bit 5 = the output gate the reference code closes for a non-LPCM stream), the AVMUTE enable P02.C2 bit 3, and a gain ramp with a zero-cross window at P02.CA[05]-[0E] |
| A11 | Audio PLL: VCO 378 MHz from the 27 MHz reference (M = 28, K = 2); P02.CA[11] = 0x1A, then P02.CA[38] is powered one bit at a time (00, 01, 03, 07) with about 2 ms between the writes; it lives in the HDMI port page but serves both inputs (DP gives only its own clock codes and tracking) |
| A12 | FIFO tracking: P02.CA[15] = 0xE0 at boot (tracking off, detector on); with a rate code other than 0 the reference code turns tracking on (bits 3:2) and sets the DAC clock range from fs: up to 64 kHz 00, up to 128 kHz 01, above 10 (P06.D4 bits 7:6). Tracking locked = P02.CA[15] bits 3:2 = 11 |
| A13 | Internal sine generator: P02.CA[03] bit 4 (on at reset; the stock boot turns it off). A peak detector per channel (P08.C0-CB, needs an enable write) and the DVC read-back can check the digital path without a source |
| A14 | Digital volume (DVC, page 08): control P08.A0 (0x8F at boot), a 14-bit linear target at P08.A5 bits 5:0 and P08.A6, applied by P08.A7; ramp in dB steps (1, 1/2, 1/4, 1/8 dB) inside a zero-cross window; live gain read-back at P08.A7 bits 5:0 / P08.A8, ramp done at P08.A9 bit 7 |
| A15 | DAC (page 06): power P06.C0 (reference build 0xFB), depop and common-mode voltage 1.65 V at P06.C1 (0xF1), clock P06.D4 (0x12 at boot), DAC gain P06.D2 / D3 = 0x57 latched by P06.D2 bit 7; line out P06.C6 and headphone P06.C7: mute bits 7:6, normal bit 3; analog gain P06.C8 0-10.5 dB in 1.5 dB steps; source mux P06.E0 |
| A16 | DAC start order: initial, then charge after 100 ms (the outputs are selected), then depop after 500 ms (output drivers on), then normal after 100 ms (P06.C6 / C7 bit 3 = 1): the DAC is ready about 0.7 s after its power-on. Stock times 633 / 875 / 1387 / 1493 ms; reference build 2270 / 2372 ms for the last two steps |
| A17 | Output mux: P6F.01 = the DAC source and P6F.00 = the I2S / SPDIF source, 0-5 = inputs D0-D5, 6 = the ADC |
| A18 | Pin functions: pins 69-75 carry the analog audio functions with code 3 (71 = DAC reference, 72 / 73 = speaker out L / R, 74 / 75 = headphone out L / R); code 4 = I2S, code 5 = SPDIF on the pins that have them; the chip has four I2S data lines and four SPDIF lines |
| A19 | Pins 45 and 46 have I2S data / SPDIF alternates (SD0 / SPDIF0 and SD1 / SPDIF1); PCB800869 uses both pins for its LEDs (`spec/board/pcb800869.md`), so no I2S or SPDIF output is free on this board |
| A20 | The DP receiver has its own audio rows: Maud / Naud B6.20-25, channel status B6.26-2A, the VBID audio-mute bit B6.01 bit 4, a rate detector B6.50-62 with the same thresholds, buffer and state B6.70-75, an HBR flag B6.B0 bit 6, stream CRCs B6.B4-B6 (DP audio) and B6.B8-BA (I2S) |
| A21 | The reference build writes the DP audio rows at boot also with HDMI selected and no DP source |

## Order (how the reference behaves)

| key | fact |
|---|---|
| O1 | Boot: pin functions at 10 ms, DAC power at 605 ms, PLL at 625-632 ms, then the HDMI and DP audio blocks, the DVC (target 0), the mux, common-mode ready at 633 ms; then the DAC start order of A16 with the amp muted and the volume at 0, so the analog stage is up before any stream |
| O2 | Play gate: audio plays only while all hold: the user mute is off, the DAC is ready, samples arrive (rate code not 0, no AVMUTE, tracking on, no FIFO flag) and the picture is active |
| O3 | Unmute order: arm the FIFO watchdog, ramp the DVC up to the user volume in zero-cross steps, then release the amp mute LAST. The amp release of the stock firmware is the pin pattern 0, 1, 0 about 5 us apart (ends 0) |
| O4 | Mute order: the amp mute FIRST (pin 81 = 1), then the DVC target 0 and a wait in 1 ms steps for ramp done, at most 400 ms; then the watchdog off. Triggers: signal or packet loss, AVMUTE, FIFO error, a non-LPCM stream, an input change, a change of the output setting, the user mute, power saving |
| O5 | The DAC stays powered across a mute; power saving mutes, turns the watchdog off, sends the DAC back through depop with the drivers off, then common mode, DAC clock and all DAC power off (P06.D4 = 0x02, P06.C0 = 0x00, P06.C1 = 0x01); a wake runs the whole boot order again |
| O6 | No trace holds an unmute (no source sent audio in the traces). On the bench the reference build plays a 48 kHz LPCM stream: volume target and live gain 0x1FFF, pin 81 = 0, no FIFO flag; when the samples end it goes back to 0x0000 and pin 81 = 1. The order and the times inside both changes (O2-O4) still rest on the reference code and the stock binary only |
| O7 | The audio path has no HDCP gate; with an encrypting source audio follows HDCP only because the packets are encrypted with the picture (belief) |

## Controls

| key | fact |
|---|---|
| C1 | The stock volume is 0-100, mapped linearly to the 14-bit DVC target (0 -> 0, 50 -> 0x1FFF, 100 -> 0x3FFF); the analog DAC gain and the output gain stay fixed |
| C2 | The stock DDC/CI answers VCP 0x62 (audio speaker volume) get with maximum 100 and sets it (clamped to 100, stored); it has no VCP 0x8D (audio mute) and lists neither code in its capability string |
| C3 | EDID audio: a source sends LPCM only when the CTA block sets the basic-audio flag and carries an audio data block; the stock (unpatched) EDID had LPCM 2 channels at 32 / 44.1 / 48 kHz, 16 / 20 / 24 bit (short audio descriptor 09 07 07) and a speaker allocation block with front left / right (01). Silma's EDID declares no audio (`spec/edid_m0.md`) |

## What Silma does (MA)

| key | rule |
|---|---|
| S1 | Audio is a set of modules picked by the board description: input extractor (HDMI, DP), shared core (PLL, DVC, generator, peak detector), output (DAC, I2S, SPDIF, none), amp control (mute pin, shutdown pin, I2C part, none), jack detect. A board without audio rows links no audio code |
| S2 | The amp of PCB800869 stays muted in every image: no code path releases pin 81 until the user allows it (board row `amp_release = forbidden`); the play gate may open the DVC and the jack output without the amp |
| S3 | `svc_audio` owns the order: the DAC start timers, the play gate O2 and the mute / unmute order O3 / O4 (amp last on unmute, only after the volume read-back equals the target set last; first on mute; power saving powers the DAC down only after the mute ramp); a ramp up that does not finish in 1 s mutes again and is counted; it writes no register itself (verbs of the blocks and the board hook `board_amp_mute`) |
| S4 | `lib/audio` (pure, host-tested): fs from the rate code and from the 2 ms count, the expected CTS for a TMDS clock and N (A6), the CTS check within one measuring step of the receiver's clock, the DAC clock range (A12) and the volume law (C1); the CTS check compares with the nominal rate, so it is a judge for tests and never a play gate (A6: real sources are off by more than one step); the DAC stage times and the mute ramp bound (O4) are constants of `svc/svc_audio.h` |
| S5 | One owner of the port index P02.C9 (the HDMI receiver); audio rows of that port are verbs of ip/hdmi_rx, never a second writer |
| S6 | The EDID audio block is generated from the board's outputs: present only when the board has an output; the first audio EDID is a DEBUG image's |
| S7 | Volume over DDC/CI: VCP 0x62 and 0x8D, both in the capability string, only on boards with an output; DDC/CI sets are not saved to flash |
| S8 | Debug: the command C5 48 (DEBUG images without LAB and DP, `svc/svc_audio_dbg.c`): detector on / off, one look at the rows A4-A8, 16 bytes of the packet store, the served EDID with or without the audio blocks. It opens no output. The generator and peak detector test comes with the output stage |

## Debug window (C5 48 o v)

`svc_audio_win` (fixed XDATA DB80-DBA5, `X_AUDIO_DBG` in kernel/kshared.h; the host takes the address from the image
symbols), 38 bytes. Not cleared at boot: the host reads the sequence byte, sends a command, waits for the byte to step,
then reads the rest.

| byte | content |
|---|---|
| 0 | sequence, + 1 after each command |
| 1 | last operation: 0 detector off / on (v), 1 look, 2 packet store from address v, 3 EDID without / with audio (v) |
| 2 | result: 1 = done, 0 = the EDID did not read back (it is then not served), 2 = not now, nothing done: the receiver has no power, or (operation 3) the hot-plug line has not been raised yet |
| 3 | P02.CB (A8) |
| 4-7 | P02.CA[8A], [8B], [8C], [8D]: detector, rate code, count high, count low (A4, A5) |
| 8-12 | P02.CA[52]-[56]: CTS and N (A6) |
| 13-17 | P02.CA[57]-[5B]: channel status bytes 0-4 (A7) |
| 18-21 | P02.CA[03], [15], [30], [31]: FIFO control, tracking, output enables, watchdog |
| 22-37 | the 16 packet store bytes of operation 2 |

Operation 3 rewrites the EDID in the DDC RAM behind a NACK (`ip/ddc/ddc_feat.c`: the image's table plus the generated
audio blocks of `board/pcb800869/edid_feat.c`) with the hot-plug line low for 200 ms
(a C5 05 pause in that time: low until its end, 100 ms or more). The audio EDID lasts until the next
restart of the image; every image starts with the EDID without audio.
