# Firmware update from a PC

Status 2026-12-18: decisions taken (D1 a, D2 L1, D3 a, D4 a, D5 a; D6-D15 as recommended; D16 L1b with the key
sector at 0xBF000, AUTO as recommended). The update core (`lib/upd*.c`,
`lib/crc32.c`), the formats (`format.tsv`, `protocol.tsv`, `ids.tsv`; the places: `spec/flash/places_1mb.tsv`), the packer
(`tools/fwpkg.py`), the host tool prototype (`tools/silma_update.py`) and the loader bank (`loader/`, `make loader`,
in the M3 flash engine's register order) exist; they are checked by host tests (with power cuts at every flash
operation) and by emu2 runs of the SDCC build and of the loader image on the board model. Since 2026-12-18 the core,
the packer and the loader use layout L1b (`layout.md` UP.L1B.TABLE: the live slot is banks 1-8 whole, the installer
erases the old key place 0x5F000 only behind the key guard UP.L1B.GUARD); on emu2 the loader starts the real L1b release
image and restores it into an erased live slot (`layout.md` UP.R.EMU2, UP.R.CALL0). The key move tool (`keys.md`,
`make keymove`) is built and proven on emu2. The image's updater module (`lib/upd_ci.c`, `protocol.md` UP.T.MODULE)
exists and is held to the protocol's Python model by the host tool test (UP.T.MODEL). Layout L1b images (release and
DEBUG) link it with the DDC/CI service hook, the image's flash primitives over the flash engine's update scope,
the session on 0x37 and the confirmation (`protocol.md` UP.T.IMAGE, `spec/flash/README.md` FL.UPD), checked by the
host test of the glue. On emu2 (2026-12-18) the host tool updates the real L1b release image end to end over the
board model's DDC slave: upload into staging B, COMMIT, the loader's install, the new image confirms; power cuts in
the upload, the install, the records and before the confirmation, and a new image that never confirms, all end in a
running confirmed image (`protocol.md` UP.T.EMU2; host rules UP.T.GAP, UP.T.STALE, UP.T.LOST came from it). No
firmware writes its own code sectors on the board before the stages of USER-STEP-selfwrite.md (S1-S3, approved
2026-12-17 09:50) have their prerequisites.

Goal: a user updates Silma from a PC without the bench ISP tool: over DDC/CI on the HDMI input (a small host tool,
`hosts.md`) and over the USB-C / DP input once M4 runs; an interrupted update never
leaves a board that needs the ISP tool, and a new image that does not come up is replaced by the previous one.

| file | content |
|---|---|
| `layout.md` | the flash layout for updates: fixed loader in bank 0, one live slot, two staging slots, the boot record; the options weighed and the space numbers; L1b (D16): the key sector moved to 0xBF000 so the live slot is banks 1-8 whole |
| `keys.md` | the key move stage of layout L1b: the HDCP key sector from 0x5F000 to 0xBF000 and back, on the chip, power-cut safe |
| `package.md` | the image header in the live slot and the update package (compressed, one copy of the common area) |
| `boot.md` | the loader: boot flow, install from a staging slot, try counter, confirmation, fallback, and what a power cut does at every point |
| `protocol.md` | the update protocol on DDC/CI (manufacturer VCP table write / read), rate, resume after a power cut, arming |
| `hosts.md` | raw DDC/CI on Linux, Windows and macOS: which call of which library, what was run and what was not |
| `format.tsv` | every offset and constant of the image header, the package, the coding of its records and the boot record log (`lib/upd_fmt.h`, `tools/fwpkg.py`) |
| `protocol.tsv` | the DDC/CI framing, VCP codes, commands, status offsets and errors of the protocol (`lib/upd_proto.h`, `tools/fwupd_proto.py`) |

## Paths to the flash (all kept)

| path | when | needs on the board | bus needs |
|---|---|---|---|
| A. firmware updater (this folder) | normal update by the user | loader + updater (new) | short DDC/CI-sized writes, any speed, errors allowed |
| B. chip ISP slave 0x4A | first install, rescue | nothing: the ISP slave is in silicon and Silma never turns it off (`never_write.tsv`, rule R1 of the recovery path) | a qualified bus: the Pi writes 256-byte pages; a PC graphics DDC bus that resends or duplicates long writes needs writes of 3 data bytes or fewer (about 2 min a full image) |
| C. SPI clip | board bricked and no DDC host | board unpowered, clip | none |

