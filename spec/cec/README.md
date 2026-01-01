# HDMI CEC

CEC is one wire of the HDMI cable (contact 14 of the mini connector) that every device shares: open drain, a pull-up, and
short frames of up to 16 bytes at about 400 bit/s (the CEC part). This page is the driver: receive,
acknowledge, send, arbitration, retry; and what the display says and does on the bus as a TV.

The RL6492 has no CEC block, so the driver is a bit engine in the Timer2 handler. No chip pin of PCB800869 is known to
reach the wire (`OF-CEC-PIN`), so **no pin is driven and the board sends nothing**: the line is
a RAM byte. The driver is in DEBUG images only, of a board whose file has a pin for the line `cec line`; for another one `make DEBUG=1 PARTS=-usb-c,+cec`
builds it (beside the USB-C input the main area and HICODE are too small today, and the link says so). It is off after every start, and only the
debug command `C5 47 00 01` (the driver) or `C5 47 00 02` (the display as a TV) switches it on. It is proven in the emulator, in the host test and,
for the sending side, on the chip with the RAM byte; on no wire.

## The line

`build/board/<board>/cec_pin.h`, made from the file of the board. Without a line `cec line` in its `[pins]`: `cec_wire`
behaves like an open drain port pin (0 written = pulled low, 1 = let go, a read = the line). With one the macros work on that pin,
in its open drain function, because the engine never needs a driven high level; no image was ever made for such a board.
The emulator puts its bus model on the byte (emu2 `models/cec_line.py`: other devices, the limits of the standard).

## Bit engine

`hal/cec_isr.h`, inline text of kernel/isr_timer2.c; times and limits in `timing.tsv` (`make consts`: `hal/cec_timing.h`).

- **Between frames** it looks at the line once per kernel tick (1 ms). A start bit is low for at least 3.5 ms, so the
  look finds it and at least 2.5 ms of it are left, more than the longest low of a data bit (1.7 ms).
- **During a frame** Timer2 overflows every 0.1 ms and every tenth overflow is the kernel's tick, so the kernel's time,
  the watchdog kick and the LED slots keep their 1 ms. The step only writes the reload registers, one overflow ahead:
  no step and no tick is lost or late by the change.
- **One walk through the bit cells for both directions.** A bit begins at the falling edge that the step sees, or that
  this device makes. The line is read 1.0 ms after it; the edge was seen up to 0.1 ms late, so the sample lies 1.0 to
  1.1 ms after the true edge (limits 0.85 to 1.25 ms).
- **Sending.** The start bit and every bit are pulled for their nominal time. When another device pulls where this one
  sent a 1 inside the initiator address (the first four bits), that device has the line: this one lets go, goes on as
  the receiver of the same frame, and acknowledges it when it is for this device. After those bits such a low is a line
  error and ends the try.
- **Acknowledge.** A frame to the own address is acknowledged byte by byte. A broadcast is never pulled. A frame that
  finds no room in the ring (4 frames) is not acknowledged, so its sender sends it again; a broadcast is then lost.
- **Out of the limits**: the frame is dropped and nothing is acknowledged from there on. The engine sends no error
  notification (a low of 1.4 to 1.6 bit times that a follower may send, the missing acknowledge says the same).
  The rest of a dropped frame is watched step by step until the line was high for 5 ms: two 0 bits could look like a start
  bit to the 1 ms look.
- **Short bits**: the shortest legal bit is 2.05 ms. Bits of up to 1.9 ms end the frame before its first acknowledge,
  bits of 2.05 ms are always taken (`test_cec`, a step up to 0.09 ms late). Between the two the steps cannot tell them
  apart: bits of 1.95 ms are taken now and then, of 2.0 ms always.
- **Start bit**: a low of 2.0 ms or less is none, one of 3.3 ms or more always is (legal: 3.5 to 3.9 ms). Between them it
  depends on when the look comes: a low of 2.5 ms is taken in about 4 of 10 cases. No device sends one on purpose, and the
  bits after it still have to fit.

