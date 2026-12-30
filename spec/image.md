# Flash image layout (M0-M2)

What the boot ROM needs from the 1 MB SPI flash (ZB25VQ80), and which sectors Silma may write.

Boards of this layout: pcb800869 (spec/board/pcb800869.md). The host tools read this line
(tools/board_spec.py image_boards): a board not named here gets no image until its own layout is written
(the board spec notes, not published).

Machine-read tables (design:memory-map): the boot layout below (boot bank, marker address and bytes, code limit,
bank switch) is a chip fact in `spec/chip/rl6492/boot.tsv`; the flash part and what must stay in it (HDCP key
0x5F000) are board facts in `hw/boards/pcb800869.conf`, and the places Silma uses (settings 0xBB000 / 0xBC000) stand in
`spec/flash/places_1mb.tsv`. The Makefile takes the
marker from boot.tsv, `tools/pack.py --chip --board` refuses an image whose sector list touches a protected range
and writes the map into manifest.json, and `gate_bootmark.py` B10 fails such a sector list or a manifest whose map
differs from the spec. The tables state where the never-written sectors are; they relax nothing (never-write 0x5F000
stays a hard rule). The bench harness's ISP writer still keeps its own constant for 0x5F000 (its HDCP sector guard):
reading the board's flash map there is a writer change and waits for the user's approval.

| fact |
|---|
| After reset the MCU runs from bank 0 (flash 0x00000-0x0FFFF): FFFF reads 0x00 at reset, the reset vector is code address 0x0000 of bank 0 |
| Bank 0 must hold the 2-byte boot marker 0x55 0xAA at offset 0x7000 (flash 0x07000-0x07001). Without it no bank-0 code runs after a power-on (the MCU registers stay at their reset values; only the ISP slave 0x4A answers); with it the same code boots. An ISP restart (FFEE = 02) DOES run an unmarked bank 0 (gamma J3: three ~2 s lives of the new image inside one BM5 flash), so the marker protects power-on only; a flash keeps the MCU halted until the one final start (bench harness commit 178e88e). The factory image and the reference build both hold it there |
| The marker is exactly two bytes. The bytes from 0x7002 on are ordinary image bytes: the factory image has data there, the reference build code (it boots with 12 70 C8 at 0x7002) and the M0 bench image 0xFF; all three boot |
| The factory firmware places the 2-byte table at bank 0 code address 0x7000, keeps it out of the overlay analysis and leaves it out only in an image that is a user partition; no factory code reads it. So the boot ROM (or the flash controller before the MCU is released) is its only reader. None of the other chip families of the factory firmware tree has such a table |
| The marker does not set the flash read mode or clock: the table holds no third byte, and the code-fetch mode is register FF6C (reset 0x00, normal read), which the firmware writes itself (M0 phase 01: 0x40, then 0x60) |
| Without the marker the board is in a safe state after a power-on (an ISP restart runs the unmarked code, see above): no firmware code runs, so nothing can touch the ISP registers, and 0x4A answers (the ISP writer restores the board from there) |
| Apart from that marker the boot ROM needs no signature and no fixed block in bank 0: the factory image and the reference build share no other fixed block of 16 bytes or more in bank 0, and the reference build boots with 0xFF in bank 0 FE00-FFFF |
| So an image that writes bank 0 only, with the marker, loses nothing the boot ROM needs; the other banks keep the bytes the board holds |
| The board's HDCP 1.4 key data lies in flash sector 0x5F000 (bank 5). No value of it is used, stored or printed by Silma |
| The bank 11 settings sectors are 0xBB000 and 0xBC000; Silma does not write them before M3 |

## Silma's image (M0-M2)