Path B stays the rescue whatever path A does: an interrupted path A update never touches bank 0 (`layout.md`), and a
bank 0 without the boot marker still answers on 0x4A (`image.md`), on the HDMI cable: over USB-C 0x4A is there only behind a firmware that
has brought the port up (`spec/flash/README.md` "Over the USB-C cable").

## Hard limits (unchanged by this design)

| key | rule |
|---|---|
| UP.HDCP | The board's HDCP key sector (0x5F000 in layout L0, 0xBF000 in layout L1b after the key move: the board flash map names it) is never erased, programmed, read into a package, a CRC that leaves the chip, a log or a reply. Every allow list of this design is generated from the board flash map and leaves it out by construction; in L1b the old place 0x5F000 is live slot, erased only behind the key guard (`layout.md` UP.L1B.GUARD) |
| UP.SETTINGS | The settings sectors 0xBB000 / 0xBC000 belong to the settings store alone; no update step writes them |
| UP.LOADER | No firmware step erases or programs bank 0 (the loader) once it is installed; only path B (ISP) or path C writes it |
| UP.ISP | The loader and every image keep the ISP slave 0x4A enabled at all times, as today (`never_write.tsv`) |
| UP.FULL | The 1 MB comparison file is never written by any path |

## Open facts of this design (test before the code relies on them)

| id | question | test |
|---|---|---|
| OF-UP-BANKHI | Does FFFF = 0x08-0x0F map flash 0x80000-0xFFFFF (the live slot ends in bank 8, staging is read through the read port only)? | emu2 masks the bank to 4 bits (model choice), on the RL6432 too; bench, on each chip: a DEBUG image reads a known byte of bank 8 through a banked MOVC and through the read port, read-only. RL6432: YES for 0x08, the image's updater is code bank 7, linked to flash 0x88000, and it runs from there. Open for the RL6492 and for 0x09-0x0F |
| OF-UP-HAND | How many bytes after the FFFF write still come from the old bank (BK4)? | the hand-over routine keeps the old and new bytes equal for 5 bytes either way; emu2 model of both cases; bench proof is the first boot of a loader image (path B flash). RL6432: the hand-over works as built, every one of some ten starts; the number itself was not measured |
| OF-UP-BP | Which SR1 value protects bank 0 alone | ANSWERED with OF-FL-BP (`spec/flash/README.md`), bl-188 2026-12-23: SR1 24 / SR2 18 (TB 1, BP 001; taken / refused as the data sheet map says, seen at 0xBC000). Used by UP.L.BP (`layout.md`); no byte was tried in bank 0 itself. CLOSED |
| OF-UP-NACK | What the DDC slave does during an erase stall (NACK, clock hold, lost byte) | bench, DEBUG image, settings sector erase while a host reads 0x37 (the M3 settings sectors are the only allowed erase today) |
| OF-UP-CRC | Time of the table CRC-32 over 450 KB on the MCU | emu2 2026-12-17 (SDCC build, DW8051 cycles, code fetch not modelled): 179 cycles per byte through the flash read path; 400 KB = 3.4 s at the PLL clock (87.7 MHz), 41 s at the reset clock (UP.B.CLOCK). Per bank (common area 28 KB + code area, `boot.md` UP.B.CRC reads both for every bank): a full bank of 60928 bytes about 0.5 s at the PLL clock, 6.1 s at the reset clock (from the same cycle count). RL6432, a start of an unconfirmed image (check of the whole live slot) is up some 4.9 s later than one of a confirmed image; emu2 has 3.9 s for the unconfirmed one. The image's CRC of one staging sector: 77 to 83 ms in one pass of the main loop (emu2 55 ms). Open: the RL6492 |
| OF-UP-DPAUX | Does an I2C-over-AUX transaction on the DP input reach the slave block (0x37) and the ISP slave 0x4A? | ANSWERED, RL6492: both. 0x37 in the images with the DP receiver; 0x4A with a running image and through a halt of the MCU (reads only; `spec/flash/README.md` "Over the USB-C cable"). CLOSED |
| OF-DDCCI-BUF | The slave data buffer depth (16 bytes assumed) | M3 open fact, bench |