Between tries the line must be high for 3 bit times (retry), 5 (after a lost line) or 7 (every new frame, right
whoever sent last). A frame not acknowledged is sent again up to five times, a lost arbitration is no try, and after 1 s
without a free line the frame is given up (`CEC_BUSY`).

## Beside the other interrupts

Timer2 has the high priority but while the backlight PWM runs (`spec/backlight.md`): then INT0 and INT1 delay it. A late
step makes a pull longer or a sample later. The limits leave 0.15 ms for the sample and 0.2 ms for the ends of a pull; the longest wait on the
board is 0.09 ms ("Tests").
The debug slave's handler (INT1) can run for about 0.6 ms, six steps. A bit read then could be a wrong one, and a frame
has no check sum. So the end of that handler looks for a waiting step (`CEC_ISR_SLIP`) and the engine gives the frame up:
own frames are tried again, others are not acknowledged and their sender tries again. **Debug traffic can cost a try,
never a wrong byte.** `cec_b_late` keeps the longest wait of a step in units of 0.55 us.

## Interface

`ip/cec/cec.h` names no pin, no timer and no register: start with an own logical address, stop, change the address, send
a frame with a number of tries, poll the result, take a received frame. `ip/cec/cec_soft.c` fills it with the engine. A
chip with a CEC block (the RL6432 of the RTD2556T has one, "The block of the RL6432") gets another file behind the same
functions, and nothing above them changes. That file is not written: no board is known to have the wire on the block. The service `svc/svc_cec.c` runs at the
10 ms key sample.

## The display as a TV

`lib/cec_tv.c` (what is answered, pure logic, opcodes in `messages.tsv`) and `svc/svc_cec.c` (address, order of the
frames, wake and sleep). CEC version 1.4.

**Address.** Switched on, the display polls address 0 (two tries). Nobody there: it is the TV. Another device there: the same
with address 14. Both taken: no address, it only hears broadcasts and says nothing. A line held low: asked again after 1 s.
Then it tells everybody its physical address, 0.0.0.0 as every TV. The source's own address comes from the EDID: 1.0.0.0
(`hdmi_phys_a`, `../edid.tsv`), so the HDMI input is the first digit 1 (`test_cec_tv` compares the two).

| message to the display | answer |
|---|---|
| Give Physical Address | Report Physical Address 0.0.0.0, TV, to all |
| Give OSD Name | `Silma` |
| Give Device Power Status | on / standby / on its way, from the backlight and the power saving: what the user sees |
| Get CEC Version | 1.4 |
| Get Menu Language | `eng`, to all (the menu is in English) |
| Text View On, Image View On | none; wake |
| Standby, also to all | none; sleep |
| Active Source (to all) at the HDMI input | none; wake, but not after a Standby |
| Abort | Feature Abort, refused |
| Feature Abort, names, states and versions of others | none |
| anything else | Feature Abort, unrecognized opcode |

A message with too few operands, or to one instead of to all (or the other way round), is ignored; to a device without an
address (15) only the answers for everybody go. A frame is looked at when the answer before it is out; four more wait in
the ring and the next one is not acknowledged, so its sender tries again.

**Wake and sleep** are the receiver service's (`../power/power.md` "Standby and wake over CEC").

**Choices**, each with its reason:

| choice | reason |
|---|---|
| Active Source wakes only from the ordinary power saving | after a Standby other devices may still say who is active, and the display would light up again at once; the test program of the Linux kernel's CEC tools expects the same |
| only a Standby makes the display sleep, not Inactive Source | the source only says that it stops; without its signal the power saving comes anyway |
| never sent: Standby, key presses, Set Stream Path, Request Active Source | the display switches no other device on or off unasked, and it has one input |
| no vendor id (Feature Abort) | Silma has no number of its own from the IEEE, and another maker's would make sources use that maker's own commands |
| User Control Pressed is refused | a remote passed on by a source would work the menu; that is a question for the menu, and keys change nothing on a dark display anyway |
| the setting is On by default | a display that does not wake for its source is the surprise |
| off after every start in spite of it | no board has the line, and only DEBUG images have the code: the bench gives the display its line with CEC_POWER 2 |

### Asleep, against a published driver

