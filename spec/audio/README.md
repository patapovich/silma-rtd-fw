# Audio (milestone MA): facts

RL6492 has one digital audio unit for every input. The HDMI receiver and the DP receiver each extract audio
samples from their stream; either one feeds the shared audio clock (a PLL that regenerates the sample clock),
the digital volume block, the stereo DAC and the analog outputs. PCB800869 wires the DAC to a 3.5 mm jack and to
a 2 x 2 W speaker amplifier whose mute is pin 81. Every image but LAB can start the output stage
(S9, S10): the setting Audio, default Off. The reference build plays a
stream it is sent (O6), although every EDID in use declares no audio. Design: `design:audio` (docs/design_notes.md).
What a board has: `audio` and `[sound]` of its file in `hw/boards/`; times of the output: `spec/chip/rl6492/audio.tsv`; what a source
is offered: `spec/audio/offer.tsv`. Open facts: `spec/open_facts.md` OF-AUD-*.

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
| A4 | Sample-rate detect: P02.CA[8A] holds the detector controls (enable, automatic load of the clock codes, rate-changed and no-audio flags); P02.CA[8B] bits 3:0 give a rate code: 0 none, 1 = 32 kHz, 2 = 44.1 kHz, 3 = 48 kHz, 4 = 64 kHz, 5 = 88.2 kHz, 6 = 96 kHz, 7 = 128 kHz, 8 = 176.4 kHz, 9 = 192 kHz, 10-15 = eight and sixteen times the base rates. The detector is off after reset and needs its set-up first (`spec/chip/rl6492/seq/rx_audio.tsv`): internal sine generator off, 44.1 and 48 kHz reported apart (the reset value merges them), a 2 ms window, the count limits for that window |
| A5 | P02.CA[8C] / [8D] give a 12-bit count of the audio packets in the window of [8C] bits 6:5 (0-3 = 1-4 ms); writing [8C] bit 4 takes the last count into the count bits. In the 2 ms window fs = count x 500 Hz: the limits 0x28 / 0x4C / 0x5C / 0x70 stand for 20 / 38 / 46 / 56 kHz |
| A6 | Audio clock regeneration: CTS at P02.CA[52], [53] and [54] bits 7:4, N at P02.CA[54] bits 3:0, [55] and [56] (20 bits each). The standard ties them to the TMDS clock: 128 x fs = f_TMDS x N / CTS; the recommended N is 4096 / 6272 / 6144 for 32 / 44.1 / 48 kHz at the common TMDS clocks. The registers hold the pair of the last strobe (P02.CA[51] bit 1), also after the audio has ended: they count only while the rate code is not 0. The CTS follows the source's real audio clock, not the nominal rate: a source seen on the bench runs 860 ppm slow (CTS 98717 for a nominal 98632), and sends about 34.2 kHz with the N of 48 kHz in the first 2-3 s after some starts |
| A7 | IEC 60958 channel status of the stream at P02.CA[57]-[5B]; the audio infoframe sits in the packet store (P02.CD index, P02.CE data), its coding-type nibble at store offset 0x15 |
| A8 | Stream status, direct (readable through any debug slave): P02.CB bit 6 = AVMUTE from the source, bit 4 = the stream is not LPCM, bit 2 = FIFO overflow, bit 1 = FIFO underflow. Bit 3, a lock flag of the audio PLL on older chips, is always 0 |
| A9 | A hardware watchdog (P02.CA[31] bits 2:1) mutes the output by itself when the FIFO fails; it is armed only while audio plays (its flags are cleared first, then both bits are set) |
| A10 | Mute paths of the receiver: output enables at P02.CA[30] (bit 5 = the output gate the reference code closes for a non-LPCM stream), the AVMUTE enable P02.C2 bit 3, and a gain ramp with a zero-cross window at P02.CA[05]-[0E]. In older parts of the family the hardware sets the two output bits (6, 5) back to 0 while the audio PLL has no lock (not seen on this chip) |
| A11 | Audio PLL: VCO 378 MHz from the 27 MHz reference (M = 28, K = 2); P02.CA[11] = 0x1A, then P02.CA[38] is powered one bit at a time (00, 01, 03, 07) with about 2 ms between the writes; it lives in the HDMI port page but serves both inputs (DP gives only its own clock codes and tracking) |
| A12 | FIFO tracking: P02.CA[15] = 0xE0 at boot (tracking off, detector on); with a rate code other than 0 the reference code turns tracking on (bits 3:2) and sets the DAC clock range from fs: up to 64 kHz 00, up to 128 kHz 01, above 10 (P06.D4 bits 7:6). Tracking locked = P02.CA[15] bits 3:2 = 11. A changed rate: tracking off, then the nominal fine tuning code loaded again (P02.CA[31] bit 6 pulse); the boundary I code is 0x40 while the tracking starts and 0x02 from 100 ms on |
| A13 | Internal sine generator: P02.CA[03] bit 4 (on at reset; the stock boot turns it off). It plays at full scale. A peak detector per channel (P08.C0-CB, needs an enable write) sits before the DVC, so the volume does not change it: it flags a sample whose size is above the threshold, P08.C2 left and P08.C7 right in steps of 1/128 of full scale (bit 7 of the byte has no effect); the flags stay until a 1 is written to them. It and the DVC read-back can check the digital path without a source |
| A14 | Digital volume (DVC, page 08): control P08.A0 (0x8F at boot), a 14-bit linear target at P08.A5 bits 5:0 and P08.A6, applied by P08.A7; ramp in dB steps (1, 1/2, 1/4, 1/8 dB) inside a zero-cross window; live gain read-back at P08.A7 bits 5:0 / P08.A8, ramp done at P08.A9 bit 7. The block gets its samples and its clock over the receiver's output lines: with P02.CA[62] = 0x00 (the reset value) the gain in use never moves, not even with the block off; the reference writes 0xFF |
| A15 | DAC (page 06): power P06.C0 (reference build 0xFB), depop and common-mode voltage 1.65 V at P06.C1 (0xF1), clock P06.D4 (0x12 at boot), DAC gain P06.D2 / D3 = 0x57 latched by P06.D2 bit 7; line out P06.C6 and headphone P06.C7: mute bits 7:6, normal bit 3; analog gain P06.C8 0-10.5 dB in 1.5 dB steps; source mux P06.E0 |
| A16 | DAC start order: initial, then charge after 100 ms (the outputs are selected), then depop after 500 ms (output drivers on), then normal after 100 ms (P06.C6 / C7 bit 3 = 1): the DAC is ready about 0.7 s after its power-on. Stock times 633 / 875 / 1387 / 1493 ms; reference build 2270 / 2372 ms for the last two steps |
| A17 | Output mux: P6F.01 = the DAC source and P6F.00 = the I2S / SPDIF source, 0-5 = inputs D0-D5, 6 = the ADC |
| A18 | Pin functions: pins 69-75 carry the analog audio functions with code 3 (71 = DAC reference, 72 / 73 = speaker out L / R, 74 / 75 = headphone out L / R); code 4 = I2S, code 5 = SPDIF on the pins that have them; the chip has four I2S data lines and four SPDIF lines |
| A19 | Pins 45 and 46 have I2S data / SPDIF alternates (SD0 / SPDIF0 and SD1 / SPDIF1); PCB800869 uses both pins for its LEDs (`spec/board/pcb800869.md`), so no I2S or SPDIF output is free on this board |
| A20 | The DP receiver has its own audio rows: Maud / Naud B6.20-25, channel status B6.26-2A, the VBID audio-mute bit B6.01 bit 4, a rate detector B6.50-62 with the same thresholds, buffer and state B6.70-75, an HBR flag B6.B0 bit 6, stream CRCs B6.B4-B6 (DP audio) and B6.B8-BA (I2S) |
| A21 | The reference build writes the DP audio rows at boot also with HDMI selected and no DP source, after the HDMI receiver's (`spec/chip/rl6492/seq/dprx_audio.tsv`) |
| A22 | DP rate and count: B6.61 bits 7:4 give the rate code of A4, B6.61 bits 3:0 and B6.62 the count of A5 in the window of B6.50 bits 3:2; the detector is B6.50 bit 7. The samples' rate from the stream: fs = Maud / Naud x link symbol clock / 512, with the pair the write of B6.00 bit 5 copied to B6.20-25 (they read 0 without it, as A6). At RBR (162 MHz) the pairs of a laptop's 48, 44.1 and 32 kHz give 48.0, 44.1 and 32.0 kHz, with the codes 3, 2, 1 and the counts 96, 88, 64 of 2 ms |
| A23 | DP buffer and tracking: the sample buffer runs with B6.B0 bit 7 and its state machine B6.74 bit 7; tracking on = B6.81 bit 7 and B6.92 bit 7, off = both 0, then the strobe B6.7C bit 7 loads the nominal fine tuning code again; the boundary I code B6.84 is 0x40 while the tracking starts and 0x02 when it is steady (as A12). B6.70 bit 0 = overflow and bit 1 = underflow stay until a 1 is written; after an overflow that does not clear, the state machine goes off and on. The hardware mute on these two flags is B6.39 bits 7:6, armed while audio plays (as A9). The output gate is B6.B3: 0xFF open, 0x00 closed. On the bench a laptop's samples reach the audio unit this way, at their level and with the channels the right way round, and both flags stay 0. On a fault (made with a wrong clock code): a clock 8 % slow sets the overflow flag and one 8 % fast the underflow flag within 30 ms, and the armed mute clears B6.74 bit 7 by itself: the buffer stands still, it does not start again when the flags are cleared, and the gate and the gain stay as they were. With the watches off only the flags come. So Silma's poll finds the receiver's audio side off (not the flags), sets the path up anew and plays again 0.81 to 0.83 s after the ramp down starts |
| A24 | DP mute and coding: the audio mute of the VB-ID (B6.01 bit 4) stands for the AVMUTE of A8; a source may set it as well when it sends no audio, but the laptop left it 0 with its tone ended and set it only with the outputs of its audio codec muted (the rate code and the count go on then), so the end of the samples is taken from the rate code and count (A22), not from this bit; B6.B0 bit 4 = the stream is not LPCM, bits 3:0 = the packets' coding type, 0 for LPCM (and 0 as well for the stream, marked not LPCM in its channel status only). On a lane with bit errors single reads of the VB-ID are wrong (seen for its no-video bit in 2 to 4 % of the passes), so Silma changes the mute after 5 polls (50 ms) that agree |
| A25 | Line-in converter (P06.B0-B7, pins 69 / 70) with open inputs: its samples reach the peak detector of A13 with P06.D1 bit 3 = 1, whatever P6F.01 says (0 = the receivers' samples). The digital gain is 0.75 dB a code over the whole range 0x00-0x3F (-17.3 to +30.1 dB around 0x17); the mutes and the gain codes take effect with P06.B6 bit 7 only. The high-pass filter takes an offset of 1.8 % of full scale off; what is left is noise of 2-3 / 65536 of full scale at 0 dB, about 95 at +30 dB. P06.B4 bits 5:4: 1 swaps the channels, 2 / 3 give both the left / the right one. The boost bits of P06.B5 change nothing. Analog gain, input buffer, clock select and the function of the pins change neither offset nor noise, so what they do is open |

## The sound parts of PCB800869

| part | what is known |
|---|---|
| outputs | pins 72 / 73 speaker out L / R, 74 / 75 headphone out L / R, 71 DAC reference (A18) |
| speaker connector | SP OUT, 2 x 2 W, behind an amplifier; no speakers on the bench board |
| amplifier | part number not known (OF-AUD-AMP) |
| amplifier mute | pin 81 (MCU pin register FE24, open drain), 1 = muted, reset 1: the safe state at reset, in safe mode and on every fault path. The stock firmware drives it only on mute / unmute; its release pattern is 0, 1, 0 about 5 us apart (ends 0), not used until the amplifier is known |
| jack detect | none: the factory firmware reads no candidate pin (24, 80, 82, 88, 91); a wire from the jack to one of them is not ruled out (OF-AUD-JACK) |
| digital outputs | none: pins 45 / 46 (A19) drive the LEDs |

## Order (how the reference behaves)

| key | fact |
|---|---|
| O1 | Boot: pin functions at 10 ms, DAC power at 605 ms, PLL at 625-632 ms, then the HDMI and DP audio blocks, the DVC (target 0), the mux, common-mode ready at 633 ms; then the DAC start order of A16 with the amp muted and the volume at 0, so the analog stage is up before any stream |
| O2 | Play gate: audio plays only while all hold: the user mute is off, the DAC is ready, samples arrive (rate code not 0, no AVMUTE, tracking on, no FIFO flag) and the picture is active |
| O3 | Unmute order: arm the FIFO watchdog, ramp the DVC up to the user volume in zero-cross steps, then release the amp mute LAST. The amp release of the stock firmware is the pin pattern 0, 1, 0 about 5 us apart (ends 0). The factory firmware does not wait for the end of the ramp: the pattern comes within 0.1 ms of the take-over of the target |
| O4 | Mute order: the amp mute FIRST (pin 81 = 1), then the DVC target 0 and a wait in 1 ms steps for ramp done, at most 400 ms; then the watchdog off. Triggers: signal or packet loss, AVMUTE, FIFO error, a non-LPCM stream, an input change, a change of the output setting, the user mute, power saving. Seen in the factory firmware: AVMUTE, a FIFO flag, the end of the samples, the end of the signal; not a stream marked non-LPCM (A8), which it plays on |
| O5 | The DAC stays powered across a mute; power saving mutes, turns the watchdog off, sends the DAC back through depop with the drivers off, then common mode, DAC clock and all DAC power off (P06.D4 = 0x02, P06.C0 = 0x00, P06.C1 = 0x01); a wake runs the whole boot order again |
| O6 | No trace holds an unmute (no source sent audio in the traces). On the bench the reference build plays a 48 kHz LPCM stream: volume target and live gain 0x1FFF, pin 81 = 0, no FIFO flag; when the samples end it goes back to 0x0000 and pin 81 = 1. The order and the times inside both changes (O2-O4) were seen in the emulator with the factory firmware only |
| O7 | The audio path has no HDCP gate; with an encrypting source audio follows HDCP only because the packets are encrypted with the picture (belief) |

## Beside the maker's public driver

The Linux driver of another chip of the maker drives the same receiver block (`PUB:bpi-w2/hdmiHdmi.c@6e6aefc3`, registers
`PUB:bpi-w2/HDMI_fw.h@6e6aefc3`). Silma follows the factory firmware of this chip; the table says where the two ways part and
why Silma's stays. Nothing of the driver is copied.

| key | topic | the public driver | Silma | why |
|---|---|---|---|---|
| D1 | sample rate | computed by software from N, CTS and the TMDS clock, taken after two equal readings; the rate detector is never used and the hardware's own steps (P02.CA[9F] bits 7:4) are off | the rate detector gives the code and the count (A4, A5), 8 counts in a row must fit; the hardware loads the clock codes | the factory's way; it needs neither N / CTS nor the TMDS clock, and a source that sends a wrong rate under the N of 48 kHz (A6) is seen at once |
| D2 | reading N / CTS and the channel status | sets the strobes P02.CA[51] bits 1:0 and waits up to 150 ms until both read 0 | sets the strobes and reads at once | the bits are write-only on this chip and read 0 from the first look on, so a wait for 0 measures nothing; the new pair stands at the first read, a pair comes every 1 ms at 48 kHz, and a strobe takes only complete ones. Old values have another cause: the last pair stays when the audio ends, so N / CTS and the channel status count only while the rate code is not 0 |
| D3 | clock lock | tracking by N / CTS first, then P02.CB bit 3 must stay 0 for 20 ms (up to 25 tries); looked at again while audio plays, 1 = start again | the count beside the code (S4) and the FIFO flags P02.CB bits 2:1; the tracking by N / CTS (P02.CA[15] bit 4) is never on | this chip has neither: the flag stays 0 even with the audio PLL off, and the tracking bit, the phase error P02.CA[2B] and its limit P02.CA[2C] take no value |
| D4 | tracking gate P02.CA[31] bit 5 | set 20 ms after the tracking is switched on, cleared first when audio ends | set once in the set-up, before the tracking (`rx_audio_play.tsv` step 20) | the gate does nothing while P02.CA[15] bits 3:2 are 0, so the order does not matter; the value is the factory's |
| D5 | tracking codes P02.CA[20]-[27] | trend and boundary I 0x0005 (boundary also 0x0001), P 0x02FF | I 0x0002, P 0x7FFF, boundary I 0x0040 for the first 100 ms (A12) | the factory's values for the audio PLL of this chip; the public chip has another PLL |
| D6 | FIFO levels P02.CA[1B] | target 14 samples, distance of the boundary 4, later 7 | target 14 (reset value), distance 6 | the factory's value |
| D7 | hardware mute on a fault | five watchdogs armed at the unmute: FIFO underflow and overflow, audio PLL without lock (P02.CA[31] bit 3), change between linear PCM and coded audio (bit 4), TMDS clock gone (P02.CA[32] bit 7) | the two of the FIFO (A9) | D8 |

D8, the three other watchdogs: not used, and not tried with audio.

- Audio PLL without lock: the bit takes no value on this chip, like the flag it would watch.
- TMDS clock gone: the bit exists, but without the clock no samples arrive and the FIFO, about 14 samples deep (0.3 ms at 48 kHz,
  ), runs empty: the underflow watchdog that is armed while audio plays (A9) mutes then.
- Change between linear PCM and coded audio: the bit exists and would mute without software. Silma reads the same status
  (P02.CB bit 4) in every step and closes the output gate within 10 ms (S9); the hardware takes that status from the channel
  status too, whose block lasts 4 ms at 48 kHz, so little is left to gain. No HDMI source on the bench
  sends coded audio, so a try could show no effect. To be taken up again with a source that does, if the change can be heard.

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
| S2 | The amp of PCB800869 stays muted in every image: no code path releases pin 81 until the user allows it (`amplifier = always muted` in the board's file); the play gate may open the DVC and the jack output without the amp |
| S3 | `svc_audio` owns the order: the DAC start timers, the play gate O2 and the mute / unmute order O3 / O4 (amp last on unmute, only after the volume read-back equals the target set last; first on mute; power saving powers the DAC down only after the mute ramp); a ramp up that does not finish in 1 s mutes again and is counted; it starts only when the gain in use reads 0, because a ramp runs with the samples only, never behind a closed output gate: `svc_audio_run` keeps that gate closed while an old gain is in use and sets the gain to 0 at once with the volume block off (P08.A0 bit 7 = 0); it writes no register itself (verbs of the blocks and the board hook `audio_amp_mute`). Steps: `spec/chip/rl6492/seq/audio_out.tsv`, `spec/chip/rl6492/seq/rx_audio_play.tsv` |
| S4 | `lib/audio` (pure, host-tested): fs from the rate code and from the 2 ms count, the expected CTS for a TMDS clock and N (A6), the CTS check within one measuring step of the receiver's clock, the DAC clock range (A12); `lib/audio_play` is what an image links: does the sum of 8 counts fit the rate code (1/32 wide), the clock range by rate code, the ramp window, the volume law (C1), in 8 / 16-bit math checked against `lib/audio`; the CTS check compares with the nominal rate, so it is a judge for tests and never a play gate (A6: real sources are off by more than one step); the DAC stage times and the mute ramp bound (O4) are constants of `svc/svc_audio.h` |
| S5 | One owner of the port index P02.C9 (the HDMI receiver); audio rows of that port are verbs of ip/hdmi_rx, never a second writer |
| S6 | The EDID audio block is generated from the board's outputs: present only when the board has an output, and served only while the setting Audio is On (S10) |
| S7 | Volume over DDC/CI: VCP 0x62 (0-100) and 0x8D (01 mute, 02 unmute), both in the capability string, only in the images with the output (`spec/ddcci/vcp.tsv` column image); DDC/CI sets are not saved to flash; a volume above 100 is ignored, not clamped |
| S8 | Debug: the command C5 48 (DEBUG images without LAB, `svc/svc_audio_dbg.c`): detector on / off, one look at the rows A4-A8, 16 bytes of the packet store, the served EDID with or without the audio blocks, and the output of S9: up / down, internal generator, volume and mute, peak detector threshold; and the setting of S10 as a key change. No operation releases the amplifier |
| S9 | The output (`svc/svc_audio_run.c`, code bank 7; every image of a board with an audio output but LAB, `lib/audio_image.h`): off until the setting Audio is On (S10) or C5 48 04 01 comes, so an image that gets neither leaves the audio registers at their boot values. Then a step each 10 ms: the audio PLL (one calibration bit a step), the receiver's audio path, the rate judged from the code AND the count (8 windows), 100 ms of tracking, then the service of S3 opens the volume; it starts at volume 0. The output gate (A10) is checked in every step: open only for LPCM, and before the first ramp up only once the gain in use is 0; in a step that closes it no ramp up starts, because the volume block is off then and would take the new target at once. The audio PLL goes off only after the ramp down. A rate change, a FIFO flag, AVMUTE, a non-LPCM stream, a dark panel or a receiver without power mute first; the clock range and the ramp window change only while nothing plays. Panel power off (power saving) takes the DAC down after the ramp, then the receiver's audio path and the audio PLL (receiver step 6); until the panel has power again nothing of the audio path is started, whatever the source sends or the receiver service looks at, and the step runs each 100 ms; then the whole start runs again. C5 48 04 00: ramp down, DAC off, audio PLL off. On the bench it comes back to play after every end of the tone, picture off, hot-plug pulse and power saving, and holds a steady tone for 15 min without a fault |
| S10 | The settings (`svc/svc_audio_set.c`, the images of S9; `spec/settings/values.tsv` audio, volume, audio_mute): Audio On = the EDID with the audio blocks and the output up at the stored volume and mute; Off (the default, and the value 1 of records made before the setting worked) = the EDID without audio, ramp down, DAC and audio PLL off. A changed EDID is written behind a NACK with the hot-plug line low for 200 ms, so the source reads it again; before the receiver service has raised the line for the first time the bytes change without a pulse; the pulse waits while the settings store works on the flash. Volume and mute change the output only. The store hands the values over at its load, at every change and at a settings reset. The menu has them on the page Audio (`../osd/README.md` "Audio page") |
| S11 | The input of the output (`svc/svc_audio_run.c`, DP images; `ip/dp_rx/dp_audio.c`, bank 7): the receive path select P0B.00 bit 0 names the receiver whose samples play, written by the DP receive path. S9 stays one state machine: the same steps, the same rate check and the same mute rules read the poll of that receiver, and the clock source of the audio PLL (P02.AB bit 0) follows it. A path that changes while audio plays mutes first, stops the DP receiver's audio, then runs the start again with the other source; the DAC stays up. A reset of the DP receiver takes its audio set-up away: the poll sees it and the start runs again. The HDMI receiver keeps its power for the audio PLL (A11). The internal generator sits in the HDMI receiver and plays on the HDMI path only. A DP source sends audio only when its EDID declares it, so the setting Audio changes that EDID too: hot-plug low first, then the copy, high in a later pass; a running DP picture trains again. A source decides about sound when it sets a video mode: after the changed EDID it must set one again, as a desktop does by itself. With DP selected, no DP picture for 10 s and an HDMI source there, the input service goes back to auto (`../dp/README.md` "Input select"), and audio goes with the receive path. Played on the bench from one laptop at RBR, HBR and HBR2, also in the release image with DP, where the input select is auto; registers only |
| S12 | A board without the chip's DAC (`ip/audio/audio_dout.c`): the I2S and SPDIF source (A17) is the receivers, the pins get their digital function (A18), and the output has no start stages; the mute and volume order of S3 and the amp hook stay. The board description picks the kind of output (`tools/gen_audio_cfg.py`, the line `audio` of `hw/boards/<board>.conf`); a board with `outputs none` links no audio code. Both are compile checks (`make audio-configs`, `tests/host/boards/`): no such board exists, nothing of it has run on a chip, and whether the volume block acts on the digital lines is open (OF-AUD-DOUT) |
| S13 | A board with a line-in (`ip/audio/audio_linein.c`, `spec/chip/rl6492/seq/audio_linein.tsv`): `linein` among the `inputs` of the board description picks the module (`AUDIO := linein`, the DAC plus the converter behind pins 69 / 70). The line-in plays like the generator of A13: the audio PLL at the 48 kHz clock with the receiver's samples off, source 6 of the mux (A17), the volume block and the DAC as for a stream, so the mute, volume and amp order of S3 stay. Until a board says what selects it, the DEBUG command does (C5 48 05 02). The clock starts first; the mutes and gains of the converter take effect only when P06.B6 bit 7 is written, so that write comes after the mute bits are off (before it, or with the mutes still on, every sample is 0). No such board exists: an image of the module ran on PCB800869 with nothing on the two pins (A25), which shows the converter and its digital part but nothing of an input signal (OF-AUD-LINEIN) |

## Debug window (C5 48 o v)

`svc_audio_win` (fixed XDATA DB80-DBA5, `X_AUDIO_DBG` in kernel/kshared.h; the host takes the address from the image
symbols), 38 bytes. Not cleared at boot: the host reads the sequence byte, sends a command, waits for the byte to step,
then reads the rest.

| byte | content |
|---|---|
| 0 | sequence, + 1 after each command |
| 1 | last operation: 0 detector off / on (v), 1 look, 2 packet store from address v, 3 EDID without / with audio (v), 4 output down / up (v), 5 stream / internal generator (v), 6 volume v = 0-100, bit 7 = mute, 7 peak detector threshold v (0-127 of 128, bit 7 has no effect), 0 = off, 8 the setting Audio v (0 Off, 2 On) |
| 2 | result: 1 = done (operation 3: taken, the pulse and the copy follow within 20 ms; a copy that does not read back sets the EDID error bit and is not served), 2 = not now, nothing done: the receiver has no power, (operation 3) the hot-plug line has not been raised yet, (operations 5-7) the output is not up, or (operation 8) the store has not loaded yet or refuses the value |
| 3 | P02.CB (A8) |
| 4-7 | P02.CA[8A], [8B], [8C], [8D]: detector, rate code, count high, count low (A4, A5) |
| 8-12 | P02.CA[52]-[56]: CTS and N (A6) |
| 13-17 | P02.CA[57]-[5B]: channel status bytes 0-4 (A7) |
| 18-21 | P02.CA[03], [15], [30], [31]: FIFO control, tracking, output enables, watchdog |
| 22-37 | the 16 packet store bytes of operation 2 |

While the receive path is the DP receiver's (DP images, S11), operation 1 reads that receiver instead, bytes 3-21:
B6.01, B6.50, B6.61, B6.62 (as bytes 3-7: status, detector, code and count), Maud B6.20-22 and Naud B6.23-25 of a new
pop-up, channel status bytes 0-4 (B6.2A down to B6.26), B6.70 (buffer flags), B6.74, B6.81, B6.B0. DBF9 below tells which
receiver plays. Operations 0 and 2 stay the HDMI receiver's.

Operation 3 rewrites the EDID in the DDC RAM behind a NACK (`ip/ddc/ddc_feat.c`: the image's table plus the generated
audio blocks of `build/board/pcb800869/edid_feat.c`) with the hot-plug line low for 200 ms, on the path of S10; an EDID that
already has the asked form is left alone, with no pulse. It lasts until the setting Audio changes or the image restarts;
every image starts with the EDID without audio.

## Run block (the output)

Fixed XDATA behind the window, valid after the first start of the output (Audio On or C5 48 04 01) (`kernel/kshared.h` X_AUDIO_*); the bench reads it, nothing in the
image depends on a reader. Two-byte values are low byte first unless noted.

| address | content |
|---|---|
| DBA6-DBA9 | last poll: flags (bit 0 AVMUTE, 1 not LPCM, 2 FIFO), rate code, count high, count low |
| DBAA-DBB0 | what the service sees: panel powered, user mute, stream good, picture, volume, time in ms (2) |
| DBB1-DBB7 | the service: state (0 off, 1-3 DAC start, 4 wait, 5 ramp up, 6 play, 7 ramp down), start of the state (2), volume set, target (2), ramps up that timed out |
| DBB8-DBBF | receiver step (0-3 PLL, 4 set-up, 5 runs, 6 off while the panel has no power), generator plays, generator asked, rate code, tracking (0 off, 1 new, 2 steady, 3 ends after the ramp down), gate closed, looks, FIFO faults |
| DBC0-DBC8 | sum of the counts (2), start of the tracking (2), volume read-back (2), peak flags (bit 1 L, 0 R), set-ups, states logged |
| DBC9-DBF8 | log of the last 16 states: state (16), time high (16), time low (16), written round by "states logged" |
| DBF9 | the input the output was started for: 0 = HDMI receiver, 1 = DP receiver (S11) |

A read over 0x35 can fall inside a step. DBAC is 0 from the start of the step until the stream is judged, and with the DP receiver playing DBA6-DBA9 hold the
HDMI receiver's values for a moment. The rate code in DBBB and the state in DBB1 change only when the service takes them.
