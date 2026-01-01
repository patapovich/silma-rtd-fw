# DDC/CI and MCCS on the HDMI DDC and the USB-C input (milestones M3, exit E3.3, and M4)

The monitor answers the host's DDC/CI requests at 7-bit address 0x37 (VESA DDC/CI 1.1) with the MCCS 2.2 commands of
`vcp.tsv`. Pure message logic: `lib/mccs` (host-tested with ddcutil-style transcripts); the slave block: slave 0, the
debug slave's block, shared by address (`ip/dbgslave`, "Which slave" below); the service: `svc/svc_ddcci` (main
context).

## Which slave (choice (a); replaces the AUTO decision 2026-12-14 "DDC/CI on slave 1")

| item | fact / choice |
|---|---|
| two slaves | the MCU has two IIC slave blocks with the same register layout: slave 0 FF22-FF2B (+ FF35) and slave 1 FE86-FE93; each has its own channel select, 7-bit address, sub-address latch, data buffer, status and interrupt enables |
| slave 1 stays off | slave 1 on channel DDC1 (FE86 = 2), still at its park address, silences 0x35 at once (the poke's own read-back fails, 0x35 silent 7 s later; EDID 0x50 and ISP 0x4A keep answering); with slave 1 parked 0x35 answers. So slave 1 stays as phase 05 parks it (FE87 = 0x3D, FE86 = 7, FE8C = 0) and no firmware path writes it again |
| choice | one block, two addresses, one at a time: slave 0 serves the debug protocol at 0x35 (FF23 = 0x6A, mode DBG: INT1, `spec/debug_slave.md`) or DDC/CI at 0x37 (FF23 = 0x6E, mode CI: polled from main); the address not in force gets no acknowledge |
| factory rule | the factory firmware starts at 0x6A and sets FF23 from its stored OSD "DDC/CI" setting only: on = 0x6E, off = 0x6A, at main-loop start after the settings load, at each entry into the display-active step and from the OSD item (0x6E at 224 ms, kept for the rest of the 12 s trace); no run-time switch, no traffic or timer rule, no check for a transfer in progress; its INT1 picks the DDC/CI or the debug handler by that setting. Its switch order: slave interrupts off (FF28), FF23, flags and buffer cleared, interrupts on, the channel (FF22) last |
| Silma's share rule | the factory has no rule that keeps both addresses alive, so Silma takes the rule the USER proposed for that case, for the time a 0x35 host is in sight (the next row has the rest): **DBG is the default**; every `DDCCI_PROBE_MS` = 200 ms the service opens a CI window of `DDCCI_WINDOW_MS` = 50 ms (DBG 150 ms, then the window, while no host talks at 0x37; a window waits while 0x35 is busy, below; the DBG time counts from the last 0x35 transfer, so a 0x35 host that talks at least every 150 ms keeps the slave, as a DDC/CI host keeps CI, and only its first try can meet a window: m3-red 2026-12-17, the rest image's E0.2 read commands 21 ms apart met a window after the second one); a host write or read seen in CI keeps CI, and CI ends (back to DBG) `DDCCI_QUIET_MS` = 500 ms after the last host write or read seen at 0x37 (a write whose STOP never comes does not move that time: such a host cannot keep 0x35 silent; a write still open at the quiet time gets `DDCCI_GRACE_MS` = 20 ms more for its STOP). A DDC/CI host whose write meets a NACK and retries over more than one probe period meets a window; its read follows within the quiet time (DDC/CI 1.1: 40 ms after the request) |
| No 0x35 host | the share rule above needs a host that tries again over more than one period, or reads the EDID first; desktop hosts do neither (table "Desktop hosts"). So its times hold only while a 0x35 host is in sight: from a 0x35 transfer on, for `DDCCI_BENCH_TURNS` = 50 windows (about 10 s). Without one 0x37 has the slave, with no gap, until a 0x35 host **knocks**: its tries get no acknowledge, but they move SCL, and the chip sets FFE5 bit 2 for any clock on DDC1, whatever the address. The service polls that flag every 5 ms tick and clears it by writing 1 (no interrupt; not while the EDID is NACKed, as in the row "EDID read"). SCL that moved over `DDCCI_KNOCK_TICKS` = 8 ticks, never still for more than `DDCCI_KNOCK_GAP` = 4 of them, with no transfer at 0x37 and no EDID read, is a knock: 0x35 gets a look of `DDCCI_LOOK_MS` = 30 ms, not inside the quiet time of a DDC/CI host. A transfer to another address on these wires (HDCP, SCDC) is over after one or two ticks and is no knock. A look that no 0x35 host used is followed by at least `DDCCI_ALONE_MS` = 800 ms at 0x37, so traffic that looks like a knock costs a DDC/CI host at most the 30 ms in 830 it cost before this rule. A 0x35 transfer in the look keeps DBG and brings the share rule back. INT1 traffic in the first two ticks of a look keeps DBG but does not count as a 0x35 host: it can be the end of a DDC/CI write that the switch cut. The first traffic of a CI turn starts its quiet time, also late in the turn (bl-358 2026-12-24: without that a request past 500 ms of the turn was cut). A release image starts in this state, 30 ms after the first tick; a DEBUG image starts the share with the read arm, a 0x35 transfer. A 0x35 client must try a NACKed transfer again for 1 s in steps of 10 ms or less (the bench client does): one that tries less often than every 20 ms is not heard. After silence it waits about 50 ms, right after a DDC/CI request the quiet time, at most 0.85 s beside other traffic that never stops |
| EDID read | a host that reads the EDID gets CI at the next 5 ms tick with no 0x35 traffic, and for the quiet time (500 ms), as after a DDC/CI transfer; in CI an EDID read restarts the quiet time. The chip sets FFE5 bit 0 when a host reads 0x50 on DDC1; the service polls it and clears it by writing 1 (no interrupt). While the EDID is NACKed (its copy failed twice, phase 04) the flag is left alone, so that the clearing write does not end the NACK. A host that reads the EDID more often than every 500 ms keeps CI, as a host that polls 0x37 does; 0x35 then waits until it stops. Why: the probe window alone meets a host that retries over more than one period, and ddcutil does not: after a NACK it makes all its tries (a one-byte probe, then 10 requests) within 3-5 ms with no wait between them, 14 ms or more after it read the EDID. In DEBUG builds before the read arm the flag is not looked at, so the first tick after the arm can open one CI turn for an older read |
| between transfers | a switch runs in main context only and never inside a transfer: DBG -> CI only when the 0x35 handler has no command open (its command byte taken, the STOP not yet: the handler's own flag) and its entry count did not change over the last 5 ms tick and no debug command it queued for main waits (DEBUG `C5`: k_dbg_req), checked again with the slave interrupts off together with a command byte or STOP flag that came after them (its entry then runs when they are back); a 0x35 reply read that is on the bus at the switch is not seen (no flag before its STOP): it loses its STOP flag or meets a NACK, and the bench retries it; CI -> DBG only at the quiet time (no STOP of a host write or read for 500 ms, so the stale-STOP rule below has nothing open). A host that still meets the wrong address gets a NACK (errno 5 on the bench Pi) and retries: the bench client retries a 0x35 transfer after errno 5 for longer than one window; the bench learns that an image shares the slave from the image's own symbols (the CI switch verb linked), not from an older image it copies its other facts from. A client with 2 tries 10 ms apart is not enough: d800-eio 2026-12-18, release images registered without the share fact met a window on a burst read (D800+12 NACKed twice, errno 5) in every rest image run; with the retry every read passed (m3-4d 2026-12-17: 5-6 NACKed tries before a read) |
| switch writes | to CI (only while FF23 holds 0x6A: a C5 05 pause parks it): FF28 = 0 (no INT1 entry for the slave from here), the handler's open-command check (open: FF28 back to STOP_I + SUB_I, DBG stays, try at the next tick), flags cleared (FF27 w0c, FF29), FF23 = 0x6E last; the buffer is not reset (a 0x35 reply the host has not read yet survives a window with no DDC/CI traffic; the auto reset that phase 05 sets in FF2A empties it at the first DDC/CI host write). To DBG: flags cleared, the buffer reset only when a DDC/CI host wrote or read in this CI turn, FF28 = STOP_I + SUB_I, FF23 = 0x6A last. A 0x35 read that meets the window gets a NACK; the bench client retries the read, and the whole command when the read was NACKed after a DDC/CI turn with traffic (its reply is gone then) (rule R4 of `spec/debug_slave_park.md`: the address after its server is live). FF22 stays DDC1 in both modes (the factory rewrites it); the images with two DDC/CI hosts switch it in CI (row "Channel") |
| Channel | the images with the DP receiver (`vcp.tsv` image = dp) serve two hosts at 0x37: the one on the HDMI DDC (DDC1, FF22 = 2) and a source on the USB-C input, whose I2C messages the AUX block passes to DDC0 (FF22 = 1) by itself while FF20 bit 4 is 1, its reset value. In CI the chip's own channel switch is on (FF2A bit 4, with FF2B bit 7, the buffer reset at a switch): it moves FF22 from DDC1 to DDC0 when the source writes. It never came back by itself, so the firmware brings it back, and it holds the channel while a request is served: at the poll that sees a host's first byte the switch goes off (a source that writes in the 5 ms before it takes the channel, and the HDMI host tries again); when the host has read the answer, or `CH_WRITE_POLLS` = 12 polls (60 ms) after a request that has none (a Set, a data message of the updater), or after `CH_ANSWER_POLLS` = 40 polls (200 ms and more) with an answer that nobody read, FF22 = DDC1 and the switch is on again. The 60 ms are longer than the 50 ms DDC/CI 1.1 puts between two messages: a channel given back at the next poll moved while the source's next message was on the wire (3.6 ms over AUX), and that message was lost with every part of it acknowledged (`../update/protocol.md` UP.T.DP). The images with a second HDMI connector give it back at the next poll, since the time of that connector is limited. A read that ended before the answer went in (the null message while the updater reckons a sector CRC) does not count as that read. FF22 found on DDC0 with no request (an address with no byte behind it) ends after the same 40 polls. A host that writes while the other one is served gets its acknowledge, but no answer (its read brings old buffer bytes, never the other host's answer) and tries again. To DBG: the switch off, FF2B = 0, FF22 = DDC1 before anything else, so 0x35 is served on the HDMI DDC only: a source that addresses it over AUX may get an acknowledge (as 0x37 with FF22 = DDC1 gave it), but its bytes raise no flag. The share's times (rows "Silma's share rule", "No 0x35 host") count a request of either host; the EDID and SCL flags they use are those of DDC1 only |
| service context | CI is polled from main (svc_ddcci, every 5 ms and in the pass that finds a finished transfer, "Fast messages" below; code bank 6 with all of M3) with the bench-proven buffer protocol of the debug slave; FF28 = 0 in CI, so INT1 never enters for a DDC/CI byte and the 0x35 handler is unchanged. The DDC/CI host waits at least 40 ms before it reads a reply (DDC/CI 1.1), so a 5 ms poll answers in time with margin. A main loop stuck in CI leaves 0x37 unserved and 0x35 silent until the watchdog reset; every boot starts in DBG |
| when on | release: the share rule runs from the first 5 ms tick after boot. DEBUG builds: DBG only until the bench takes the read arm (hook byte DB65, rule SL.ARM of `spec/settings/README.md`); its last step starts the share rule, so a bench run proves 0x35 alive first and then the switch |
| C5 05 pause | while a DEBUG `C5 05` slave pause runs (`spec/debug_slave_park.md`) the share does not switch; the pause ends in DBG (its connect writes 0x6A) |
| SCL | Silma never holds SCL for DDC/CI: the hold of the 0x35 handler (FF2E) belongs to DBG only, and in CI no firmware path sets it. The reply of a dropped request is the null message 6E 80 BE loaded by the service (the factory's software null message); the hardware null message (FF2B) stays off |
| never-write | R1.IIC.ADDR (FF23) gains 0x6E in the CI switch verb only (never 0x94 or 0xA0); R1.IIC1.* go back to the park values only (FE86 = 7, FE87 = 0x3D, FE8C = 0, written by phase 05 only; FE88-FE93 never), in `never_write.tsv` and `tools/gen_never_write.py` |

## Messages (public standard, DDC/CI 1.1 / MCCS 2.2)

| item | fact |
|---|---|
| host write | address byte 0x6E, then source 0x51, length 0x80 \| n, n payload bytes, checksum = XOR of 0x6E, 0x51, the length byte and the payload. The slave latches 0x51 as the sub-address; the rest comes through the data buffer |
| reply | the host reads at 0x6F: 0x6E, 0x80 \| n, n payload bytes, checksum = XOR of 0x50, 0x6E, the length byte and the payload |
| null message | 6E 80 BE: no data / not ready |
| Get VCP (01 vc) | reply 02 rc vc tp mh ml ch cl: rc 00 = no error, 01 = unsupported VCP code; tp 00 = set parameter, 01 = momentary; max and current value big-endian |
| Set VCP (03 vc vh vl) | no reply; a value above the maximum is clamped to it (MCCS: the display limits), but a volume (62) above it is ignored |
| Save Current Settings (0C) | accepted, no value is saved (rule BLD.DDC: automated changes never wear the flash; the OSD saves); an uploaded calibration table is committed ("Calibration table" below) |
| Table Write (E7 vc oh ol ..), Table Read (E2 vc oh ol) | VCP 73 and 74 only ("Calibration table" below); reply E4 oh ol + data |
| Capabilities (F3 oh ol) | reply E3 oh ol + up to 32 bytes of the capabilities string from offset (oh ol); a reply with no string bytes ends the string; no NUL byte is sent (DDC/CI marks the end by the empty fragment) |
| Timing report (07) | reply without the source/length convention of the others: 6E 06 4E ss hh hl vh vl cs, ss = status (bit 7 sync out of range, bit 6 unstable count, bit 1 / 0 = the H / V sync of the source is positive: `svc_in` src_polarity, as the OSD row Polarity, not the measured timing's, which over HDMI are those of the DE-made syncs; the source turned its signs six times, each pair among them, and the report had the sent ones each time, before the change H+ V+ each time), H frequency in 10 Hz units, V frequency in 0.01 Hz units; cs = XOR of 0x50 and the bytes before it |
| Timing report, no picture | (the standard has no bit for "no signal"): bit 6 = no measured timing (source off, a loss, a new measure; `svc_in.known` false): both rates 0, no signs. Bit 7 = an input is there and refused: by the mode policy, or a DP description whose timing is known, with its measured rates and signs (bit 6 clear); by the HDMI receiver before the measure (RXS_OOR: rate or format), or a DP description without a timing, with bit 6 too, so C0 and both rates 0. The rates of a source that is gone are never sent. HDMI, 6 s after each change: source off 40 and rates 0, an AVI that says YCbCr 4:2:0 C0 and rates 0, the timing again when the source is back; before the change the last timing as a valid one with the source off |
| bad checksum / length | the request is dropped (no reply; the host's read sees the null message) |
| unknown opcode | a well-formed request with another opcode is dropped the same way (`mccs_parse` returns E_OPCODE, the service counts it with the other drops) |
| deadline | the reply is loaded within 50 ms of the request's STOP (E3.3); one main-loop pass after the STOP, and 2 ms more for a request with an answer (row "stale STOP") |
| Fast messages | DDC/CI 1.1 asks a host for 50 ms between messages; many send faster, a slider above all. The slave acknowledges every write, has one buffer, and a new write empties it (FF2A bit 7): a message that nobody has taken by then is gone, and its host does not know. So the kernel looks in every pass of the main loop for a finished transfer at 0x37 (FF27 bit 4 with FF23 = 0x6E) and the service takes it in that pass (`svc_ddcci_pass`, `EV_HOST`), not at its next 5 ms poll; the polls go on beside it, and everything that counts them counts the 5 ms ones only; a turn of the share ends at one of those too. The bytes are taken as soon as they are there; whether they are a whole message says its own length byte, so the start of the next write is never taken for the end of this one. An answer is not loaded while a new write is in the buffer. What can still be lost: a message followed by another one within a main loop pass that takes longer than the time between them (a pass is 5 ms at most by rule); the last message of all stays. Before this a Set was lost when any message followed it within some 6 ms, and a Get right behind a slider's last Set left the value before | bl-723 2027-01-01, the slave's buffer emptied by each write (so the RTD2556T board's own run of 2026-12-31 looked: 120 Sets 1 ms apart, then a Get, and the value was an earlier one): a Set, a Get or a Set of another code 0.1 to 12 ms later, both in force every time, before up to 7 of 8 lost; not tried on a board |
| stale STOP | the slave has one STOP flag for reads and writes. A transfer that ends just before the host writes a request (the read of a reply, or the one-byte probe write ddcutil sends 1.1 ms before its first request) leaves its STOP set when no poll came between; a poll that lands inside the request then sees the request's sub-address and that STOP together and would take a part of it. So when a poll sees the sub-address and STOP together, it clears both, takes the bytes that are there and polls again after 2 ms (`DBGSLAVE_CI_AGAIN`); that poll ends the write (a new STOP, or none: the cleared one was the write's own). When a new sub-address came meanwhile, the write before is handed over if it is whole by its length byte, else the new one replaces it. A whole Set is handed over at once: it has no answer, so a STOP of its own that comes later ends nothing. 2 ms is longer than the longest write that fits the buffer (18 bytes with the address, 162 clocks) at 81 kHz or more (E3.3 run of 2026-12-15, the capabilities request at offset 91 was lost after a 16-byte read of the 7-byte reply at offset 90; run of 2026-12-20, 2 of 20 first requests after a probe were lost while only a read's STOP was looked for) |

## Values (one store, BLD.DDC)

VCP 10 (brightness) and 12 (contrast) read and set the same values as the OSD (`spec/settings/values.tsv` column
`ddc`); a set from DDC/CI changes the live value only, never the saved image (SL.SOURCE). VCP D6 (power mode) reports
01 (on) while the MCU answers; a set is ignored (report only, no power key, the power state follows
the signal). 04 (off) is for power saving, which the firmware does not have yet (`spec/power`, M2 power saving): the
service reports 01 until power saving exists and keeps the slave answering in it. VCP DF reports MCCS version 2.2 (0x0202).

VCP 14 (select colour preset) is a list: the MCCS codes of the `vcp.tsv` column `codes` stand for the stored values, a
Set of another code is ignored; 0B = the user colours below, 0C = the calibration table below (user 2, ignored while there is no table). A DEBUG image before the read arm answers the default (05) while the picture is still
Native: the store has handed nothing over yet.

### User colours

`svc/svc_vcp.c`, in every image but DEBUG DP (`vcp.tsv` image = colour, `lib/colour_image.h`: no room there). The values are
rows of the settings store (`spec/settings/values.tsv` colour_temp .. gamma). As every DDC/CI value they are live only: a boot starts with what the
menu saved (`spec/settings/README.md` "Colour values").

| code | what it does |
|---|---|
| 16, 18, 1A | video gain R, G, B, 0.. 255: the channel keeps (v + 1) / 256 of its gain code after the Contrast, so 255 = the panel as it is; no gain above 1 |
| 6C, 6E, 70 | video black level R, G, B, 0 .. 254 (a Set of 255 gives 254: that byte means "never saved" in a record), 128 = none (`spec/colour/contrast.tsv` black_zero): added behind the gain, a quarter of an 8-bit level a value |
| 0C | colour temperature request, 3000 K + v x 100 K (0B, read-only, gives the 100), up to 70 = 10000 K: sets the three gains to the point of the daylight locus, computed from the typical panel (`spec/colour/matrices.tsv` mtx_temp_*, no meter reading). 0 .. 9 count as 10 = 4000 K, where the locus starts; the black levels stay |
| 08 | any value but 0: colour preset back to Neutral, user colours cleared. Contrast, Brightness and Sharpness stay. Write-only: Get answers unsupported |
| 14 = 0B | user 1: the user colours as they were left (at first the panel as it is) |

- A Set of a gain, a black level or the temperature selects the user colours (14 reads 0B). Under another preset the
  user colours first take that preset's gains, no black level and its temperature, so only the value set moves; a Get under a
  preset answers these same values. The preset sRGB has its white in a matrix: the user colours start from it with all gains 255.
- The menu has them on its page White balance and as `User` in its row Colour mode (`spec/osd/menu.tsv`). Another choice there leaves the user colours; `User`
  brings them back and saves them as they are now, what DDC/CI set among them (`spec/settings/README.md` "Colour values").
- 0B is the stored value 5 of Colour. An image without the user colours, and older firmware, reads a record with it as Neutral.

### Gamma

VCP 72, in the images with the user colours, not saved by DDC/CI as above (`svc/svc_vcp.c`, design:colour "Gamma"). MCCS 2.2 puts the kind of the value in
the low byte. Silma takes these values and ignores any other:

| value | gamma |
|---|---|
| 6400, 7800, 8C00 | absolute (low byte 00), high byte = gamma x 100 - 100: 2.0, 2.2, 2.4 (`spec/colour/curves.tsv` gamma_choice_*) |
| xx05 | no gamma correction: Native, the panel as it is; Get answers 0005 |
| 0004 | relative to the display's own gamma, no change: Native |

MCCS has no value for the sRGB law: Get answers 7800 while it is in use, and DDC/CI cannot set it (the menu row Gamma does; DEBUG images: C5 49 1A 04). The
gamma goes with every colour preset and keeps it; VCP 08 sets it back to Native. The maximum in the reply is 0.

### Saturation and hue

VCP 8A (colour saturation) and 90 (hue), 0.. 100, 50 = the picture unchanged, in the images with the user colours, not saved by DDC/CI
as above (design:colour "Saturation and hue"). They go with every colour preset and keep it; a value above 100 is taken as 100; VCP 08
sets both back to 50. Saturation 0 is a grey picture, 100 is 1.5 times the chroma; hue 0 and 100 are a turn of 30 degrees each way.

### Calibration table

A host stores one output curve for each channel in the monitor: 256 points of 16 bits (`svc/svc_calib.c`; the flash side is `spec/settings/README.md`
"Calibration sectors"). In the images with the user colours, on a board whose flash table has the two sectors (PCB800869); only these list 73, 74 and the
14 code 0C in their capabilities (`vcp.tsv` image = calib). On the board: four tables sent, read back and shown, each
with the display CRCs computed before the run.

| message (payload) | answer |
|---|---|
| E2 73 0000 | E4 0000 0100 0100 0100 10 10 10: three curves of 256 entries, 16 bits each (MCCS 2.2 LUT size) |
| E7 74 0000 01 iiii rrrr gggg bbbb | writes point i (0 .. 255); no reply |
| E7 74 0000 02 iiii, then E2 74 0000 | E4 0000 rrrr gggg bbbb: point i as it was sent, of the upload while one runs, else of the table in use; the null message when there is none |
| E7 74 0000 01 01kk aaaa bbbb cccc | writes row k (0 to 2, the red channel's first) of the colour matrix; no reply. E7 74 0000 02 01kk names it for a read, as a point |
| E2 73 / E2 74 at another offset | E4 with that offset and no data: the end of the value |
| 0C | checks and commits an upload, then shows it: 14 = 0C, saved; without an upload nothing |
| 14 = 0C | shows the table; ignored while there is none |

- **Point 0 starts an upload**: the monitor erases a sector and stands still for up to 0.3 s, so the host waits 1 s after it. The same point 0 again before
  point 1 is taken as a message sent twice; later it starts the upload over.
- **A point that is there is not changed** (a different value for it is ignored): start over with point 0.
- A message can be lost (a bad checksum, one sent while the monitor is busy with its flash): the host reads all points back before 0C and sends the missing
  ones again. 0C with a point missing commits nothing, and the upload goes on.
- **A colour matrix** goes with the table as three points more, 256.. 258 (MCCS has no code for one). A row says how much of the red, green and
  blue light of the picture its channel shows: three signed values, 2048 = 1.0, from 0 to 1.999 on the diagonal and from -1.0 to 0.999 beside it. The three values of a row
  have to sum to 2048, so that greys stay as the table makes them: the monitor forms the one on the diagonal from the other two. With a matrix the light of the picture is
  taken by the sRGB tone curve, so the table has to make that curve. The rows come at any time after point 0; all three or none: 0C with a part of them commits
  nothing. A table without them has no matrix. Firmware from before 2026-12-27 ignores the rows (a read of one gives the point named before) and shows a stored
  table without its matrix. On the board: two tables with a matrix, saturation and hue in it, a plug cut, then a table without one, each with the display CRCs
  computed before the run.
- After 0C the check takes about 0.2 s; points sent meanwhile are dropped. Until the commit, and after a power cut before its end, the old table stays.
- From point 0 to the commit the backlight is at 100 % (no PWM edges, BLD.FLASH); 10 s without a point give the user's brightness back, the next point
  goes on with the upload.
- A Table Write at an offset other than 0 is ignored: ddcutil ends its table writes with an empty piece.
- The table is the output curve of the picture (design:colour "Calibrated"): the preset's gains, the black levels and the Gamma choice (72) do not act
  under it, so a tool measures with 14 = 02 (Native) and Contrast 50 and sends what makes that picture right. 257 x i at point i is the unchanged picture.
- The menu has the table as `Calibrated`, the last choice of its row Colour mode (`spec/osd/menu.tsv`): the keys offer it only while there is a table, and the
  choice saves the preset. A saved 0C shows the name also without a table, as a Get answers it.
- Under 14 = 0C the gains read 255. A Set of a gain, a black level or the temperature leaves the table for the user colours, which start from Native.
- An image without the table, and older firmware, reads a saved 0C as Neutral.
- Host tool: `tools/silma_calib.py` (Linux i2c-dev). `measure` sets 14 = 02, 12 = 50, 72 = 0005, 8A = 50 and 90 = 50, all live only; `upload FILE.cal`
  takes the curves of an ArgyllCMS dispcal file (the first table, value x 65535 at i / 255), sends them by the rules above and commits; `compare`
  reads the table back. It leaves 0C for 02 before an upload, so 14 = 0C afterwards tells that the commit was taken. The same curves must not be
  in the graphics card as well. bl-367 2026-12-26: the DEBUG image, a file of dispcal 3.3.0, 3 % of the messages spoiled: the
  computed picture; about 50 s. On the board: `measure`, a file of dispcal 3.3.0, the same with `--primaries`, an upload stopped before its commit
  and an identity table, at the slower pace of the test bench (50 ms after each message, the tool alone pauses 12 ms).
  With `--primaries` (the measured x and y of the panel's red, green and blue) it adds the matrix that makes sRGB colours of them.
- VCP 75 (block LUT) is not served: within the 16 bytes of the slave's buffer it carries less than 74.

VCP 62 (audio speaker volume) and 8D (audio mute, 01 mute, 02 unmute) set Volume and Audio mute of the store in the
images with the audio output (`vcp.tsv` column image, `lib/audio_image.h`); they are heard only while the setting Audio
is On (`spec/audio/README.md` S10), and Audio itself has no code. Other images answer unsupported and do not list them.

### Input

VCP 60 (input source) is a list with one code in the images whose one input is HDMI (`vcp.tsv` image = hdmi, `lib/input_image.h`): Get answers 11
(HDMI 1), a Set of 11 changes nothing and any other is ignored. It tells a host's input list what is there.

An image with the DP receiver (`vcp.tsv` image = dp) lists two codes: 11 = HDMI, 0F = the USB-C input ("DisplayPort 1", the signal it carries;
MCCS has no code for the plug).

- Get answers the input in use, as the OSD names it (`svc_input_named()`): the shown one; with nothing shown the selected one, in `auto` the last
  one shown. So 60 does not tell whether the select is `auto`.
- Set asks for the select `HDMI` or `DP` the way the menu's Input row does (`spec/dp/README.md` "Input select"), also when that input is the one
  shown; the menu row follows. Any other code is ignored. MCCS has no code for `auto`: the menu or a start brings it back (the select is not saved,
  `lib/settings_values.h` SV_INPUT is not used here), and so does the rule for a select without a picture (`svc_input_nopic()`): a host that selects
  the USB-C input with nothing there gets its HDMI picture back.
- Both hosts can do this, whichever picture is shown: the one on the HDMI DDC, and the source on the USB-C input over its AUX channel (row "Channel"
  above). Each can take the picture and give it back.
- Seen on the board both ways, from HDMI with ddcutil too and from a laptop on USB-C.

An image with the DP receiver and the analog input lists three codes: 11, 0F and 01 (analog video 1), each a select of that input alone, with the
rules above; the menu's row Input follows it (`../vga/README.md` "Which input is shown"). Beside HDMI alone the two codes are 11 and 01.

An image with a second HDMI connector (`lib/hdmi2_image.h`) lists 11 = HDMI and 12 = Mini HDMI (MCCS: HDMI 1 and HDMI 2), with the same two rules
for Get and Set; the select falls back to `auto` by the rule of spec/board/rtd2556t_97.md "Which connector is shown". Either connector's host can
ask, whichever picture is shown (next section).

### Second connector

These images serve 0x37 at both HDMI connectors, as those with the DP receiver serve their two hosts (row "Channel"), with DDC3 (FF22 = 4), the DDC
pins of the second connector, in the place of DDC0. The chip's own switch goes to DDC3 too when a host writes there. The
debug protocol at 0x35, and with it the bench and the rescue, stays at the first connector, so a computer at the second one must not take the slave
from it (all of these):

- A request at the second connector is served to its end, but it does not start the quiet time and does not count against a knock: with a 0x35 host
  in sight the windows keep their 50 ms and a request that began in one, and a 0x35 host that knocks gets its look after the request at hand.
- After `CH_FAR_POLLS` = 60 ticks (120 to 300 ms: 2 ms each while a write is open, else 5) with none at rest (a write without its STOP, messages with no pause between; DDC/CI 1.1 asks
  for 50 ms) the request at hand is given up, and the switch stays off for `CH_REST_POLLS` = 12 ticks (60 ms): the first connector has the slave
  alone then.
- While an update session is armed the switch is off: the session's host is the one at the first connector. An update message at the second
  connector is answered as an unknown one, with the null message.
- The flags of the EDID read and of SCL (FFE5) are those of the first connector. DDC3 has its own (FE72), which are not used: without a 0x35 host in
  sight 0x37 has the slave anyway, and with one the host at the second connector waits for a window.

On the RTD2556T board, whose chip is another one with the same slave block, the messages, the values and the share work as written here.
With the second connector served too the first one answers as before, and a computer at the second one set the brightness. Hosts
at both at the same moment have passed in the emulator only.

### Status codes

Images with the USB-C input and no analog one (`lib/input_image.h` SILMA_STATUS_CODES; the image with three inputs has no code bank with room for them):
the monitor tells a host on either cable what it shows and how the USB-C link stands. For a computer that has nothing but its own cable to look at a
missing picture with. Read only: a Set is ignored, and a read changes nothing in the monitor. Get VCP answers 16 bits, the
maximum FFFF. The debug slave 0x35 stays closed over AUX. `svc/svc_mon.c`; the codes E0 to FF are the maker's own (MCCS 2.2), the numbers in them.

| code | high byte | low byte |
|---|---|---|
| E0 version | 0 | 1: this table. A change of a meaning counts it up. An older image and one without the codes answer "unsupported" |
| E1 picture of the input shown | why it is refused: `spec/video/policy_limits.tsv` reason_*, 0 when no reason is known | 0 no signal, 1 taken, 2 refused |
| E2 width, E3 height, E4 refresh | 16 bits: pixels, lines of the whole picture (an interlaced one too), 0.01 Hz | 0 in all three while no timing is known |
| E5 format of the USB-C stream | bits a component, 0 not known | bits 3:0 colour: 0 RGB, 1 4:2:2, 2 4:4:4, 3 grey only, 4 unknown; bits 5:4: 0 SDR, 1 HDR PQ, 2 HDR HLG (seen only while the setting HDR is on); bit 6 interlaced. Holds the last stream: read it with state 3 of E6 |
| E6 USB-C link | rate as in DPCD 100h (06, 0A, 14), 0 without a link | bits 3:0 lanes, 0 without a link; bits 6:4 state: 0 none, 1 in training, 2 trained, 3 with a stream; bit 7 a partner is attached |
| E7 counts since the boot | links trained | links that broke, so that the monitor had to tell the source by an HPD interrupt; a source that turns its output off or trains again is none. Each count stays at 255 |
| E8 the source | 0 | bit 0 it read the EDID since it was plugged in, or since the monitor changed its EDID (the chip's read flag); bit 1 DP Alt Mode is configured |

- A host reads E0 first and goes on only at a version it knows.
- Readers: `tools/silma_link.py` (every system of `spec/update/hosts.md`) and `tools/silma_link.ps1` (Windows, with its Monitor Configuration API: no
  Python, no driver library). Whether Windows passes DDC/CI to a USB-C monitor is up to the graphics driver: the script was never run on Windows.
- Seen on the board over both cables, with links of three kinds.
- With ddcutil: `ddcutil getvcp E6`, and so on; it prints the four bytes mh ml sh sl, the value is sh sl.

## Analog input (images that have it)

The rows of `vcp.tsv` with image `vga` are the adjustments of the analog mode that is shown (`../vga/README.md` "By hand"). They are
not values of the store: `svc/svc_vga.c` asks the input for them, and the input keeps them per mode. While no analog picture is
shown, a Get answers "unsupported" and a Set does nothing. A Set above the maximum is the maximum. The capabilities string of
these images lists the codes; every other image has neither the codes nor the names. Passed in the emulator, not tried on a
board or with a host program.

These images have two hosts as those with the DP receiver do (row "Channel"), with channel 0, the DDC pins of the analog input, in
the place of DDC0. belief: the chip's own switch goes to that channel too when a host writes there (OF-VGA-DDCCI). VCP 0x60 is a
select there (row "Input") with 01, analog video 1, in the place of 0F: a Get names the input in use, a Set of 11 or 01 asks for
that input, every other value does nothing. The select is not stored.
With the DP receiver in the image too there are three hosts, on DDC1, DDC0 and channel 0: the firmware brings the slave back to DDC1 from either of the
two others, and holds it for a request on any of them. Passed in the emulator with all three asking and setting in turn, each beside every shown input.

## Desktop hosts

How the brightness controls of desktop systems reach 0x37, read from their published sources on 2026-12-24, and how often they get through in
the shares without and with the rule "No 0x35 host". (The last column is from its first form, with a fixed look of 30 ms every 0.83 s; with the knock no use failed in bl-416 2026-12-24, release and DEBUG image: 156 of 156 of these patterns on amdgpu / i915, 28 of 28 single Gets beside a host at another address every 100 ms, 8 of 8 after a scan of the whole bus; beside a host every 5 ms that never stops 58 of 60.) Tick model of the share, 4000 uses each at random phases (belief; bl-358
2026-12-24 on the DEBUG image without the rule: 8 of 30 single Sets).

| host | what it does on the bus | share rule alone | with "No 0x35 host" |
|---|---|---|---|
| ddcutil 1.4.1 | reads the EDID on the bus, then all its tries within 3-5 ms | 100 % (rule "EDID read") | 100 % |
| ddcutil and its library from 2.2.0 on, finding the display | the EDID comes from the operating system (drivers i915, xe, amdgpu, radeon, nouveau), not from the bus; a one-byte write to 0x37, 3 tries 400 ms apart: two periods of the share, so all three meet the same phase | 37 % | 100 % |
| KDE, one brightness change (that library) | Get and Set of VCP 10; tried again after 1, 2 and 3 s, then the control is taken away. A NACK with errno 5 or 6 (amdgpu, i915) ends the Get at once | 28 % (other drivers 79 %) | 100 % |
| GNOME extension that runs ddcutil 2.2 | finds the display each time, then a Set | 39 % | 100 % |
| MonitorControl on macOS | Apple silicon: 5 rounds of two writes, about 40 ms a round; Intel: two writes 10 ms apart | 100 %; 30 % | 100 %; 98 % |
| one Set or Get with no second try | the worst case for Windows, whose own retries are not published | 25 % | 97 % |

## Open facts

| key | question | test |
|---|---|---|
| OF-DDCCI-SHARE | Do common DDC/CI hosts (ddcutil defaults, a desktop OS's monitor control) meet a 50 ms window every 200 ms within their retries, and does a bench 0x35 client with a retry over one window lose no command? ANSWERED YES for the bench clients, m3-3p 2026-12-16 (DEBUG build F73AD3E4, share on): B3.4 run 20261216T114625-silma_m3_b34_coexist-hw, 20 rounds of getvcp + 0x35 read back to back, all 40 answered (12-14 tries per getvcp, about 130 ms; 47-48 NACKed 0x35 tries after each DDC/CI turn, the 500 ms quiet time; no bad reply), and a 10 s poll at 100 ms, 65 requests answered at about 150 ms each (the share cycle sets the pace); B3.1 run 20261216T120550-silma_m3_b31_ddcci-hw getvcp / setvcp / timing all answered. ANSWERED for ddcutil 1.4.1 with its default retries, m3-close 2026-12-20: NO by the window alone (8 of 30 runs), YES with the rule "EDID read" above (all 42 read runs), because it reads the EDID before every request. For desktop systems NO by the rules above, from their sources: a host that does not read the EDID shortly before its request has only the 50 ms window every 200 ms (table "Desktop hosts"); hence the rule "No 0x35 host": one Get with no second try is answered 37 of 40 times instead of 9 of 40, and a 0x35 client that was silent for 12 s gets its answer after at most 63 tries, about 0.7 s. The three misses met the fixed look that rule had then (1339, 1364 and 1367 ms after the Get before, the look at 1330-1384 ms by the rule's times); without it, with the knock: 330 of 330. Still open: a run with a real desktop system, Windows above all | bench B3.1 (ddcutil-style requests over the window rule, count NACKed tries) and B3.4 (0x35 peeks interleaved with DDC/CI requests: every peek answered after its retries, every DDC/CI request answered) |
| OF-DDCCI-BUF | Depth of the data buffer in CI (slave 0: 16 bytes, OF-IICBUF, measured for the debug protocol) | bench: a capabilities reply of 38 bytes (6E 80\| 35 E3 oh ol + 32 + cs) needs more than 16; until measured a fragment carries at most `MCCS_CAPS_CHUNK_FOR(16)` = 10 string bytes (16 - 6). MEASURED for the reply direction, bl-188 2026-12-23 (run 20261223T215418-silma_bl188_flash-hw): the MCU writes 32 bytes before FF29 bit 2 (full) comes; a 33rd write is lost and raises bit 5 (overflow), a read of the empty buffer raises bit 4 (underflow), as the register book has them. The host-write direction is not measured, so `DBGSLAVE_CI_DEPTH` stays 16. A longer fragment is not needed for the string: ddcutil reads the whole capabilities string from the board in fragments of 10 bytes (6 of 6 runs, run 20261220T095045-silma_m3_e33_dbg-hw), as emu2 does (11 fragments, share_run) |
| (closed) OF-DDCCI-IRQ, OF-DDCCI-NULL | slave 1's interrupt routing and hardware null message: not used, slave 1 stays off (m3-3i 2026-12-16) | - |