The maker's published driver for a media player hands a list for its standby to a small processor
(`PUB:bpi-w2/rtk_cec.c@6e6aefc3`). Compared with what the display does while it is dark:

| message | there | here |
|---|---|---|
| a poll of the own address | acknowledged | acknowledged |
| Give Device Power Status | standby | standby |
| Give Physical Address | the address and the device type | the same |
| Get CEC Version | can be switched on | 1.4 |
| Give Device Vendor ID | can be switched on | Feature Abort: no number of its own ("Choices") |
| Standby | nothing | nothing |
| another question to it | Feature Abort with the reason "not in the correct mode" | the same answer as when lit |
| wakes it | each can be switched on: Image View On, Set Stream Path, Routing Change, Routing Information, a request for the audio system, a key press | from the ordinary power saving Active Source; always the two View On messages (text and image) |

Nothing that a sleeping TV needs is missing. Set Stream Path and the two routing messages are for sources and switches, the
audio request is for an amplifier. Two differences stay as they are: a question is answered in the dark too, because the
display can answer it, and a key press does not wake. A power key passed on by another device's remote is the one case to
look at again when a board has the line.

Other numbers there: 2 tries more by default (here up to 5), a frame given up after 4 s (here 1 s), both engines reset
before every set-up. All are inside the standard.

## The block of the RL6432

The RL6432 has a CEC block on the register pages 18 and 19; the RL6492 has nothing there. It is **the
same block, in a newer form, as the one in the published driver**: of the 133 fields described there 131 are here (one of
them with another width), only an analog switch and a pending flag are not. The 32-bit words are cut into bytes, in
another order for the send and retry words, and the chip has more fields (acknowledge by firmware, error flags, the wait
times of an acknowledge).

| address | what |
|---|---|
| 18A0 | mode (7:6: 0 off, 1 on, 2 and 3 tests; the published driver calls 2 standby and does not use it), own logical address (3:0) |
| 18A5 | with the address 15: a broadcast is not pulled low (7) |
| 18A3, 18A4 | the two clock dividers, 20 and 18 after a reset |
| 18A8 | the line as it is now (7), clear all interrupts (5), this device sent last (4), how often a frame goes again (3:0) |
| 18B0, 18B1 | receiver: on (7), reset (6), interrupt enable (4), sender of the frame (3:0); end of message (7), interrupt (6), FIFO overrun (5), bytes in the FIFO (4:0) |
| 18A9 | the received frame was a broadcast (6) |
| 18B4, 18B5 | sender: own address from here (7) and the address (6:3), on (2), reset (1), more than a header (0); interrupt enable (7), receiver's address (6:3), end of message (2), interrupt (1) |
| 18B9 | count of a FIFO: add to the sender's (6) or take from the receiver's (5) the number in 4:0 |
| 18C0-18CF, 18D3-18E2 | 16 bytes to send, 16 bytes received; the header is in neither |
| 18E5-18E8 | receiver's limits: start bit low at least, start bit at most, sample, bit at least |
| 18EF, 18F1-18F4 | sender's times: start low, start high, low of a 1, added low of a 0, high after it |
| 18EA | error flags: bit out of the limits (6), own frame disturbed (4), start bit out of the limits (0) |
| 19A0-19CA | four messages with an answer made by the block itself, and eleven more that only wake |
| 19E0 | power saving: on (7), interrupt (6) |

**Unit of the times**: 14.318 MHz / (18 x 20) = one count of 25.1 us. With it every reset value lands on the standard: start low
3.72 ms, sample 1.06 ms, 1 = 0.60 ms, 0 = 1.51 ms, bit 2.41 ms, shortest start low 3.52 ms, longest start bit 4.73 ms, shortest
bit 2.06 ms. The published driver has nearly the same bytes.

**Steps of the published driver** (`PUB:bpi-w2/rtk_cec.c@6e6aefc3`, in our words, not tried on this chip):

