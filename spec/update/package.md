# Image header and update package

Two formats with one set of fields: the image header that every installed image carries in its home bank, and the
package that a staging slot holds. The packer (`tools/fwpkg.py pack`) writes both from the linked banks; the loader
and updater (`lib/upd_pkg.c`) and the host tool (`tools/silma_update.py`) read them. Every offset and constant is a
row of `format.tsv` (generated into `lib/upd_fmt.h`, read by `tools/fwpkg.py`).

Byte order: every multi-byte field is big-endian (most significant byte first, as every multi-byte field in Silma).
CRC: CRC-32 of IEEE 802.3 (reflected polynomial 0xEDB88320, init and final XOR 0xFFFFFFFF; `zlib.crc32` on the host).
The loader and image compute it with four 256-byte byte-plane tables (`lib/crc32.c`, 1 KB of code); the MCU's own
flash CRC engine is believed ISP-only (BL-162 measures it; if it works from the MCU it can replace the software CRC
for the boot check, and the format stays).

## Image header (live slot, home bank 0x7000)

Sector 0x7000 of the home bank is empty today (BK5: 0x7000-0x7FFF of every code bank is 0xFF). The header sits at its
start, and the rest stays 0xFF. The other banks keep that sector 0xFF, or have code in it (UP.P.LOW).

| offset | size | field | meaning |
|---|---|---|---|
| 0x00 | 4 | magic | 53 4C 4D 49 ("SLMI") |
| 0x04 | 1 | format | 1 |
| 0x05 | 1 | board | number of the board (`ids.tsv`: pcb800869 = 1, rtd2556t_97 = 2); the loader refuses a header for another board |
| 0x06 | 1 | chip | number of the chip (`ids.tsv`: rl6492 = 1, rl6432 = 2) |
| 0x07 | 1 | variant and panel | bits 3:0: release 0, DEBUG 1, LAB 2, DEBUG with the USB-C input 3, release with the USB-C input 4; only the release images are offered for user updates (decision D12). Bits 7:4: the number of the panel the image is made for (`spec/panel/panels.tsv`: lp097qx1 = 0, so older headers stay right; 15 = a panel file without a row there) |
| 0x08 | 4 | version | major, minor, patch, build counter |
| 0x0C | 4 | build id | first four bytes of the git commit of the build |
| 0x10 | 1 | home | home bank number (1 in layout L1) |
| 0x11 | 1 | n | number of banks of the image (1..8, home bank first) |
| 0x12 | 2 | settings | settings record layout number the image reads and writes |
| 0x14 | 4 | common_crc | CRC-32 of the common area 0x0000-0x6FFF (the same bytes in every bank) |
| 0x18 | 8 x n | bank rows | per bank: bank number (1), code end high byte (1: the code area ends at 0xXXFF; 0xFD for a full bank), code start high byte (1: 0xFF = 0x8000, 0x70 = 0x7000, UP.P.LOW), reserved 0xFF (1), CRC-32 of the code area (4) |
| 0x18 + 8n | 4 | header_crc | CRC-32 of every byte before it |

The image id is header_crc. The boot record log, the protocol and the host tool name an image by its id. Two builds
that differ in any banked byte have different ids, because every bank CRC is inside the header.

Checks of a header (`upd_hdr_ok`): magic and format; n within 1..8; header_crc; board, chip and home bank equal to the
loader's; the first row is the home bank; every row's bank lies in the live slot, with its code end inside that
bank's part of the slot (0xFD in layout L1b, where every bank is whole; lower only in a bank a live slot ends inside)
and not below 0x80; its start byte is 0xFF, or 0x70 in a bank that is not the home bank; no bank appears twice.

## Package (staging slot)

