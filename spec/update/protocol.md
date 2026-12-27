# Update protocol on DDC/CI

Every constant below is a row of `protocol.tsv` (generated into `lib/upd_proto.h`, read by `tools/fwupd_proto.py`).
The image side is the updater module `lib/upd_ci.c` (UP.T.MODULE). Its reference model is the Python fake board of
the host tool test (`tools/fwupd_target.py`); both run over the C update core through `tests/host/upd_sim.c`, and the
host test holds them to the same bytes (UP.T.MODEL).

Transport: the DDC/CI slave 0x37 of the M3 work (one slave block shared with the debug slave 0x35 by the share rule;
a 16-byte slave data buffer until its depth is measured, OF-DDCCI-BUF). The framing is MCCS: Table Write (opcode E7)
and Table Read (E2, reply E4) on manufacturer VCP codes (0xE0-0xFF are the manufacturer range of MCCS). Any host API
that passes raw DDC/CI messages carries it (Linux i2c-dev, macOS IOAVService, the Windows GPU vendor I2C APIs). The
Windows monitor configuration API (Set VCP with a 16-bit value only) cannot carry it: it sends two data bytes a
message.

Framing (DDC/CI 1.1): a host write is 6E (address), 51, 0x80 | n, n payload bytes, and a checksum (XOR of every byte
from 6E on). A reply is 6E, 0x80 | n, n payload bytes, and a checksum (XOR of every byte, seeded with 0x50). The
slave buffer holds everything after the 51: length, payload and checksum, so a request carries at most 14 payload
bytes.

| VCP | message | payload |
|---|---|---|
| 0xF0 | data (Table Write) | E7 F0, unit offset (2: staging offset / 4, reach 256 KB), 4 or 8 data bytes, CRC-16 (2) of the offset bytes and the data (CCITT-FALSE: polynomial 0x1021, init 0xFFFF). A full message is 14 payload bytes: it fills the 16-byte buffer |
| 0xF1 | command (Table Write) | E7 F1 00 00, command, arguments |
| 0xF2 | status (Table Read) | request E2 F2 offset (2); reply E4 offset (2), up to 8 data bytes. An offset without data (a sector outside the session) answers the null message 6E 80 BE |

Commands:

| command | arguments | effect |
|---|---|---|
| ARM 1 | 53 4C 55 50 ("SLUP"), slot, package length (3) | starts a session on the slot. It must be the free slot (UP.T.ALLOW), and the length must fit it. The same ARM again in an armed session is taken as a resent message. During a session the slave stays on 0x37 (no 0x35 window) until COMMIT, ABORT or 10 s without traffic. Backlight steady, LED pattern "receiving" |
| ERASE 2 | sector index inside the slot | erases one sector; the slave is busy meanwhile (stall up to 300 ms: NACK, the host retries) |
| COMMIT 3 | flags (bit 0: install), package CRC-32 (4) | the updater checks the package in the slot (UP.P.CHECK); its length must be the armed one and its trailing CRC the one sent. Then it appends STAGED, and INSTALL with flag bit 0, and closes the session (state done). With INSTALL the image resets into the loader. Without it the package is staged only (decision D8: the running image's package as fallback). A COMMIT resent after done is taken as the same one |
| ABORT 4 | - | closes the session, nothing appended |

Status offsets (8 data bytes each, unless noted):

| offset | data |
|---|---|
| 0x0000 identity | protocol version, board, chip, variant, loader version, data bytes per write, reply bytes, 0xFF |
| 0x0001 image | running image version (4), build id (4) |
| 0x0002 ids | running image id (4), newest CONFIRMED id (4) |
| 0x0003 session | state (idle 0, armed 1, busy 2, done 3), armed slot, last error, free slot, armed length (3), 0xFF |
| 0x0004 staged | the id of the package slot A holds (4), of slot B (4): the STAGED record's id when the slot holds that package (UP.T.HOLD), else 0 |
| 0x0100 + n | CRC-32 of sector n of the armed slot (4 bytes; 0xFF to the sector end past the length) |

Errors: none 0, crc 1 (a data write's CRC-16 differs), state 2, range 3, not_erased 4, flash 5 (read back differs),
package 6, id 7 (board, chip or loader do not fit), slot 8, magic 9.

Rules:

| key | rule | reason |
|---|---|---|
| UP.T.IDEM | A data write programs only bytes that read 0xFF or already equal the data. Anything else is refused (not_erased) and changes nothing. A write equal to the flash changes nothing and sets no error, so writes need no sequence numbers: sending one twice is sending it once | host DDC paths resend a NACKed message, and a bus may deliver one twice (PC graphics DDC, flash-tool draft) |
| UP.T.VERIFY | The host checks every sector by its CRC (status 0x0100 + n) and sends only sectors that differ: erase if the sector is not blank, then the non-blank 8-byte pieces. The session's last step is COMMIT, which the firmware checks again over the whole package | correctness comes from the read-back, not from the bus |
| UP.T.RESUME | After a power cut or a reset the host reads the status and the sector CRCs of the slot and continues; the firmware keeps no session state across a reset | the staging slot is the state |
| UP.T.ALLOW | The updater writes only the sectors of the armed staging slot and the boot record (UP.L.ALLOW). ARM refuses the slot that holds the CONFIRMED image's package (UP.T.HOLD) | the previous image stays available for fallback |
| UP.T.HOLD | A staging slot holds a package when its newest STAGED record names the image and the slot's package head and image header (`upd_pkg_head()`: magic, format, length, loader version, header CRC = the id) give that id. The free slot (UP.T.ALLOW) and the staged status use it. The whole package CRC stays with COMMIT and the loader's fallback check: it reads the whole package (about a second per slot), too long for a status reply. A slot written over since its record (a flash write outside the updater that keeps the log sectors) holds nothing: it is free, and the host sees no fallback package and asks for it (UP.T.FIRST). A fault in the body behind a good head still counts as held: ARM refuses that slot as before; so does an upload of the same image cut after its head, over that image's older record (the loader's fallback check still finds the missing body, and the upload goes to the other slot). When both slots hold the CONFIRMED image's package, the one whose STAGED record is newer stays (the copy a COMMIT checked last) | with the record alone, a stale record protected a slot that held nothing and sent the upload to the other one, where the install overwrote the only package left: no fallback |
| UP.T.FIRST | First update after an ISP flash: no slot holds the CONFIRMED image's package. The host tool first stages the running image's package (COMMIT without install, `--previous`); it refuses to go on without it unless the user gives `--no-fallback` (decision D8) | an automatic fallback needs a package to fall back to |
| UP.T.RATE | Own host tool, no MCCS host wait: 8 data bytes per message every 13.7 ms (the 12 ms pause of UP.T.GAP and the transfer), about 580 B/s. emu2 2026-12-18: the 117 KB L1b release package took 220 s from the first status to the COMMIT (about 530 B/s; one of its 29 sectors needed another pass), and the host saw the new image running and confirmed 34 s after the COMMIT reset (15800 messages in all). With the MCCS waits (OS APIs): about 160 B/s, about 12 min | emu2 measurement (slave model timing); the real slave's buffer depth and timing stay open (OF-DDCCI-BUF) |
| UP.T.AUTH | No signature: anyone who can write this bus can reflash the chip through 0x4A anyway. ARM needs the magic; the package header must match board, chip and variant; a downgrade needs the package flag and the host option | a signature would protect nothing while the ISP slave is open (UP.ISP) |
| UP.T.DP | On the USB-C / DP input the same messages travel as I2C-over-AUX once M4 routes AUX I2C to the slave block (open: the slave listens on the HDMI DDC channel only today) | one protocol for both inputs |
| UP.T.REL | The updater is in release images: it is the user path. It adds a write path to release over 0x37 only, nothing over 0x35 | the release read-only rule is about the debug slave; DDC/CI Set VCP already writes in release |
| UP.T.MODULE | `lib/upd_ci.c` takes the payload of a request that `mccs_parse()` checked (source byte, length, checksum) and found well formed but not one of its own opcodes (E_OPCODE: Table Write E7, Table Read E2); it answers UPD_CI_NOT_MINE for anything that is not an update message, so the DDC/CI service keeps its null message for those. It builds the status reply frame itself; COMMIT with install returns UPD_CI_INSTALL and the service resets into the loader. State in one XDATA object, no internal RAM (the SDCC object has no DSEG / OSEG / BSEG bytes) | one framing check for every DDC/CI message; the image's internal RAM is full |
| UP.T.IMAGE | Layout L1b images (release and DEBUG; not DP: no bank 6 / XDATA room; not LAB: 18 B XDATA left with it) link the updater in code bank 7 (`svc/svc_upd.c`, module table rows `l1b !dp !lab`; the DEBUG image leaves out the bench studies for it, `lib/study_image.h`); layout L0 images link none of it and their DDC/CI service compiles to the same code. The DDC/CI service offers it every host write its framing check refused, and the updater takes only well-formed requests of no lib/mccs opcode (UP.T.MODULE). Its flash primitives use the flash engine in the update scope (`spec/flash/README.md` FL.UPD) and open the write window per operation; a window the settings service holds refuses the write (error flash, the host resends). No flash access before the first service tick of the share (DEBUG: after the read arm); that tick reads the boot log and the live header. An armed session keeps the slave on 0x37 and the backlight at 100 % (steady: no PWM edge for a stall, BLD.FLASH; erase and program wait up to 3 ms for it, else error flash); 10 s without an update message aborts it and the user's brightness comes back. COMMIT with install resets (deliberate reset) into the loader. The image confirms itself (UP.B.CONF) once per boot, UPD_CONF_S_S seconds after that first tick, when the live header is valid. Reads during a package check check in with the main loop (a walk is bounded by the slot). Its key guard always refuses: the image never erases a live slot sector | the user path needs the image; the stall rules of the settings store hold for the updater too; nothing of the update path in L0 images, which have no loader |
| UP.T.GAP | The host pauses 12 ms after every write (`tools/silma_update.py` GAP_S). The slave takes one write per DDC/CI poll (5 ms timer, 5-6 ms apart) and its buffer holds one message: a write that comes before the poll took the one before is lost together with it. The protocol has no write acknowledge, so a lost data write shows up only at the sector check (UP.T.VERIFY) and a lost command only in the session status | emu2 2026-12-18, L1b release image, updater session: write start to the updater's call p50 6.4 ms, p99 9.6 ms; without a pause the ARM after a status read never arrived; with 8 ms about 1 % of the writes were lost (the same piece again on each resend: the cadence repeats), with 12 ms (and the pause after a read, UP.T.POST) only the writes inside a flash erase or the image's confirmation (about 50 ms each) |
| UP.T.STALE | A host read may come before the board has loaded the reply of its request: the slave memory still holds the reply before it, and that reply carries an offset too. Two rules keep an old reply from passing: the image loads the null message before it works on an update message (`svc/svc_upd.c`: a sector CRC takes tens of ms), and the host never takes a status reply of the offset it read last without a read of another offset in between (a fence: identity before every session poll after a command, before the sector CRC that follows its data). A null or unframed reply is read again (3 reads) before the request is sent again | emu2 2026-12-18: an early read met the sector's CRC from before its data, so the host took the old value and resent the sector four times; an early session read after ARM showed the idle session from before it |
| UP.T.LOST | After a COMMIT the host reads the session behind a fence: still armed means the board did not take it (or refused it: the error field also keeps an older data write's error), and the COMMIT is sent again, at most 3 times in all; a resent COMMIT is the same one. A lost ARM or ERASE shows in the session (not armed) or at the sector check | a lost COMMIT would otherwise end the upload with "the board runs the old image" although every byte is staged |
| UP.T.FILL | The sector check's second try only sends the pieces again, without an erase (a lost data write left its bytes erased, UP.T.IDEM); the first and third tries erase first when the sector holds anything | emu2 2026-12-18: every lost write cost an erase (45 ms stall) and the whole sector again |
| UP.T.POST | The host also pauses 12 ms (UP.T.GAP) after every read before its next write. A write right after a read is lost: the slave poll meets the read's end and the new write in one look and takes neither (emu2 2026-12-18: the first two data writes after every sector CRC reply, so most sectors needed a second pass) | emu2 slave register trace around a sector CRC; with the pause six sectors took 53.8 s instead of 75.5 s, and 3 of 3624 writes were lost, all in the image's confirmation |
| UP.T.EMU2 | emu2 proof (2026-12-18, the real loader and L1b release images, the host tool's own code over the board model's DDC slave, a made-up key sector): an upload into staging B, COMMIT, the loader's install and the new image's confirmation end with the new image running and confirmed, the live slot equal to its 1 MB image, bank 0, the key sector and staging A unchanged, every flash operation inside staging B, the log, the settings sectors and (by the loader only) the live slot. Power cuts in the upload (two data programs), in the STAGED and the INSTALL record, in the install (first erase, a program, an erase, the header's last byte), in the INSTALLED and the CONFIRMED record, and a new image cut 3 s after each of its first three starts (fallback: BAD, the previous image installed again and confirmed): every run ends in a running confirmed image, and the host build of the loader decides the same on the final flash. The flash at the COMMIT reset equals the host build's after the same COMMIT (settings sectors aside) | the user path on the real images before any board write (USER-STEP-selfwrite.md S2) |
| UP.T.MODEL | The host test runs every host tool scenario (clean bus, bad bus, power cuts and resume, fallback, refusals) against the Python model and against `lib/upd_ci.c`, then feeds both boards the same random stream of host writes (status reads of every offset and the sector edge, ARM / ERASE / COMMIT / ABORT with good and bad arguments, data writes good, resent, out of range, with a bad CRC-16, whole uploads with resent COMMITs, frames the framing check drops, other MCCS requests): every reply must be the same bytes and the flash the same. Mutations of the C module (UP.T.IDEM off, the free slot check off, the sector CRC edge, the last unit's padding, the COMMIT CRC compare, the resent COMMIT, the CRC-16 polynomial) each fail it | the protocol has one meaning; the model stays the readable one |

Host tool: `tools/silma_update.py --bus N info | upload PKG [--previous PKG] [--stage-only] [--downgrade] | abort`
(Linux i2c-dev). It takes the layout from the board id in the identity (`spec/board/<board>_update.tsv`). Its test
(`tests/host/test_silma_update.py`) runs it against the fake board, with the Python model and with the image's updater module
(UP.T.MODEL). The test covers a clean bus and a bad one (NACKs, writes delivered twice, replies with a broken byte, erase
stalls); power cuts during the upload followed by a resume; a new image that never confirms (fallback); the refusals before
any write; the target's refusals; the slave poll (writes without the pause of UP.T.GAP are lost and the upload stops, with it
none is), replies read before the board loaded them (UP.T.STALE: no sector is sent twice), a lost COMMIT (UP.T.LOST), a lost
data write (UP.T.FILL: no erase) and a slot written over since its record (UP.T.HOLD: reported empty, `--previous` asked
again, the fallback works after the upload).
Usage: `--gap S` changes the pause (`--bus N [--wait S] [--gap S]`).