1. Reset the receiver and the sender, each with its interrupt flag, then write 0 to both.
2. Times, then mode, own address and dividers, then the number of tries, then the receiver on with its interrupt.
3. Received: the receiver switches itself off at the end of a frame. Read the count, the bytes, the sender's address and the
   broadcast flag, give the count back (18B9), reset the receiver and switch it on again. An interrupt with the receiver
   still on is a long frame: read what is there and go on.
4. Send: reset the sender, bytes without the header into the FIFO, add their number (18B9), then the address of the
   receiver and on; the third bit says that bytes follow the header. The sender switches itself off: end of message set = acknowledged,
   not set = failed. Write the flags back to clear them.

**A trap**: with the mode on and the receiver off the block goes on acknowledging frames for its own address, by the database.
So a frame that comes between two frames that the firmware fetches is acknowledged and lost; the receiver has to be on again
before the next start bit is over, or the acknowledge decided by the firmware (18A6).

What it would change on a board with the line: no work in Timer2, frames beside the backlight PWM and the debug slave, and a
display that hears the bus while its clocks are off.

**On the RTD2556T board the block does not hear the wire of the HDMI connector, and the wire does not hear the block**:

- The block is there: its registers hold the reset values of the table, and with mode 1 it takes its settings.
- Its line bit (18A8 bit 7) reads 0 with the wire high and low, with the block off and on. Polls of address 0 get no
  acknowledge, and nothing comes into the FIFO.
- It sends nothing that the wire shows: its own poll ends at once as failed, with the flag "own frame disturbed" (18EA
  bit 4). That is what it has to say when its line is low all the time.
- No readable pin follows the wire, and the board does not pull the wire up, as a display has to.

So its line ends inside the package, or at a pin behind a function value that the databases do not name, or the board
leaves the contact open. The reads cannot tell these apart (`OF-T-CECPIN`). Until then a driver file for the block has no
board to run on.

## The setting

HDMI CEC On / Off is stored (`../settings/values.tsv` cec, default On) and goes to the service at the load and at every change.

- **Off**: the display is no TV: the engine stops, the line is let go, nothing is acknowledged or answered, and no other
  device wakes or sleeps the display. Off while a CEC Standby runs does not light the display; a key or the return of the
  source does, as always.
- **On**: it takes its address again and tells it, when the line is there. Today that is the bench's CEC_POWER 2; on a
  board with the wire it is the start.
- The driver alone (CEC_POWER 1) does not follow the setting: it is the bench's tool.

A menu row comes with the board that has the wire. The bench changes the value with operation 5.

## Debug command C5 47 o v

| o | what |
|---|---|
| 0 | off (v = 0); the driver alone, without an address (1); the display as a TV (2; only with the setting On) |
| 1 | logical address v (0-14; 15 = none); the driver alone |
| 2 | byte v goes behind the bytes of the next frame |
| 3 | send the bytes put before, v tries (1-6); the driver alone |
| 4 | the bytes put before count as a received frame; as a TV |
| 5 | the setting HDMI CEC v (0 / 1), as a key change: refused before the read arm (rule SL.ARM), saved after the write arm |

`cec_svc` holds the newest result (`enum cec_result`), counters, and the newest received frame; `cec_tv` the display's
address, what the last frame asked for and the answer to it.

## Limits

- **Backlight PWM and reads over 0x35 together**: a read that meets a step ends the frame, so a bench script that reads
  all the time leaves no room for frames while the PWM runs. Without the PWM reads do no harm.
- **Crystal clock**: 0.1 ms is too short for the handler there, so no frame begins. A clock change during a frame is not
  handled; the engine must be stopped before one.
- **Flash erase** stops the core for 45 to 300 ms. A pull that runs then stays, the bus sees a held line and the frame is
  lost. The settings store asks `svc_cec_quiet()` first and erases later when a frame runs or waits.
- **Crash path**: it does not let the line go. That matters once a real pin exists.
- `ip/scaler/scaler.c` counts Timer2 inside a blank as if the period were 1 ms. During a frame a picture change may miss
  its blank and wait for the next one, or end early (a torn picture for one frame).