| item | value |
|---|---|
| code | one 64 KB image in bank 0: vector table at 0x0000, crt0 at 0x0080, code and constants up to 0xFDFF; 0xFE00-0xFFFF stays 0xFF |
| boot marker | bytes 0x55 0xAA at bank 0 offset 0x7000-0x7001 in every image (rules below). Sector 0x07000 is in the bank-0 sector list, so the list always writes it |
| sectors written | the sixteen 4 KB sectors 0x00000-0x0F000 (bank 0), listed with their SHA-256 in `silma-<variant>-sectors.tsv` |
| never written | every sector outside bank 0, in particular 0x5F000 (HDCP data) and 0xBB000/0xBC000 (settings); a writer refuses them |
| 1 MB file | `silma-<variant>-1mb.bin` is bank 0 plus 0xFF (or plus a board readback given at build time): it is a comparison image, never written whole |

## Boot marker rules (QUESTIONS Q25)

| # | rule | reason |
|---|---|---|
| BM1 | Link: code addresses 0x7000-0x7001 of bank 0 hold no code, constant or initializer. Either the linker places the marker itself (an absolute 2-byte code area at 0x7000 holding 55 AA) or it keeps the two bytes free. Since refactor step B1 the whole sector 0x07000-0x07FFF holds only the marker: the main code area (HOME, CSEG, CONST from 0x0080) ends at 0x6FFF and a link past it fails (`tools/linkcheck.py`, Makefile `MAIN_END`); modules that do not fit go to the area HICODE at 0x8000-0xFDFF (Makefile `HICODE_SRCS`) | the reference build has code from 0x7002 on, so a 2-byte hole is enough |
| BM2 | Pack: `pack.py` reads the two bytes of the linked bank 0. 0xFF 0xFF: it writes 0x55 0xAA. 0x55 0xAA: kept. Anything else: build error, nothing written (the linker put code or data there; overwriting it would break that code) | the packer must never patch over code |
| BM3 | Gate: the image gate fails unless bank 0 0x7000-0x7001 = 55 AA, no linker-map area other than the marker covers 0x7000-0x7001, and the sector list holds 0x07000 with the SHA-256 of the image's sector. The 1 MB comparison image carries the marker too. Since B1: the linked image holds no byte in 0x7000-0x7FFF but the marker (gate_image BOOTMARK, absolute areas included), the packer refuses such a byte and writes 0xFF over the rest of the sector, and the post-pack gate fails a bank 0 with any byte but 55 AA in that sector (gate_bootmark B8, was a warning) | (a bank 0 without it does not boot, and the E0 checks passed on such an image) |
| BM4 | Emulator: the M0 harness (emu2 loader) starts bank 0 only when the marker is present; without it the model keeps the MCU at its reset values with only 0x4A answering, as the chip does | the E0 checks of 2026-12-06 passed on an image that cannot boot |
| BM5 | Write order: a flash write that changes bank 0 first erases sector 0x07000 (or programs it with 0x7000-0x7001 = FF FF), then writes and verifies the other sectors, and writes sector 0x07000 with the marker last. An interrupted write then leaves a board on which no code runs and 0x4A answers, never a marker over a mixed image. This applies to Silma images and to restores (reference build, factory image) alike. With the sector-set writer: three sets, (1) sector 0x07000 = its current content with FF FF at the marker, (2) all bank-0 sectors with FF FF at the marker, (3) sector 0x07000 as built. Because a Silma sector 0x07000 holds only the marker (BM1), set 3 programs no code; `tools/flash/bm5_stages.py` refuses a bank 0 with code in that sector unless `--allow-sector-code` (restoring a bank 0 that is not Silma's) |  |
| BM6 | The marker value is never anything but 55 AA. Whether another value would select something in the boot ROM is not known (open fact OF-BOOTMARK-WHY) and is not tested |  |

## Code banking (phase 2 from M1b gamma; USER decision 2026-12-10 23:59)

Mechanism and rules: docs/banking.md. Register: MCU.FFFF.PBANK_SWITCH (spec/chip/rl6492/regs.tsv).

| # | fact or rule |
|---|---|
| BK1 | With code banking on (FFFC bit 0) and bank by FFFF (FFFC bit 1), as crt0 sets them (FFFC = 0x1F, common page bit 6 = 0), the whole 64 KB code space is flash bank N (flash N * 0x10000 + address), N = the value of FFFF. There is no fixed common window: code that must run in every bank must be present at the same address in every bank |
| BK2 | The reference build keeps a byte-identical copy of bank 0 0x0000-0x29FF (vectors, start code, the bank switch code and the interrupt handlers) at the start of every code bank it uses (banks 1-10; bank 8 even 0x0000-0x6FFF); its bank switch code lies inside that copy, writes FFFF with one MOVX and goes on at the next address |
| BK3 | An interrupt is taken at its vector in the bank that is mapped at that moment, so the vector table and every function and constant an interrupt handler reaches must lie in the common area of every bank |
| BK4 | Whether a write of FFFF changes the fetch bank at the very next instruction or later is not known; Silma does not depend on it: the switch code is in the common area, byte-identical in both banks |
| BK5 | Silma's common area = bank 0 0x0000-0x6FFF (the whole main area: vectors, crt0, kernel, HAL, interrupt handlers, library helpers, CONST, and from 0x6F00 the data of the panel, `edp/panel_block.md`); bank 1 holds a byte-identical copy of it (gate), its sector 0x17000 is 0xFF and its code area BANK1 is 0x8000-0xFDFF (flash 0x18000-0x1FDFF). Code bank 2 (the OSD data bank: the tile stream and its one reader) is built the same way: common-area copy, sector 0x27000 0xFF, area BANK2 0x8000-0xFDFF (flash 0x28000-0x2FDFF). Code bank 3 (the second OSD data bank: the tile pool and its one reader) the same: common-area copy, sector 0x37000 0xFF, area BANK3 0x8000-0xFDFF (flash 0x38000-0x3FDFF). Code bank 4 (the tail of the tile pool and its one reader) the same: common-area copy, sector 0x47000 0xFF, area BANK4 0x8000-0xFDFF (flash 0x48000-0x4FDFF). Code bank 5 the same, but its code area BANK5 is 0x8000-0xEFFF (flash 0x58000-0x5EFFF): the bank ends below its last sector 0x5F000, the board's HDCP key data (common-area copy, sector 0x57000 0xFF, bank 5 image 0x50000-0x5EFFF = 60 KB; its length is the bank up to the protected range of the board flash map that ends the bank). Code bank 6 (the M3 bank: settings, DDC/CI, flash engine) is built like bank 4: common-area copy, sector 0x67000 0xFF, area BANK6 0x8000-0xFDFF (flash 0x68000-0x6FDFF). Code bank 7 (the growth bank: audio) the same: common-area copy, sector 0x77000 0xFF, area BANK7 0x8000-0xFDFF (flash 0x78000-0x7FDFF). Bank 0 0x8000-0xFDFF (HICODE) is mapped only while bank 0 is |
| BK6 | Flash written by Silma: the bank 0 sectors 0x00000-0x0F000 and, for an image with bank 1 code, the bank 1 sectors 0x10000-0x1F000. With the OSD data bank also the bank 2 sectors 0x20000-0x2F000 and, with the second OSD data bank, the bank 3 sectors 0x30000-0x3F000 and, with the third, the bank 4 sectors 0x40000-0x4F000 (set 2 like bank 1; bank 4 ends at 0x4FFFF, the sector 0x5F000 stays untouched), and with bank 5 code the fifteen bank 5 sectors 0x50000-0x5E000 (set 2; never 0x5F000, the board's HDCP key data, which stays in place), and with the M3 bank the bank 6 sectors 0x60000-0x6F000 and, with the growth bank, the bank 7 sectors 0x70000-0x7F000 (set 2 like bank 4). A writer refuses any other sector, in particular 0x5F000 and 0xBB000 / 0xBC000, and never writes the 1 MB file. BM5 order holds: the bank 1 sectors are written in set 2, before the marker sector |
| BK7 | MCU.FFFF.PBANK_SWITCH is write-only in effect: a MOVX read of FFFF gives 0 while bank 1 is mapped (it is not the mapped bank). Silma never reads it: the trampoline keeps the mapped bank in the XDATA shadow _k_pbank (kernel/bankcall.s, gate_xbank X7) |
