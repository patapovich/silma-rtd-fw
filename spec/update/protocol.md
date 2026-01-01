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
| 0x0004 staged | STAGED id of slot A (4), of slot B (4) (0 = none) |
| 0x0100 + n | CRC-32 of sector n of the armed slot (4 bytes; 0xFF to the sector end past the length) |

Errors: none 0, crc 1 (a data write's CRC-16 differs), state 2, range 3, not_erased 4, flash 5 (read back differs),
package 6, id 7 (board, chip or loader do not fit), slot 8, magic 9.

Rules:

| key | rule | reason |
|---|---|---|
| UP.T.IDEM | A data write programs only bytes that read 0xFF or already equal the data. Anything else is refused (not_erased) and changes nothing. A write equal to the flash changes nothing and sets no error, so writes need no sequence numbers: sending one twice is sending it once | host DDC paths resend a NACKed message, and a bus may deliver one twice (PC graphics DDC, flash-tool draft) |
| UP.T.VERIFY | The host checks every sector by its CRC (status 0x0100 + n) and sends only sectors that differ: erase if the sector is not blank, then the non-blank 8-byte pieces. The session's last step is COMMIT, which the firmware checks again over the whole package | correctness comes from the read-back, not from the bus |
| UP.T.RESUME | After a power cut or a reset the host reads the status and the sector CRCs of the slot and continues; the firmware keeps no session state across a reset | the staging slot is the state |
| UP.T.ALLOW | The updater writes only the sectors of the armed staging slot and the boot record (UP.L.ALLOW). ARM refuses the slot that holds the CONFIRMED image's package | the previous image stays available for fallback |
| UP.T.FIRST | First update after an ISP flash: no slot holds the CONFIRMED image's package. The host tool first stages the running image's package (COMMIT without install, `--previous`); it refuses to go on without it unless the user gives `--no-fallback` (decision D8) | an automatic fallback needs a package to fall back to |
| UP.T.RATE | Without the 50 ms MCCS host wait (own host tool; the slave polls every 5 ms in a session): 8 data bytes per message, about 1-1.4 KB/s; a 99 KB release package takes about 70-100 s plus about 25 erases. With the MCCS waits (OS APIs): about 160 B/s, about 10 min | buffer depth and slave timing are open (OF-DDCCI-BUF) |
| UP.T.AUTH | No signature: anyone who can write this bus can reflash the chip through 0x4A anyway. ARM needs the magic; the package header must match board, chip and variant; a downgrade needs the package flag and the host option | a signature would protect nothing while the ISP slave is open (UP.ISP) |
| UP.T.DP | On the USB-C / DP input the same messages travel as I2C-over-AUX once M4 routes AUX I2C to the slave block (open: the slave listens on the HDMI DDC channel only today) | one protocol for both inputs |
| UP.T.REL | The updater is in release images: it is the user path. It adds a write path to release over 0x37 only, nothing over 0x35 | the release read-only rule is about the debug slave; DDC/CI Set VCP already writes in release |
| UP.T.MODULE | `lib/upd_ci.c` takes the payload of a request that `mccs_parse()` checked (source byte, length, checksum) and found well formed but not one of its own opcodes (E_OPCODE: Table Write E7, Table Read E2); it answers UPD_CI_NOT_MINE for anything that is not an update message, so the DDC/CI service keeps its null message for those. It builds the status reply frame itself; COMMIT with install returns UPD_CI_INSTALL and the service resets into the loader. State in one XDATA object, no internal RAM (the SDCC object has no DSEG / OSEG / BSEG bytes) | one framing check for every DDC/CI message; the image's internal RAM is full |
| UP.T.MODEL | The host test runs every host tool scenario (clean bus, bad bus, power cuts and resume, fallback, refusals) against the Python model and against `lib/upd_ci.c`, then feeds both boards the same random stream of host writes (status reads of every offset and the sector edge, ARM / ERASE / COMMIT / ABORT with good and bad arguments, data writes good, resent, out of range, with a bad CRC-16, whole uploads with resent COMMITs, frames the framing check drops, other MCCS requests): every reply must be the same bytes and the flash the same. Mutations of the C module (UP.T.IDEM off, the free slot check off, the sector CRC edge, the last unit's padding, the COMMIT CRC compare, the resent COMMIT, the CRC-16 polynomial) each fail it | the protocol has one meaning; the model stays the readable one |

Host tool: `tools/silma_update.py --bus N info | upload PKG [--previous PKG] [--stage-only] [--downgrade] | abort`
(Linux i2c-dev). Its test (`tests/host/test_silma_update.py`) runs it against the fake board, with the Python model
and with the image's updater module (UP.T.MODEL). The test covers a clean bus and a bad one (NACKs, writes delivered
twice, replies with a broken byte, erase stalls); power cuts during the upload followed by a resume; a new image that
never confirms (fallback); the refusals before any write; and the target's refusals.