- **Asleep**: the bit engine needs the RUN clock, so while the driver listens (`cec_svc.on`) the power saving leaves the MCU
  and the block clocks on the M2PLL (`../power/power.md` P10, svc/svc_clk_sleep.c). A driver turned on while the display is
  asleep on the crystal hears nothing until the display wakes. A release image with CEC needs a better answer: the bus
  heard on the crystal clock, or the power of the PLL accepted.
- The main area of a DEBUG image is nearly full with the engine in it (`docs/banking.md`).

## Tests

- `tests/host/test_cec.c`: the engine and its main side on a simulated wire in 5 us steps: every corner of the timing
  limits, bits and start bits outside them, the rest of dropped frames at nine bit forms, frames of 1 to 16 bytes, tries, arbitration, held and cut lines, a full ring, the kernel tick, and interrupt
  loads up to 0.6 ms. Then the service as a TV on the same line: its address free, taken and both taken, questions,
  power states, wishes, four questions in a row, fed frames.
- `tests/host/test_cec_tv.c`: every message with its answer, all 256 opcodes to one, to all and without an address, the
  physical address of the EDID.
- `tests/host/test_svc_hdmi.c`, built with the service: `../power/power.md` C1 to C5, awake and asleep.
- The real DEBUG image in the emulator, 2026-12-23 (emu2 `models/cec_line.py` as the other device, which checks every
  pulse against the limits): all operations above, arbitration won and lost, refused broadcast, a line held low, off in
  the middle of a frame. Under load, frames of 2 to 5 bytes in each direction:

| load | frames | longest wait of a step | bit length | low of a 1 | low of a 0 |
|---|---|---|---|---|---|
| none | 6 + 6 of 6, all at the first try | 3 us | 2.397-2.405 ms | 591-600 us | 1.41-1.50 ms |
| reads of 13 bytes over 0x35 one after the other | 6 + 6 of 6, all at the first try | 35 us | 2.368-2.433 ms | 591-602 us | 1.41-1.50 ms |
| backlight PWM 25 % at 2400 Hz | 5 + 5 of 5, all at the first try | 37 us | 2.367-2.434 ms | 560-626 us | 1.40-1.52 ms |
| backlight PWM and a read every 200 ms | 4 + 4 of 4 | - | - | - | - |
| backlight PWM and a read every 50 ms | 0 of 4 sent, no wrong frame | - | - | - | - |

The Timer2 handler takes 11 us on average and at most 24 us (50 us with the backlight PWM's handler inside), so a frame
costs about 11 % of the core. The debug slave's handler takes up to 586 us (a read that searches the whole allowlist).
These are emulator times: the flash cache of the chip is not in the model.

On the bench board, frames sent on the RAM byte, the longest wait of a step is longer:

| load | longest wait of a step |
|---|---|
| none | 59 us |
| reads over 0x35 one after the other | 89 us |
| backlight PWM 25 % at 2400 Hz | 79 us |
| backlight PWM 3 % at 1000 Hz | 82 us |

So the sample lies at most 1.19 ms after the edge (limit 1.25 ms) and the end of a pull is off by at most 0.09 ms (limit
0.2 ms). A wait over 0.1 ms would hide a step from the count. One hidden step would put the sample at 1.29 ms at most,
still before the shortest 0 ends (1.3 ms), so the bit is read right; the pulls stay inside their limits.

**The display as a TV**, with a source that goes on sending:

- The real DEBUG image in the emulator with another device on the line, 2026-12-23: every answer of the table above; address 0
  taken: 14; Standby, dark after 0.25 s and for the 6 s watched; a second Standby and Active Source change nothing; Text View
  On or Image View On and a key bring the picture back in about 0.5 s without a "No signal" card; the source gone and back wakes
  it; without a source the panel comes on for 15 s with the card.
- On the bench board, frames given by the debug command: the answers, the panel off after Standby and
  still off 12.5 s after it with Active Source in between, on again by Text View On, by Image View On and by the source going and
  coming back; nothing with the TV off.
- Not shown: anything on a wire, and a real source.

## Credit

The order of the states (start bit, eight data bits, end of message, acknowledge) and the limits were checked against
the pico-cec project (github.com/gkoh/pico-cec, MIT licence). No code of it is used here.