| offset | size | field | meaning |
|---|---|---|---|
| 0x00 | 4 | magic | 53 4C 4D 50 ("SLMP") |
| 0x04 | 1 | format | 1 |
| 0x05 | 1 | flags | bit 0: downgrade allowed (UP.P.HOST) |
| 0x06 | 1 | loader | lowest loader version that can install it: 1, 2 when a bank has code from 0x7000 (UP.P.LOW), 3 when a record is deflate coded (UP.P.DEFLATE) |
| 0x07 | 1 | nrec | number of records = n + 1 |
| 0x08 | 4 | total | package length in bytes, trailing CRC included |
| 0x0C | 0x1C + 8n | image header | the header the package installs, whole |
| ... | | records | record 0: the common area (bank = home, address 0, raw length at most 0x7000); records 1..n: the code area of bank row 1..n in row order (address = the row's code start, raw length at most the row's code length) |
| total - 4 | 4 | package CRC | CRC-32 of every byte before it |

A record is an 8-byte header followed by its data. The header is destination bank (1), destination address (2), raw
length (2), stored length (2), method (1: 0 stored, 1 LZSS, 2 deflate). The raw length leaves out the trailing 0xFF bytes of the
area, because the installer erases the area first, so those bytes are already there. The packer stores a record
uncompressed (method 0, stored = raw) when its coder does not make it smaller. Which coder the packer takes: UP.P.CODER.

LZSS (method 1) uses a 4 KB window and a stream of groups. A group is one flag byte and then up to eight items; the
flag bits are taken least significant first:

| flag bit | item | meaning |
|---|---|---|
| 1 | one byte | a literal |
| 0 | two bytes b0 b1 | a match: distance d = (b0 << 4 \| b1 >> 4) + 1 (1..4096), length (b1 & 0x0F) + 3 (3..18): copy from d bytes back in the output |

Deflate (method 2) is a raw stream of RFC 1951: no zlib or gzip header, no checksum of its own, any mix of its block
types, a match up to 32768 bytes back.

Both decoders read their back-references from the flash they have just programmed (read port), so they need no window
buffer. Only the bytes not yet programmed (at most 16) sit in XDATA. The stream must end exactly at the stored
length with the raw length written. A match that reaches before the start of the record or past its raw length makes
the package bad.

Rules:

| key | rule | reason |
|---|---|---|
| UP.P.ONE | The common area is stored once. The installer writes it into 0x0000-0x6FFF of every bank of the image: from the package for the first bank, and as a copy of the bank checked just before for each later one | each bank repeats the 28 KB common area: 7 x 28 KB of the 444 KB an image writes today |
| UP.P.LOW | A bank row may begin at 0x7000 (start byte 0x70). The byte was reserved, 0xFF, so every header and package made before means the same as it did. The loader knows the byte from version 2 on; the packer writes at least 2 as the lowest loader into a package with such a bank and 1 into every other (but for UP.P.DEFLATE), so a board with a version 1 loader still takes all packages of its images | UP.R.LOW (`layout.md`). A version 1 loader would unpack that bank's code 4 KB too high: it refuses the package by its loader field |
| UP.P.LDRVER | The loader version an image reports (`protocol.md` identity) and checks a package against is that of the source the image was built from, not read from bank 0. An image of a tree with loader 3 on a board with loader 1 therefore lets a package for loader 2 or 3 through, and the loader refuses it: the image is marked bad and the running one stays | no such package is made for a board that has a version 1 loader: only the images with the USB-C input need 2, and their board gets its first loader with them; no package asks for more by its coding than the oldest loader of its board (UP.P.CODER) |
| UP.P.LZSS | LZSS as above, a greedy encoder with hash chains (`fwpkg.lzss_encode`); the host test decodes every record of every vector both in Python and in C | release 99078 B, DEBUG 105824 B, LAB 110725 B for main 3357d3b (dry pack 2026-12-17) |
| UP.P.DEFLATE | Deflate as above, from loader version 3 on (`lib/upd_inflate.c`, written from RFC 1951). The packer takes the shortest of a few settings of Python's zlib (`fwpkg.deflate_encode`); another build of zlib may give other bytes of the same meaning, and the image id does not depend on them. The window is the format's whole 32 KB, as it costs no RAM; the code tables take 2.2 KB of the loader's XDATA (3.1 of 5.3 KB used). The packer writes 3 as the lowest loader into a package with such a record | PCB800869 with the USB-C, HDMI and VGA inputs (a study link of 2026-12-30): LZSS 182271 B, 6143 over UP.L.SIZE; deflate 156816 B, 19312 free. The image with the USB-C input of 2026-12-31: 144417 B |
| UP.P.CODER | The packer takes deflate for a board whose oldest loader is version 3 or later (`ids.tsv`, column loader) and LZSS for every other. The loader takes both, and stored records, in one package | the packages of the RTD2556T board go in with its loader 1; a board that gets its first loader now has version 3 |
| UP.P.DRY | Before its first erase the installer decodes every coded record once and writes nothing: each stream must be whole, stay inside its record and end with it. A package that fails is refused as a bad package, and the live slot is as it was | the package CRC finds damage on the way, not a packer that wrote a wrong stream: without this the fault shows when half the live slot is gone, and an update without a fallback package would end there. What the bytes mean is checked after they are written, by the CRC of each bank |
| UP.P.CHECK | Before using a slot, the loader and the updater check the package (`upd_pkg_check`): magic, format, total length within the slot, loader version, the image header (checks above; this head part alone is `upd_pkg_head`, UP.T.HOLD), the package CRC, nrec = n + 1, and every record header: method, stored = raw when stored, bank and address of its row, raw length within the area, and the records ending exactly at the package CRC | a staging slot may hold old or foreign bytes (UP.L.FREE) |
| UP.P.ID | The package's image id (its header's CRC) must equal the id of the STAGED or INSTALL record that names the slot; the loader refuses an INSTALL whose package has another id | a slot overwritten after its record was written is never installed under the old name |
| UP.P.NOHDCP | The packer refuses an image whose bank rows or code reach the key sector or the settings sectors (both outside the live slot in layout L1b), a bank outside the live slot, a home bank that is not the first row, and code past 0xFDFF | UP.HDCP |
| UP.P.META | `fwpkg.py pack` of a `make LAYOUT=l1b` out/ takes board, variant, panel, version, build id and settings layout from the image header the build carries (`tools/pack.py`, UP.R.PACK) and refuses a package whose image header differs from it, or an option that names another value: the package's image id is the built image's | release L1b link of the relink stage: 107488 B, image id BE8679D5 = the built header's (2026-12-18) |
| UP.P.SIZE | The packer refuses a package larger than the smaller staging slot (176128 B) | UP.L.SIZE |
| UP.P.HOST | The host tool parses the package and refuses a package for another board, chip, panel or variant (`--any-variant` lets the variant pass, never the panel; a panel without a number of its own needs `--own-panel`), a newer loader, and a downgrade unless the package flag and `--downgrade` are both given, before it sends a byte | an obvious mistake costs no flash cycle |

## The bank move of layout L1

Superseded by layout L1b (D16, `layout.md` UP.L1B.MAP): every bank moves up by one, bank 5 is whole, and an L1b build
packs as it is. `--bank-map` stays for size checks of an old link. The L1 text, for the record:

Today's image is linked for banks 0-5. In L1 it moves up by one bank, and bank 5 of the live slot is short (its code
must end at 0xEFFF, below the HDCP key sector). Today's bank 4 holds about 30 KB of code, which does not fit the 28 KB
code area of the short bank. So the relink must not simply add one to every bank: the dry packs map 0:1, 1:2, 2:3,
3:4, 4:6, 5:5 (`fwpkg.py pack --bank-map`). The relink chooses which bank goes to bank 5, and the packer refuses any
choice that does not fit (UP.P.NOHDCP).
