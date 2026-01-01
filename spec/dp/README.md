# DisplayPort receiver on the USB-C input (milestone M4): spec draft

Status: **draft**, code started. The register rows the sequences name are in `spec/chip/rl6492/regs.tsv`; rows a
moved sequence uses carry `m4` in their `use` column, the others an empty one (notes "prio M4 draft"). The
sequences of the firmware stage live in `spec/chip/rl6492/seq/` (`dprx_power`, `dprx_aux_init`, `dprx_train`, `dprx_mac_msa`).
Step tables of the DP receiver are listed in `spec/chip/rl6492/seq/tables_dp.tsv` and generated into
`chip/rl6492/seq_tables_dp.c` / `.h`, which only the images with the USB-C input link (`SILMA_DP=1`): what `make` gives for a board
whose file names the input, release and `DEBUG=1`, with the updater beside it (variants `pcb800869-dp-l1b` and
`pcb800869-debug-dp-l1b`). `PARTS=-usb-c` leaves it out, to compare with; no LAB image has it.

Builds (`docs/DECISIONS.md` 2026-12-17 and 2027-01-02): the image with the USB-C input is the only one of the board and the one it
rests on. It is a release image in every respect: the same gates,
the release state trail as the only debug slave service (no poke, no C5 commands, so no C5 40 select: the input is
chosen in the menu, picture / Input), the same release pre-check. On HDMI it behaves as the release image: the
select is `auto` at boot, so with nothing on the USB-C port (or a partner that does not train a DP link) the HDMI
input is shown as before, and only a DP source that reaches an accepted description takes the screen (section
"Input select"). Its HDMI parity proof is the release suite of the bench on the release DP image (m4-29); the DP
part itself is proven with laptops on the DEBUG image with the USB-C input.

## Board (spec/board/pcb800869.md, section "USB-C DP input")

- Input D0 = a DisplayPort receiver behind the "USB-C video" receptacle (DP Alt Mode), EDID in DDC RAM 0: `ip/ddc/ddc_dp.c` copies the HDMI input's there with the name "Silma DP" as EDID 1.4 with ten bits a component
  (`spec/edid_m0.md`, "The copy of the USB-C input"), and the AUX block serves it as the I2C device 0x50. DDC/CI at 0x37 is `spec/ddcci/README.md`, row "Channel". Before that a source's EDID requests got a NACK.
- Up to 4 lanes; the chip's limit on this input is 5.4 Gbit/s per lane (HBR2) (4 lanes stand at it).
- No HPD pin: hot-plug and IRQ_HPD go to the source as USB-C attention messages (M4 USB-C stage).
- AUX on the SBU pins 7 / 8 (pin function 0x03 at reset).
- Lane map by plug orientation in DPRX_LANE_MUX (pin assignment C: unflipped 0x4B, flipped 0xE1; E: 0xB4 / 0x1E), a
  P/N swap of physical lanes 0 and 2 (C) or 1 and 3 (E) in DPRX_LANE_POL and the lane of the link clock: values of the
  factory firmware, written by `chip_dp_lanes` at DP Configure; right for
  pin assignment C in both plug orientations, E not run (OF-M4-09). Pin assignment D takes the map of C
  and terminates logical lanes 0 and 1 only: DPRX_COMBO_LANES = 0xFC on CC1, 0xF3 on CC2 (the picture on CC1:
  ).
- No retimer, USB hub or external port controller; the CC / PD logic is on the chip.

## Register blocks (rows in spec/chip/rl6492/regs.tsv)

| page | block (functional names) | rows | what is known |
|---|---|---|---|
| 0B | DPRX_PHY_CTRL, _LANE_*, _CDR_READY, _SCRAMBLE, _DESKEW*, _CHFIFO_*, _EQ_CRC_*, _TPS*, _ERR_ACC, _SIGDET_* | 23 registers | layout of 14 register databases; the path select (P0B.00, HDMI = 1) is Silma's since M1b |
| B5 | MAC output, measure, stream CRC, stream clock regenerator | rows of the timing generator, the video FIFO, the outputs and the stream clock (`DPRX_GEN_*`, `DPRX_PIXGEN_*`, `DPRX_VIDEO_OUT`, `DPRX_SCLK_*`) | the clock generator serves HDMI deep colour and the DP stream (OF-DP-5) |
| B6 | DPRX_MSA_*, DPRX_VBID, DPRX_SEC_* | 31 registers | MSA as received, VB-ID, change flags, interrupt enables; audio and packets later |
| B7 | DPRX_AUX_*, DPRX_DPCD_*, DPRX_FAKE_LT, DPRX_LT_STAGE | 61 registers | AUX engine, the access port of the on-chip DPCD memory, write interrupts per DPCD range, four programmable address matches |
| 17, 1A, 1C | D0 PHY (DFE engine, analog, digital) | the registers a link training writes or reads, with fields; the other rows are whole registers the factory firmware writes | register layout of the register databases, values per link rate from the two reference firmwares (`seq/dprx_lanes.tsv`); lock with a real source open (OF-M4-13) |
| 65 | TYPEC_PD_RX_*, TYPEC_PD_RX0-2_*, TYPEC_PD_TX_* | 27 registers | the USB PD block's message layer: receive FIFOs 0-2 (header, length, address, counting data port), the FIFO in use and freed flags, received / hard reset flags, transmit packet, header, FIFO, start bit and result, message id counter resets; field layout of the register database, use by the reference build (FIFO freeing, data byte order, start bit, result bits), and a laptop comes to its contract with it; 8 of them written by the factory boot. Read and written by ip/typec/typec_pd.c (DP build only) |
| 65 | TYPEC_PD_* set-up (clocks, BMC transmitter / receiver timing, resets, receive kinds, acknowledgment, retries, flag registers of the three FIFOs) | 59 registers | the PD block's set-up as the factory boot writes it, the attach-time writes of the reference build (BMC enable, resets, receive kinds, retries); rows of the draft sequences `seq/typec_*.tsv`, empty `use` until the port driver reads them |
| 64, 66, 7F | TYPEC_BB_*, TYPEC_CC_*, TYPEC_BMC_*, TYPEC_ADC_*, TYPEC_VBUS_* | 9 + 60 registers | the CC state machine and ADC registers the factory boot touches first, then (m4-8d) the CC block's clocks, deglitch, debounce, comparator trims, BMC analog, the state machine's state / VBUS / level registers, the VBUS ADC's set-up, channel 0 result and VBUS thresholds; field layout of the register database |
| 6F | PWR_RXPORT_FIRST_GROUP (D0), PWR_RXPORT_SECOND_GROUP (D1) | 2 registers | never written by the factory boot, nor by Silma: the DP picture needs no write (OF-DP-2) |

Field names are those of the register databases (the chip with the most common layout); meanings are
our own words. Behaviour beyond the field names (which DPCD ranges the hardware serves, what the write interrupts
cover, hardware-answered training) is until a trace or bench read confirms it.

## Sequences (spec/chip/rl6492/seq/dprx_*.tsv)

| file | content |
|---|---|
| `dprx_power.tsv` | USB-C group power-up, analog isolation; the DP / USB3 PHY group is the HDMI receiver's (rx_power) |
| `dprx_aux_init.tsv` | AUX analog and digital set-up, DPCD table load, hardware replies on, DPCD write interrupts, address match 3 on 0x210-0x21F |
| `dprx_train.tsv` | the firmware's answer to link training: lane count, pattern 1 check, status bytes, pattern 2 / 3 CRC check, alignment |
| `dprx_lanes.tsv` | the lane receivers: set-up at DP Configure, then per training write the set-up of pattern 1 (clock recovery, by link rate) and of pattern 2 / 3 (equalizer, band correction), the pattern checks and the end |
| `dprx_mac_msa.tsv` | once the link is trained: video stream present (VB-ID), MISC and MSA read twice, the record held until the link or the stream drops |
| `dprx_stream.tsv` | after an accepted description: scaler input to the DP receiver, the made timing, the stream clock PLL and its tracking, the video FIFO, R, G and B out; the output off at the stream's end |
| `dprx_sdp.tsv` | the DRM InfoFrame of an HDR picture (DP images, setting HDR): packet slot 0 of the secondary data, its flag, the transfer function in the packet memory |

### USB-C port as a PD sink (`spec/chip/rl6492/seq/typec_*.tsv`)

The port driver `ip/typec/typec.c` (DP build, code bank 5) runs them; their write rows carry `use` = m4. The plain
writes are the step tables `typec_setup`, `typec_attach` (parameter slots `cc_sel`, `cc_on`: the connected pin) and
`typec_detach` of `spec/chip/rl6492/seq/tables_dp.tsv`, played by `chip/rl6492/chip_dp.c` (`chip_typec_*`, the common code area:
banked code reaches the sequencer only through it). The writes of W1C bits (the flag clears) and the arm of the attach
state machine stay C in `ip/typec`; the set-up plays its table first, so the interrupt enables, the transmit set-up
and the VBUS thresholds go before the flag clears (the factory interleaves them). Host test
`tests/host/test_typec.c` compares the driver's own set-up writes with this file's rows at run time.

A trace of the factory boot comes from an emulator whose registers start at 0x00 and whose efuse answers no trims: a
value the firmware makes by read-modify-write lacks the chip's reset bits there, and a value it takes from the efuse
shows as the fixed fallback. Both were missed in the first set-up table (`typec_setup` steps 53, 70 and 31-50).
The first table of the AUX set-up (`dprx_aux_init` steps 22, 28-31, 34) and the combo PHY mode byte (`chip_dp_lanes()`)
lacked reset bits for the same reason.

| file | content |
|---|---|
| `typec_setup.tsv` | once after the USB-C group is up: CC and PD block clocks, BMC transmitter / receiver timing, CC deglitch, debounce (110 / 10 ms), comparator and termination trims, VCONN off, PD block options and acknowledgment, the block held in reset, every flag cleared with its interrupt off, VBUS ADC channel 0 on with the VBUS-on / -off threshold 161 (3.8 V in the scale of OF-M4-A0, the USB-C sink's VBUS-present level), then the attach state machine armed as the factory boot arms it (dual role, try-sink) and connected; the same arm again when the state machine has stood 90 ms as the source (Silma never sources VBUS: a dual-role laptop in its own try-sink state would wait for VBUS for ever, the factory sources VBUS there and stays the source); armed as a sink only (6631 = A0) once VBUS has been up 500 ms without an attach, and as before when VBUS goes (OF-M4-20) |
| `typec_trim.tsv` | right after the table of `typec_setup.tsv`: the chip's own trims from its efuse (CC comparator references, CC terminations, VBUS ADC reference, BMC thresholds and swing, VBUS comparator, pull resistors of the AUX pair) over the fixed ones; a chip without trims (efuse 0xA9 bits 7:5 = 0) or a read that does not finish keeps the fixed ones. Read only, C in `ip/typec/typec_trim.c` (never-write rules M1A.EFUSE.*), host test `tests/host/test_typec_trim.c` |
| `typec_attach.tsv` | the attached sink state with VBUS: detection of the connected CC pin only, BMC line receiver on, SOP and hard reset taken, the receiver's expected header fields, both message id resets released, BMC on, every PD reset released (6503 = 3F: the trace values 06 / 27 lacked the global reset bits 4:3, OF-M4-18), flags cleared, two retries; then the message id counters restart and the sink policy starts |
| `typec_detach.tsv` | VBUS gone or state machine left the attached state: BMC off, PD block's state machines in reset (6503 = 18, its global resets stay released), message id resets held (65E4 = 00, 6532 = 07), both CC pins detected again; then the arm of `typec_setup.tsv` again |

The driver reads the state machine (TYPEC_CC_FSM_STATE: state 3 = attached sink, bit 7 = CC1, DIS of the reference
build, OF-M4-03), VBUS as channel 0 (TYPEC_ADC_CH0_HI / _LO, its scale: OF-M4-A0; the
converter keeps a result until its flag in TYPEC_ADC_VALID is written 1, a pass takes the result only
when the flag is set and then clears it; a result takes about 60 us, so the VBUS of a pass is normally the one of just
after the pass before; without a new result the last one stays) and
the source's Rp level (TYPEC_CC_LEVEL: 3 A advertised = the sink may start a message, the collision avoidance of
3.0, OF-TC-2). Named values in `regs.tsv`: state ATTACHED_SNK = 3, pin
CC_PIN1 = 1 (both), Rp RP_DEFAULT / RP_MEDIUM / RP_HIGH = 1 / 7 / 15, role SINK = 1 / DUAL = 3 (Silma arms DUAL with try-sink as the factory, only the attached-sink state counts; codes 1 and 2 were only armed with the CC block in reset), retries TWO / THREE.

Driver rules (unless tagged): attach = attached-sink state with VBUS present; detach = the state left or VBUS gone,
outside a hard reset; one transmit at a time, a result handed to lib/pd before the next received message;
a transmit without a result after 25 ms counts as not acknowledged; a sent or received Soft_Reset restarts both
message id counters; three retries at revision 2.0, two at 3.0; after a hard reset (sent or received) the
port waits for VBUS to go and come back with the state machine attached (the attach writes again when the state
machine left the attached state in the gap), 3 s at most: VBUS that never went then counts as back (a source without
power delivery ignores the signalling, and lib/pd counts its hard resets up to giving up), no VBUS = detached; the
receive FIFOs are emptied at attach and when VBUS is back (messages of before belong to no state of now); a hard reset
without a result after 25 ms counts as sent; a receive fault flag (0x652E) starts nothing: the factory resets the block's
two state machines at the time-out flag, but the receiver does not hang there and the reset saves no
hard reset, and no flag came by itself. The factory boot's write of the PD PHY
state register (read-only and reserved bits) and its 01 into the self test error count (cleared whole here) are not
taken.

VBUS counts as present above 3.8 V and, once present, as gone below 3.7 V, each time by two converter results in a row
on the other side (levels and count are the factory firmware's). The level codes are the chip's own
(seq/typec_trim.tsv step 35): 153 and 149 on the bench board, where a laptop's VBUS reads 208-209.
One wrong result, or a voltage that stands between the levels, changes nothing. A limit above 5 V is not checked: Silma
takes no supply current from the port, so there is nothing to switch off.

The arm has no waits: the state machine starts some 10 us after the detection of both pins is switched on, in
the factory firmware 0.17 ms after it. The public driver of an older CC block waits 1 ms before the
first pin, 2 ms before the second and 1 ms after it, against a false event of CC2 with no level. On the board the pin
without the plug showed no level in any of 42 arms and every attach was on the right pin. Such an event exists here too:
at a whole start both change flags (TYPEC_CC_LEVEL_IRQ) go up once with no level on either pin, more than 10 ms after the
detection, so waits of that length would not hide it. Silma keeps those interrupts off and reads no flag: the state
machine decides by itself after its 110 ms of tCCDebounce (plug on CC2). Whoever uses the flags one day
has to read the level with them.

The port is armed again in the pass that sees a detach, with no dead time (the factory firmware arms again within
some 20 ms too). A contact that opens CC while VBUS stays up therefore gives one new attach for each
opening longer than the 10 ms of tPDDebounce, after the 110 ms of tCCDebounce; openings closer together than that give one
in all, a shorter one none. In the emulator every such case ended in a picture, with the opening at the plug-in, in the
middle of the first messages or under a picture. A source that noticed the gap sends its capabilities again (picture 0.8 s
after a gap of 20 ms). A source that did not notice it still holds its contract and sends none: lib/pd's hard reset
after 465 ms starts it over (picture after 2 s). A dead time would not save that hard reset, only add to it. An opening
that falls whole into a settings sector erase is not seen by the firmware; if the source noticed it and gets no Request, it
sends a hard reset itself (picture after 1.7 s). While USB PD talks, and so at a plug-in, no erase starts. (emu2 only,
the contact is made up; laptops `ccdrop`, `ccdropkept` of its lapcheck.)

The set-up runs once per start, and that is enough: the power group of the USB-C block (P6F.27) is written only by
`chip_dp_pwr_up()`, right before the set-up, and nothing switches it off while the firmware runs. Power saving (P9, P10
of `spec/power/power.md`) takes the HDMI receiver's groups, the DP / USB3 PHY group among them, and the M2PLL, only with no source
attached; the CC and PD blocks keep their power and run from the internal oscillator, so the port stays armed. A chip
reset loses the registers and runs the whole boot, set-up included. A later step that cuts P6F.27 has to run
`typec_setup()` again after it. (Read from the code, no run.)

## Interlaced streams

Refused by the receiver policy (`POLICY_REASON_INTERLACE`) in every image without bob, by the interlace bit of the VB-ID;
no register of the fields is written there. With bob (`POLICY_BOB`, `design:interlace`, off in every shipped image)
`ip/dp_rx/dp_stream.c` measures the two fields before it makes the timing, about 0.1 s, and the record says who tells
them apart (`dprx_mode.field`): the field bit of the VB-ID, or the receiver's own count when that bit stands still or
the source leaves too little room behind its V sync. The numbers of the two V sync delays are `lib/dp_clk`
`dp_clk_field()`, the steps `dprx_stream.tsv`, the facts for the display `spec/video/interlace.md` P1 to P5. The EDID of
the USB-C input is a copy of the HDMI input's, so it lists the interlaced formats with the same flag.

Everything here comes from the factory firmware's own routine run on made-up field lengths, and the
tests from a source made up after the same reading. No interlaced DP stream has reached the chip (OF-ILACE-DP): a source
is missing. A Linux source with an Intel display engine of version 12 or later refuses such modes over DP by itself.

## DPCD capabilities (`dpcd_caps.tsv`)

With the HDR blocks in the EDID four cells change: revision 1.4 and the colour format packet in the extended cells
(`dprx_caps_hdr()`, `spec/video/hdr.md` "Over DisplayPort").

`tools/gen_dpcd.py` turns the table into `build/board/<board>/dpcd_caps.c` and `.h`, the stream the
receiver loads through the DPCD access port (runs of consecutive addresses: byte count, address bits 19:16, 15:8,
7:0, the bytes; a count of 0 ends it); only the DP build
links them; host test `tests/host/test_gen_dpcd.py` reads the stream back against the rows.

Own values, compared cell by cell with the factory firmware and the reference build. Their cells come from
the emulators read with the access port rule of OF-DP-15 (the address moves only with the auto-increment bit set;
belief until the bench): both set single bits with a read and a write at one port address, which the emulators
placed one address later. Differences and why:
- 0x001 = 0x14 (HBR2) and 0x002 = 0xC4 (4 lanes, training pattern 3), the limits of the chip on this input;
  pattern 3 is mandatory for an HBR2 receiver and a source then trains with it at every rate. HBR2 on 4, 2
  and 1 lanes, HBR and RBR stand with it on the board. From 2026-12-22 to 2026-12-25 Silma offered HBR
  without pattern 3 (0x0A, 0x84): with HBR2 a laptop's trainings with 4 and 2 lanes had failed, before
  the pump current of the rate and the second adaptation. The factory firmware offers HBR on this
  board, with 2 lanes (0x82) from 647 ms of its boot (belief).
- 0x003 = 0x01 as both (belief: the factory 0x82 read before OF-DP-15 was the 0x002 write above).
- 0x007 = 0x80 as both: OUI and device identification, which DP 1.2 makes mandatory for a sink (user decision
  2026-12-17).
- 0x200 = 0x01: no content protection claimed before M5.
- 0x68028-0x6802B and 0x6921D-0x6921F = 0 since 2026-12-22: the HDCP capability and status cells say "not capable".
  Silma loaded none of them before, so they held what the memory held: 00 on the bench after a flash,
  the same answer. The laptop's last AUX request after a training is a read of 0x68029;
  why, and whether it repeats, is not known. The factory firmware loads them all, with its own
  receiver's capability bit. A DEBUG DP image keeps what 0x68028 and 0x68029 held before the load
  (`dp_hdcp` in `ip/dp_rx/dp_rx.c`). Protected content does not play over DP until M5 adds the receiver.
- 0x400-0x40B: the sink OUI is the chip maker's public 00-E0-4C, as both others have it (Silma has none of its own);
  the rest is Silma's: device id `SILMA` and a 0x00 byte (user decision 2026-12-20), hardware revision 1.0, firmware
  revision = major and minor number of the release version (`RELEASE_VERSION` in `tools/osd_design.py`; the host test
  compares them, so a new version also changes these two rows). The source's own OUI area 0x300-0x30B has no row: the
  source writes it.
- Cells without a row: sources of DP 1.4 and later also read cells this receiver has no function for: stream compression 0x060,
  self refresh 0x070, error correction 0x090 and 0x120, converters 0x092, panel replay 0x0B0, CEC 0x3000, tunneling 0xE0000, repeaters
  0xF0000. They need no row: these ranges read 00 after every kind of start and keep no byte that is written to them
  (tested at the first cell of each range), so they always say no. 0x2002-0x2005 and 0x200C-0x200F must
  get no row either: 0x2002 follows 0x200 (one sink), and a 0 there could tell a source that no sink is present. 0x200C-0x200F show the
  link status 0x202-0x205, so a source of DP 1.3 and later finds the same answer at both places with no work of the firmware; its read of
  0x200E clears the "updated" bit of 0x204 as a read of 0x204 does. 0x2211-0x2218 hold bytes and start as 00.
- 0x00E = 0, the shortest read interval, stays. A longer one does not keep a source from the status of its last link ("Missed
  trainings" below), it only moves the moment: with 4 ms and with 8 ms such trainings were still missed when the extended capabilities
  counted, since a source of revision 1.4 then waits 0.1 ms in the clock recovery whatever the byte says. Every training
  would last 5 or 15 ms longer. A retimer in the source can change the byte on its way: a laptop's log has 04 there now and then.
- 0x00E bit 7 = 0 (no extended capability field); 0x2200-0x220F are a plain copy of 0x000-0x00F (both others claim
  revision 1.4 at 0x2200 without the field bit, so a source does not read it).
- The reference build offers 1.2 / HBR2 from a built-in value: the stored setting that picks the factory pair
  (OF-M4-4A) plays no part in it (second emulator: the settings area cleared or as built, same answer).

## USB-C port description (`pd_cfg.tsv`)

One row per field of `struct pd_cfg` (`lib/pd.h`, the USB PD sink and DP Alt Mode answers): the current the sink
asks for at 5 V, the identity answer's vendor id, product id, release number and adapter object, the hold time from
DP Configure to HPD high, the highest specification revision, the UFP_D pin assignments the receptacle offers. `tools/gen_pd_cfg.py` writes `build/board/<board>/pd_cfg.c` and `.h` (the constant
`board_pd_cfg`, code bank 5 with `lib/pd.c` in the DP build);
only the DP build links them; host test `tests/host/test_gen_pd_cfg.py`. Own values: 500 mA (the
reference build's request), vendor id 0 (none assigned, OF-PD-1), revision 2.0, adapter object 0x09 and 135 ms (the
factory firmware's answers to a 3.0 laptop in the emulator, design note pd-sink), pins C, D and E. The
reference build's mode answer has C and E; D gives two DP lanes for docks and laptops that keep USB 3 on the other two pairs, which
stay without a termination here (the board has no USB 3 path). With D the lane count offered at 0x002 and 0x2202 is 2
(`dprx_lanes_offer`); right on the board with the plug on CC1.

## Link-training matrix (exit E4.1)

RBR, HBR and HBR2 with 1, 2 and 4 lanes, training patterns 1 to 3 (nine trainings in emu2 against the DP source
model; on the board every rate and lane count but RBR and HBR with 1 lane, with patterns 1 and 3). Training pattern 4 and HBR3 are not applicable: the lane logic of this chip names patterns 1-3 only and the
input's top rate is HBR2 (a DP 1.2 class receiver).

The lanes are set up after every training write, 2 to 7 ms with the AUX replies off (the source gets DEFER and asks
again; the reference firmwares take 1.2 ms for pattern 1 at HBR2 and 2.9 ms for pattern 2). emu2 checks the set-up
since 2026-12-20: its lanes lock only with the rate's values, the lanes on, the lock search started and the lane map
of the board's wiring (source option `phy_check`).

The answer is written when the driver's poll takes the source's writes, so the source can be one pattern ahead:
with DPCD 0x00E = 0 it reads the status 100 us (clock recovery) / 400 us (equalisation) after its write. A lane
that reported clock recovery in pattern 1 therefore keeps it while its clock holds, also when the pattern 1 check
already sees pattern 2 / 3 (emu2 m4-17: one training in a 20-switch run read "clock recovery lost" at its first
equalisation read and fell back to HBR).

Difference from the factory firmware, code not changed: at HBR2 it reports a lane that passes the pattern 2 / 3 check as
done only when the source drives swing level 3 or says that its highest level is reached, and asks for one level more
until then. Silma reports the lane done at the drive that passes; HBR2 stands on the board so.

A source that reads faster than the poll comes reads the bytes that stood before its training. After a lost link these
ask for swing level 2, the first request of a lane without a clock, not for level 3 as the drive of the last
training would give: a source asked for the top level twice gives up after its second read. On the emulator that was
1.1 ms after its link setting, while a main loop pass takes up to 3.6 ms as long as the display path plans a picture
(DP selected, an HDMI source there, the DP source woke within 55 ms after the select went to auto; HBR x4
became RBR x4 or fewer lanes). With level 2 it reads five more times. The laptop is slower than
that and was not hit: 27 ms or more from its link setting to pattern 1, 1.5 ms or more to its first status read, 2.4 ms
or more from one read to the next.

**Long passes.** Level 2 was not enough for every wake in those 55 ms: a source that reads every 0.37 ms reads five
times inside one decision step, and gives its rate up after the fifth. So each step of the display service's plan begins
with the AUX replies off (`svc_dp_long()`): the source gets DEFER and asks again, and it reads its status only after
the pass has taken its write. The pass then turns the replies on and waits up to 1 ms for the source's next write, or a
source that asks every 0.4 ms could miss the short time between two steps again and again. No hold with a trained
link or with nothing at the USB-C port. A source that keeps the display in power down is held too: its wake write,
link setting, pattern and five status reads fit into one step (without that hold 54 of 58). With a source at the port
that has no link, a plan takes up to 1 ms more per step.
Fast source, one wake per ms of the 55 ms: 48 of 59 trained at the first try before, 59 with it. It costs
no interrupt: the write interrupt of the AUX block would do no more (`docs/event_path.md` section 16).

**Answer time.** A laptop that asks Discover Identity every 7.4 ms from its contract on got each answer within 8.9 ms
of the end of its question (BL-696: about 1000 questions through the attach, the training, the first
picture, an HDMI source that comes, goes and changes its mode, and a walk through the menu; median 1.5 ms; the release image 10.3 ms at most over 395 questions). Before, one
answer at the start of every DP picture took 30.3 ms: `svc/svc_dp.c` ran the whole receiver policy in one main loop pass
of 31 ms, only for the debug port, and the display path then made the same decision in steps. That call is gone
(`svc/svc_vga.c` had the same one). The longest passes left with the USB-C port up are 11.8 ms and 10.7 ms, both waits
of the receiver's own set-up during the training.

**Missed trainings.** With a trained link no pass holds the replies, and a pass that plans the picture of an HDMI input lasts up to some
12 ms. A source that trains again by itself, without a power down before, can go through its whole training within that pass: 1.7 ms with
0x00E = 0. It reads the status bytes of its last link, which say "done". The next pass then finds a link setting without a pattern, on
lanes nobody set up, and the status goes to 0. The source does not look again and shows no picture (second training 283 to
401 ms after the first). So when nothing more comes for 20 ms (`DP_MISSED_MS`) the source gets one HPD interrupt, as after a
lost link: it reads its status and trains. A training that a pass saw run, also a failed one, is told nothing
(host test `tests/host/test_dp_path.c`; not seen on the board).

## Input select (DP builds, `svc/svc_input.c`)

One input is shown at a time; the other one's events are held and its last accepted description kept. An image with the analog input as well has
some more rules, `../vga/README.md` "Which input is shown"; the bar below holds for an analog picture as for an HDMI one.

- Select: `auto` (default), `HDMI`, `DP`. A request is taken at the next main loop pass. It comes from
  the debug command C5 40 s (`spec/debug_cmds.tsv` INPUT_SEL, s = 00 auto / 01 HDMI / 02 DP; DP builds only, the
  other builds refuse it): the INT1 handler checks s and hands it over in `k_in_req` (s + 1, written only while 0,
  so an earlier select that has not been taken refuses the next one); the input service's pass takes and clears
  it. The menu's Input row asks the same way, and a host on HDMI by DDC/CI (VCP 60, `spec/ddcci/README.md` "Input").
- The source is told HPD high again only once the low has reached it (the level of the last DP Status answer or
  Attention, `pd_sink_hpd_told()`), unless DP Alt Mode is not configured: the levels are level-based Attentions,
  and a high set before the low went out would replace it unseen (no new training). A path decision while a
  pulse runs needs no second pulse: the source trains at the high of the running one.
- `auto`: the input that reached an accepted description last is shown; a DP source that trains takes the shared
  receive path (`P0B.00.hdmi` = DP) and so the feed over a shown HDMI input. A DP input lost or refused is barred
  from the receive path while an HDMI input is shown (the held HDMI description is shown again at once), so its
  source cannot train again and take the path back, and a refused training does not keep it (no ping-pong). The
  bar ends with an accepted DP description, a new USB-C plug-in, another select, or when the source has written nothing
  of a training for 5 s (`DP_QUIET_MS`): the bar is there for a source that trains again and again (a laptop
  did it every 230 ms; one with a refused picture every 2.1 to 2.2 s, which a
  time of 2 s took for a new one each time, so it took the path from the shown HDMI input again and again). A source
  that slept or changed its mode comes back as a new one at once: it keeps the display in power down (DPCD 0x600) for
  50 ms or more (`DP_SLEEP_MS`; 188 to 236 ms at a mode set, 8 to 9 ms at a retry). When
  the HDMI input leaves after that, the source is asked to train, as when the bar itself ends so. Before, one lost link
  kept a laptop out until its plug was pulled. With nothing shown the bar
  holds as long as the HDMI receiver works on a source (from the start of its measure, so locked and verified, to
  its loss restart or an input outside the mode list): a refused or lost DP training that holds the path gives it
  back when an HDMI source comes, so the HDMI measure runs on the HDMI path (also while a shown HDMI input measures
  again after a timing change). With no HDMI source the barred DP input may take the path (and is told to train
  again). A stable clock alone takes no path: the HDMI receiver sees, locks and verifies a source while the path is
  DP, but without a source its clock detector counts a clock of about 46 MHz on the DP path, again and again: the lane
  check fails on it, or beside a DP picture passes and no data follows. Before, each such clock took
  the path from the laptop's training and the DP picture did not come back when the HDMI signal ended.
  After three such tries in a row on the DP path (`FREE_TRIES`; a source may switch its clock on before its
  data) the receiver leaves that clock alone: no stable watch, only a look at the count every 100 ms (
  `RX_FREE_POLL_MS`). A count outside the window of the failed one, or the path back on HDMI, is a new wait; the same
  clock gets one more try every 2.5 s while the clock lane counter sees it, so a real source near 46 MHz, or one that
  sends its data late, is found then. A verified source, or a loss on the HDMI path, starts the count of tries again.
  Before, the receiver went round about 7 times a second beside a DP picture and about 35 times a second on the DP
  path without a link, there up to the storm guard. Beside a DP picture it is one try every 2.5 s now, and HDMI came
  back at once with its signal; without a link it was not seen on the board yet.
  For the same reason the first count of a source that comes back while the path is DP can be one of the change
  between the two clocks, up to 1 % off: the measure takes the count again with every result, or the
  display clock is planned from it and HDMI stays black when it is shown.
- A source that trains for 3 s (`DP_TRY_MS`: training writes without a pause of `DP_QUIET_MS`) and brings no
  accepted description counts as a lost DP input at its next try: every try takes the receive path, so an HDMI
  source was neither measured nor shown for as long as the links were lost. One lost first training is not told.
- An accepted link setting (DPCD 0x100 / 0x101) takes the receive path. Without a trained link the path goes back to
  HDMI when the source ends its training or 500 ms after its last training write (link setting, pattern, drive level;
 `DP_PATH_MS`): a source that writes the setting alone, or goes away in the middle of a training, changes no
  status that would end it, and the HDMI measure would wait for good. A training source writes every few ms (0x00E =
  0: it reads the status 100 / 400 us after a write), and a later write of the same training takes the path again
  (host test `tests/host/test_dp_path.c`; found by reading, not seen on the board).
- A trained link without a stream for 5 s (`DP_STREAM_MS`) counts as a lost DP input: in `auto` it is barred as
  above. While an HDMI input is shown, or as soon as the HDMI receiver works on a source, the path goes to HDMI and
  the link drops; without an HDMI source the link and the path stay, so a source that starts its stream later is
  shown without a new training. Before, such a link kept the path and an HDMI source was never measured. A source
  barred by it comes back with select `DP`, a new plug-in or the end of the HDMI input (it is told to train again when
  the path is given back), so one that needs longer than the 5 s loses its picture to a present HDMI source. With
  select `DP` such a link keeps the path; when an HDMI source waits for it, the select goes back to `auto` as below
  (D4), though that source has no accepted timing yet. Emulator and host tests only: the bench has no USB-C source.
- A shown stream survives a lane with bit errors: "no video" in the VB-ID ends it only when every pass reads it for
  50 ms, a description counts when three reads 20 ms apart agree (five to change a shown one), and one with the sizes,
  format and M of the held one changes nothing (`spec/chip/rl6492/seq/dprx_mac_msa.tsv` steps 2, 29, 32). Before, single wrong reads dropped a
  laptop's stream 5 to 9 times a second, each one started the display anew and the screen stayed black.
  The factory firmware is not that tolerant, so it needs lanes without
  errors: the errors are Silma's own to find.
- Lane errors: a DEBUG DP image keeps a record for that search in RAM: in `strm_dbg` (`ip/dp_rx/dp_stream.c`) the passes with a
  trained link and those that read "no video", the symbol errors of logical lane 0 between two attribute reads
  (20 ms) and the lane alignment byte (bit 1 = it fell), and in `dp_dbg` (`ip/dp_rx/dp_rx.c`) for the last four link settings the source tried how many
  answers each training pattern got and which lanes were good in the last one. Nothing in the receiver reads it.
- After pattern 2 / 3 the lanes keep the pump current of the link rate, and about 30 ms after the training they adapt
  once more on the stream (`dp_lane_again()`, `spec/chip/rl6492/seq/dprx_lanes.tsv` steps 290 and 307-313), as the factory firmware
  does; until then the link is not judged. Without the two a link at HBR was lost 60 ms after every training.
  Not taken over: the lane count field 0 between pattern 2 / 3 and the end (no effect seen alone).
- A stream whose sizes, M or N read 0 has no description yet (`spec/chip/rl6492/seq/dprx_mac_msa.tsv` step 31a): it counts as a
  link without a stream, not as a refusal. A refused description and the loss of a shown one reach the input service
  only when they have stood for 1 s (`DP_HOLD_MS`, the time the factory firmware gives a stream,
  ) without an accepted description; a cable pulled out ends the wait at once. A shown DP picture
  parks black at the start of the wait and is planned again when the description comes back. Before, the first
  description of a laptop (read as 0) barred the DP input for good in `auto` with an HDMI source.
- A description the DP receiver refuses itself (a line above 4095 pixels, a link too slow, a blanking too short) is shown like
  an input the mode policy refuses, over HDMI or DP: the refused card with its reason (`design:refusal-card`), the link and the
  receive path stay, the panel stays on. That is with select `DP`, and in `auto` while the HDMI receiver works on no source. In
  `auto` such an input is barred at once: an HDMI source that comes gets the path when it is verified and is shown in place of the
  card. With an HDMI source there already the refusal counts as a loss, as above. The card shows the source's own size and rate
  when its description is one consistent frame, else dashes. A link that is too slow has no range on the card (`Timing` and a
  dash): the card has no label for a pixel clock. Before, every such refusal was told as a loss after 1 s, so nothing named the
  reason, and with select `DP` as well no card came. A colour format the receiver does not take is still a loss, as over HDMI.
- A trained link is looked at every 10 ms (`LOOK_MS`): the lane alignment flag is cleared and must come back at the next
  control symbol, and no lane in use may meet an invalid symbol in 10 us (`dp_lane_alive()`, `spec/chip/rl6492/seq/dprx_lanes.tsv` steps
  314-319). Both are needed: two or four lanes without a signal never align, a single one always does. The
  link ends after 10 bad looks in a row (`LOST_LOOKS`, 100 ms), so a burst of errors or a short gap does not end it. On the board a
  cut of the lanes was seen after 94-119 ms and the laptop's link was back in 0.55-0.68 s. Before, the
  sticky flag was read and never cleared: a source that stopped its lanes with the cable in and said nothing kept a link that looked
  trained, the screen dark, until the plug was pulled. A detach of the USB-C port ends the link at once and gives the
  path to HDMI (a link stood for 72 s with the cable out). A link that ends otherwise keeps the receive path for the
  500 ms of `DP_PATH_MS` (it may come back by itself) and the source is told by an HPD interrupt to read its link status,
  so it trains again (not when it wrote power down to DPCD 0x600: a display put to sleep loses its lanes too); before,
  the path went to HDMI at once, which cut off a source that still sent its stream and did not know.
- The video FIFO of a shown picture is looked at every 50 ms (`strm_run()`, `spec/chip/rl6492/seq/dprx_stream.tsv` step 120): overflow or
  underflow in three looks in a row (`FAULTS_MAX`) begins the set-up anew, the picture is dark meanwhile and the link stays.
  Before, the flags counted in the set-up only, and a stream clock that was away for 1 ms left a wrong picture for good, also
  over a new mode set of the same mode. The factory firmware does the same with its own numbers.
- The interrupt does not reach every source: the generic USB-C driver of Linux 6.12 passes on the HPD level alone. When no training is
  seen for 1.2 s after it (`DP_DEAF_MS`, counted again from every training write), the source is told HPD low for 100 ms and high
  again, once per lost link, so it trains as after a new plug. Not when it wrote power down since or when the cable went. In `auto` an
  HDMI picture has taken its place by then: the bar on the DP input is lifted as for a new plug, once per plug-in or select, so a link
  that is lost soon after each training does not take turns with the HDMI picture (5 s after the last training write the bar is off by
  itself, `DP_QUIET_MS`). A source that trains at the interrupt, also one whose training fails, gets no HPD low (host tests
  `test_dp_path.c`, `test_svc_input.c`). On the board a laptop trains 0.2 s after the interrupt; with the interrupt kept
  back its link is up 2.2 s after the HPD low and its picture back 3.8 s after the loss.
- A source that writes power down to DPCD 0x600 ends its link in that pass and the lane status bytes (0x202-0x204) are
  cleared. A source that trains again reads them 100 us after its pattern write; when no pass came between, it read
  the "done" of the link before, ended its training on it and stood without a picture until its next mode set.
  A laptop powers down 8 ms or more before each training. The HPD low of a changed EDID
  ends the link the same way (`svc_dp_replug()`, `dprx_link_end()`): the passes after it are long (new EDID, the picture
  parked), and a source that trained in one of them read the old "done" and stood without a picture. A
  source that trains again by itself, without a power down, can still read the old bytes.
- `HDMI`: the receive path stays HDMI (`in_dp_path_hold(1)`); a DP link setting is answered without the path
  (OF-DP-12). `DP`: HDMI events are held, a DP loss shows nothing (LOST, searching LED).
- Power saving follows the shown input (`spec/power/power.md` "Two inputs" D1-D4): an HDMI input that may not be
  shown is no signal, so `DP` with a locked HDMI source and no DP picture saves the panel the no-signal time
  after the select or the DP loss; a select that shows the held HDMI timing wakes it.
- A select never keeps the panel dark while the other input has a picture (D4, `svc_input_nopic`,
  ): when the no-signal time is over with nothing shown and the barred input holds an accepted
  timing, the select goes back to `auto` as if C5 40 00 had asked for it, also later while the panel saves. The
  menu's Input row follows. A selected DP input with a configured USB-C partner has 10 s from the select or its
  loss (`DP_WAIT_MS`): a source that wakes or changes its mode trains longer than the no-signal time, and
  `auto` with an HDMI picture would take the receive path from it. A source that trains when the 10 s are over gets up
  to 3 s more (`DP_WAIT_MORE_MS`): before, the select went to `auto` between the training and the first picture
  and cut the new link. The laptop found its link dead 2 s later, trained twice without the path, and then used a lower
  link rate for every later mode.
- The HDMI receiver's measure and glitch look read the receive path, so while the path is DP they would see the DP
  stream (the emulator models it so since m4-12; belief, OF-DP-12): an HDMI input held under a shown DP input
  published a mixed timing (the DP stream's active size with the HDMI clock), shown and planned at the next
  return to HDMI until a later look measured again. While the path is DP the HDMI receiver therefore holds its
  look: in `RXS_LOCKED` / `RXS_GLITCH` it keeps only the clock window check (a clock that leaves its window is the
  loss path, as before), no measure pop, glitch trigger, escalation or link-quality step, and its held timing
  stays; a shown and armed HDMI picture parks once (`RXS_GLITCH`, `EV_IN_GLITCH`: the capture sees the DP stream)
  when the DP link is trained (`IN_ST_LOCKED` or later: its stream comes next) or when the path has stayed DP
  longer than 42 ms (one 24 Hz frame, the slowest input of the mode list, so at least one frame of any HDMI input;
  at the first look after it). A shorter DP time while the DP training runs parks nothing (grace): an
  `auto` DP source whose training fails flips the path for its fallback chain (3-5 times in 25-40 ms in the
  emulator, m4-14) and the picture stays shown, as it did before the look was held. The grace counts from the
  first look that sees the path DP and ends with a look that sees it HDMI (so the real DP time before a park can be
  up to one look period longer, and a DP time between two looks is seen only as the path back); an HDMI loss, a new
  timing or a picture shown again (`EV_IN_LOST` / `EV_IN_TIMING` / `EV_IN_SHOW`) restarts it, so a picture never
  parks by a DP time counted for an earlier one (its next look on the DP path counts afresh). A fixed time, not
  the held timing's own frame: its 32-bit arithmetic does not fit the DEBUG DP image's internal RAM (m4-15). A
  measure (`RXS_MEASURE`) waits at its start through both.
  When the path is HDMI again (also after a switch to DP and back between two looks) it looks again: a measure
  starts over; `RXS_LOCKED` / `RXS_GLITCH` restart the on-line watch on the held timing. If the HDMI input stayed
  shown without a new plan meanwhile (the DP training failed before a description) a parked picture stays in
  `RXS_GLITCH` with its escalation time from then and returns by N_ok pops (`EV_IN_RESUME`), and a picture that
  stayed shown through a grace goes to `RXS_LOCKED` and is armed again at once by an `EV_DISP_ARMED` of the input
  service (the link-quality monitor starts again; scaler faults and the display watchdog raised meanwhile count as
  triggers at the next look, so a capture disturbed by the short DP time parks then; the on-line range flags and
  the packet record are taken again as at any watch restart); else the display feed moved (a new plan, or the HDMI
  input held) and it goes to `RXS_LOCKED` with the glitch class not armed (the display path's next plan arms it).
  The timing is published again only when the new look sees another one (three agreeing pops: the usual measure
  again). The path state comes from the DP receiver (`in_dp_path_look()`: DP now, HDMI, or HDMI again after DP
  since the last look) through the input service, which adds whether the feed moved (`svc_input_hdmi_path()`); the
  grace is the input service's too (`svc_input_hdmi_park()`, asked before a park: the HDMI receiver's own code
  stays as small as before, its common code area is full in DEBUG DP). Limits: the verify state and the
  PHY lock read the HDMI MAC / PHY and do not wait (both pass while the path is DP); whether the capture keeps the HDMI picture through a
  DP time up to 42 ms (two frames at 60 Hz) is OF-DP-12 too (bench); a level-2 re-set whose measure waits past its
  bound is the stale-input loss. Builds without the DP receiver: the path is always HDMI (constant, nothing changes
  in the HDMI images).
- When the path becomes the DP input's while its link is not up, the receiver tells the source HPD low for 100 ms
  and high again (each level in its own Attention over USB-C, a low over 2 ms is an
  unplug), so the source trains again: a link that failed or was lost without the path does not return by itself.

## Debug peek (DEBUG DP builds, `debug_peek_allow_dp.tsv`)

The debug slave's peek and burst (`spec/debug_slave.md` 3A / BB) read the register rows of the USB-C and DP receiver
pages in the DEBUG DP image only (`make DEBUG=1`; `tools/gen_debug_tables.py --dp`): page 66 (CC block: clocks,
deglitch, comparator references and termination trims, BMC levels, CC levels, attach state machine), page 7F (VBUS
ADC, its LDO and comparator), page B7 B760-B7B1 (AUX analog and digital set-up, timeouts, clock divider), page 1C
(D0 PHY digital: combo mode, offset calibration, frequency lock, bands found) and page B5 (the stream to the scaler:
FIFO flags, outputs, V delay, stream clock tracking with its lock flag). Use: are the board's trims loaded, what
the port and the lanes see at a cable sitting (stock-train item d). Release, release DP, DEBUG and LAB images have none
of these rows (their peek tables are unchanged).

| rule |
|---|
| The rows carry the gate `TC` (0x08). The bit `k_tc_up` is set by the DP service when it enters its run phase (USB-C group powered and out of reset, AUX set up, the receive PHY group the HDMI receiver powers is up: `chip_dp_rx_ready()`), with INT1 masked, and cleared while the HDMI receiver sleeps with its groups off (`spec/power/power.md` P9, `svc_dp_rx_off()`, before the groups go off); the receiver's init at the next look sets it again (`svc_dp_rx_up()`). Nothing powers the USB-C group down. crt0 clears it. While it is 0 a read of these pages is refused like an address outside the list |
| Only addresses that are register rows of `spec/chip/rl6492/regs.tsv`; never the AUX data ports B7C4 (DPCD access port data: a read moves the port address), B7D6 (AUX request FIFO read port: a read pops the FIFO the receiver answers from), B7D9, and nothing of page 65 (PD block, its receive FIFOs). Flags of these pages clear by a write of 1, so a read moves nothing |
| Gate dbgallow PK-TC: TC only in DEBUG DP builds, only on pages 66, 7F, B7, 1C, 0B, B5, only on peek entries; every peek-allowed address of these pages behind TC and a register row |

## Licence of the link-training code

The user decided (2026-12-15, `docs/DECISIONS.md`): no code of any other receiver driver is ported. The
link-training state machine is Silma's own, written from the DP standard and the chip facts of this spec; drivers of
the same receiver family are read for structure and facts only, and the project stays GPL-2.0-or-later.
The training sequence above is the spec of that state machine.

## Open facts

The M4 rows of `spec/open_facts.md` (OF-M4-*, OF-DP-*, OF-T*). Blocking the first firmware stage: OF-DP-1 (measure
source code of D0), OF-DP-3 (interrupt route). Closed on the bench: OF-M4-09 (lane map and swap, pin assignment C),
OF-M4-01 (CC wiring).
