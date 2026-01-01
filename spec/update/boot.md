# Loader, install, confirmation and fallback

Code: `lib/upd_log.c` (boot record log), `lib/upd_boot.c` (the loader's decision), `lib/upd_rec.c` (the image's
records: confirmation, commit, what a slot holds, free slot), `lib/upd_pkg.c` (package and live header check), `lib/upd_inst.c`
(installer and LZSS decoder), `lib/upd_inflate.c` (deflate decoder), `lib/upd_flash.c` (allow lists, checked writes), `lib/upd_keys.c` (the installer's key
guard). The loader links all of them; the image's updater (L1b builds, `svc/svc_upd.c`) links the log, the records,
the check and the allow lists, with a key guard that always refuses. None of them uses internal RAM (the image has about one byte of it left): every
value that lives across a call is an XDATA object of fixed address, the log state (`upd_lg`) and the package
(`upd_pk`) are single objects instead of pointer arguments, and the code avoids the 32-bit sums of two variables that
SDCC spills to internal RAM. The emu2 run checks the result: the loader harness links with DSEG, OSEG and BSEG empty.

## Boot record (0xBD000 / 0xBE000)

A log of 16-byte records in two sectors:

| offset | size | field | meaning |
|---|---|---|---|
| 0 | 1 | kind | STAGED 1, INSTALL 2, INSTALLED 3, CONFIRMED 4, BAD 5 |
| 1 | 2 | seq | sequence number, serial arithmetic: a is newer than b when (a - b) mod 65536 is 1..0x7FFF |
| 3 | 1 | slot | staging slot A 0 / B 1 (STAGED, INSTALL, INSTALLED), 0xFF (CONFIRMED, BAD) |
| 4 | 4 | id | image id (header CRC, `package.md`) |
| 8 | 1 | tries | INSTALLED: 0xFF at write; one bit cleared per boot (no erase). Outside the check, so clearing a bit keeps the record valid |
| 9 | 2 | - | 0xFF |
| 11 | 4 | check | CRC-32 of bytes 0-7 |
| 15 | 1 | commit | 0x00, programmed last and alone |

| key | rule | reason |
|---|---|---|
| UP.B.REC1 | A record counts when its commit byte is 0x00 and its check matches. The writer programs bytes 0-14 first and the commit byte alone after them; a cut leaves a record without the commit byte, which counts as used space and is skipped | a torn record is never read as a valid one |
| UP.B.STATE | The state is the newest valid record of each kind (and of each slot for STAGED). Copies of the same record (same seq) merge: their tries bytes are ANDed | the sector switch copies records; a boot counted on either copy counts |
| UP.B.SWITCH | When the active sector is full, the writer erases the other sector, then copies the kept records (at most six, one per state entry) oldest first, so the newest copy is written last. The active sector is the one with the newest record; on a tie (the copy is complete) it is the one with room | until the last copy is in, the full sector still holds the newest record and stays active: a cut during the switch loses nothing |
| UP.B.WHO | The loader writes INSTALL (fallback), INSTALLED, BAD and the tries bits; the image writes STAGED, INSTALL and CONFIRMED. Both write only the log sectors and their own area (UP.L.ALLOW) | one writer per area |

## Boot flow of the loader (bank 0)

| # | what | rule |
|---|---|---|
| 1 | interrupts off, watchdog kicked, ISP enables kept as at reset, the PLL clock, the block protect (`layout.md` UP.L.BP) | UP.ISP, UP.B.CLOCK |
| 2 | read the boot record log | UP.B.STATE |
| 3 | the decision below, at most four rounds; each round reads its state from the log again, so a cut anywhere resumes from the flash alone | UP.B.DEC |
| 4 | START: set FFFC = 0x1F, write FFFF = home bank from the hand-over routine; the image's crt0 follows at the same address in the home bank | UP.B.HAND | The hand-over routine sits at 0x0078-0x007F of the common area; the loader and every image hold the same eight bytes there: MOVX @DPTR,A and seven NOPs (`loader/ldr_vectors.s`, checked by `tools/ldr_pack.py`). The loader enters it with A = home bank and DPTR = FFFF; crt0 of the image follows at 0x0080 of the home bank. 0x0080 of the loader waits with the watchdog kicked | when an FFFF write takes effect is not known (BK4); the stock family pads NOPs. emu2 2026-12-17: the hand-over works with the switch at once and late by 1, 3 and 6 instructions (OF-UP-HAND, model only) |
| UP.B.SNAP | The loader reads none of the reset-cause registers the image's crt0 snapshots (D760-D76C) and writes only FFEA of them (watchdog clears). The relink decides whether the loader takes the snapshot for the image | the snapshot after a loader shows FFEA as the loader left it |
| UP.B.PINS | The loader drives the same pins as the start of the image's pin init, by the board's files (`crt0_pins.s`, `flash_pin.h`; on rtd2556t_97 only /WP). On pcb800869: VBUS switch off, backlight and panel VCC latches off (crt0), flash /WP low and push-pull (`ldr_fl_init()`), high only inside the write window (once at every boot for the block protect, `layout.md` UP.L.BP) | the install runs dark; the flash status takes a new value only with /WP high once the lock status is in (SRP0 = 1) |
| UP.B.KEYS | The loader is linked for layout L1b only (`make loader` sets SILMA_LAYOUT_L1B; `loader/ldr_flash.c` stops the compile otherwise). Its plain read, erase and program refuse the L1b key sector (`UPDL_KEYS_START`, 0xBF000: a read gives erased bytes and reads nothing, an erase or program returns E_FLASH); the old key place 0x5F000 is a live slot sector there and is read, erased and programmed like the others, its erase behind the core's key guard (`layout.md` UP.L1B.GUARD). `upd_fl_key_byte()` reads one byte of either key place and nothing else; it is the only read of 0xBF000 | the keys never leave the chip (UP.HDCP); a loader on a board before the key move erases nothing of the keys. A board without a key in its flash has none of this (`layout.md` UP.L.NOKEY) |
| UP.B.FLDRV | The flash primitives of bank 0 (`loader/ldr_flport.c`, `loader/ldr_fl.h`: write window, busy wait, erase, read port and port program) use the instruction bytes and poll bounds of the image's flash engine (`ip/flash/flash_cmd.h`, shared by `ip/flash/flash.c` and `loader/ldr_flport.c`) in the same register order (FL.WINDOW, FL.PORT); the loader's lib/upd interface with the key sector guard sits on them (`loader/ldr_flash.c`), and so does the key move tool (`keys.md`). The functions stay two: the engine is banked code of the image (code bank 6, its code range read by the emulator's rule R1.FLASH), bank 0 has no code banking | one register order, no banked call in the loader |
| UP.B.LTEST | `tests/host/test_loader.py` (make host-test) builds the loader in a folder of its own and checks the link (every platform primitive present, no banked call, internal RAM data within 16 B), the bank 0 file (marker, hand-over bytes, free areas) the status its write window opens with, the order of the block protect (UP.L.BP: after the PLL clock, before the boot record), and the refusals of `tools/ldr_pack.py`, for both boards (rtd2556t_97: no marker, no key guard). The emu2 run of the loader image on the board model (real driver, L1b board, power cuts, the key guard's reads, the block protect of bank 0 over the whole run) is the behaviour proof | the firmware build of a variant makes no loader: the host test builds it |
| 5 | RECOVER: wait (LED pattern), the ISP slave answers; later the recovery receiver (UP.B.REC) | |

The decision (`upd_boot`), one round:

| case | condition | action |
|---|---|---|
| pending | an INSTALL newer than the newest INSTALLED and than the newest BAD of any image (UP.B.ONEBAD) | check the slot's package (UP.P.CHECK, UP.P.ID) and install it (UP.B.INST): INSTALLED; on any failure BAD of that image and the fallback; next round |
| trying | the newest INSTALLED is neither CONFIRMED after it nor BAD after it | if fewer than UP.B.TRIES bits of its tries byte are clear: clear one more, check every bank CRC of the live slot (UP.B.CRC) and START if it is that image; else (tries used up, or the check fails) BAD of that image and the fallback; next round |
| plain | otherwise | check the live header: valid and its image not BAD after its install: START. Valid but BAD (a cut fell between BAD and the fallback's INSTALL), or no valid header: the fallback; with no fallback START a valid header anyway, else RECOVER |
| after four rounds | | START if the live header is valid, else RECOVER |

The fallback (UP.B.FALL): if a CONFIRMED record exists and its image is not BAD after it, find a slot whose STAGED
record and package have that image's id and append INSTALL for it. The next round installs it.

## Install

| rule | text | reason |
|---|---|---|
| UP.B.INST | Before anything is erased every coded record is decoded once without a write (`package.md` UP.P.DRY). Then the live header sector is erased, unless it already holds the package's header. Then for each bank row: if the bank's common area and code area CRCs already equal the header, skip it; else erase its sectors that do not read erased (common area, the empty 0x7000 sector except in the home bank, the code area rounded up to whole sectors), write the common area (from the package for the first row, else a copy of the bank of the row before, already checked), decompress and write the code area, and check both CRCs again. Every program is read back. The image header is programmed last, after every bank is checked | resumable without progress records: a power cut repeats the check and goes on where the flash differs; a live slot without a valid header is never started |
| UP.B.DEC | The decision keeps no state in RAM between its steps: each round reads the log again, and no step relies on one before it having finished | a power cut anywhere resumes from the flash alone |
| UP.B.DARK | The installer runs with the panel off (backlight off first, the panel power order of the image's spec), LED pattern "updating", interrupts off, watchdog kicked before each erase | an erase stalls the MCU up to 300 ms (M3 flash engine FL.STALL / FL.DOG) |
| UP.B.TIME | Install time: about 95-111 erases (45-300 ms) and 400 KB of port programs (about 30 us each, belief): 20-50 s of flash time. The MCU work comes on top: about 860 DW8051 cycles per byte of live slot (decode, program in 16-byte pieces, read back, two CRC passes), about 12 s for 300 KB at the PLL clock. At the reset clock (7.16 MHz) that is 145 s. A whole image of 281 KB in emu2, power on to the start of the new image: 48.6 s with loader 2 and LZSS, 47.9 s with loader 3 and LZSS, 54.2 s with loader 3 and deflate (both with the walk of UP.P.DRY); the shorter upload saves more | from the M3 flash engine times; emu2 cycle count of the SDCC build 2026-12-17 (code fetch not modelled: a lower bound) |
| UP.B.CLOCK | The loader sets the MCU clock the image uses (PLL) before it checks or installs anything | at the reset clock a full check of 400 KB takes about 41 s and an install several minutes; at the PLL clock 3.4 s and about 12 s |

## Confirmation and fallback

| key | rule | reason |
|---|---|---|
| UP.B.TRIES | 3 tries | a user who unplugs the board twice during the first seconds does not lose the update; a crash loop falls back within three resets |
| UP.B.CONF | The image appends CONFIRMED after its main loop has run UP.B.CONF_S seconds (10 s) without the crash path and the display service has reached a settled state (active picture, no signal or power save). Without usable data of the panel (`spec/edp/panel_block.md`) it stays unconfirmed | the same idea as the boot_count reset after 30 s, shorter so a power cut in the first minute does not count against a good image |
| UP.B.FALL | Fallback = append BAD for the new package and install the package of the last CONFIRMED image (the other staging slot); then INSTALLED for it, already confirmed once, so its tries start again | the previous image came up before |
| UP.B.ONEBAD | The log keeps one BAD entry, the newest (UP.B.STATE). So an INSTALL is pending only while it is newer than the newest BAD of any image, not only of its own: once the loader has written INSTALLED or BAD after an INSTALL, no later BAD brings it back. The trying case, the live slot's BAD and the fallback compare the BAD's image id. An older BAD of a second image is forgotten: a confirmed image that went BAD after its fallback install can be chosen as the fallback again after another image fails, and gets its tries again (each such round ends in INSTALLED or BAD, so it ends) | with the image check alone, two failing images at once (an INSTALL whose package fails while an unconfirmed image still tries, no fallback package) brought the failed INSTALL back at every BAD of the other: the four rounds of every boot then alternated between them, two package checks and four BAD records per boot without end (host test `t_two_bad`; found by a cross-check of a second decoder of the log against this code) |
| UP.B.NOPREV | No good previous package (first update after an ISP flash): the host tool uploads the running image's package as "previous" first (decision list) | an automatic fallback needs a package to fall back to |
| UP.B.REC | Recovery (phase 2, decision list): the loader runs a small DDC/CI receiver that accepts a package into a staging slot (`protocol.md`), LED pattern "recovery"; until it exists the loader starts the live slot anyway if its header is good, else it waits with the LED pattern and path B brings the board back | the ISP slave answers in every case |
| UP.B.CRC | A full CRC of the live slot runs only on unconfirmed boots (decision D10); its time is in the README table OF-UP-CRC (emu2 cycle count). A plain boot checks the image header alone. The CRC is computed by the MCU (`lib/crc32.c`): the flash controller's own read-CRC engine is not used | the engine (FF64-FF75, CRC-8) runs only with the MCU held in ISP mode, and Silma leaves FF6F alone (`never_write.tsv` R1.ISPMODE; `open_facts.md` OF-ATLAS-FLASHCRC, closed); an 8-bit result would also miss one damaged bank in 256 |
| UP.B.HAND | The hand-over routine sits at a fixed address of the common area (proposal 0x0078-0x007F, before crt0 at 0x0080); the loader and every image hold the same bytes there: write FFFF, then four NOPs, then crt0 of the image follows | when an FFFF write takes effect is not known (BK4); the stock family pads four NOPs; with the seven NOPs of today every start on the RTD2556T board worked |

## Putting a loader on a board

The loader goes in over the chip's ISP slave with a whole image, never alone and never by an update (UP.LOADER).

| step | what |
|---|---|
| 1 | `make loader`, then the image with it: `make LAYOUT=l1b LOADER_BIN=build/loader-pcb800869/loader.bin` (with `DP=1` for the USB-C input). The image is in `build/pcb800869-l1b/out` (`-dp-l1b`), bank 0 of it is the loader |
| 2 | HDMI cable in, `sudo ./silma detect`: the board and its flash, nothing written |
| 3 | `sudo ./silma install FOLDER` with that folder. It saves a copy of the whole flash first, moves the board's keys to their place of this layout (`keys.md` KM.PCORDER), then writes loader and image and compares every sector |
| 4 | `sudo ./silma status`; then one update over the cable, `tools/silma_update.py upload PACKAGE.slmp`, with the package of the same image (`tools/fwpkg.py pack`) |
| way back | `sudo ./silma restore COPY`: the copy of step 3 with the keys where that firmware looks for them. A write that was cut: the same command again; the ISP slave answers without a firmware |

A board that has an older loader gets the newer one the same way. Afterwards its row in `ids.tsv` may name the higher version, once every
board of the kind has it: the packer then uses what that loader knows (`package.md` UP.P.CODER). The loader version an image reports is that
of its source, not of bank 0 (UP.P.LDRVER), so note which loader was written.

## What a power cut does

| moment | flash state | next boot |
|---|---|---|
| upload into a staging slot | live slot and boot record unchanged, slot partly written | the running image boots as before; the host compares sector CRCs and resends what differs |
| STAGED / INSTALL record being written | torn record, ignored | old state: image boots; the host sees no INSTALL and sends the commit again |
| install, any bank | live slot mixed, header invalid (written last) | loader sees INSTALL newer than INSTALLED, installs again, skipping the banks whose CRC is already right |
| INSTALLED record being written | torn: install repeats (all banks skip, header rewritten only if different) | same image, one extra minute dark |
| first boots of the new image | INSTALLED with tries | each boot clears a tries bit; three without CONFIRMED -> fallback |
| CONFIRMED being written | torn: one more try counted | confirms on the next boot |
| BAD of a failed image written, fallback INSTALL not yet | the live slot holds the BAD image, valid header | the loader does not start a live image that is BAD after its install while a fallback exists: it appends the fallback INSTALL first (found by the host power-cut test) |
| fallback install | as install | as install |
| log sector switch | the other sector partly erased or partly copied | the full sector still holds the newest record and stays active until the last copy is in (UP.B.SWITCH) |
| bank 0 | never written by the firmware (UP.LOADER) | the loader always runs |

Checked by `tests/host/test_upd.c`. It cuts the power at sampled flash operations of every scenario, and at every
operation with UPD_FULL=1. A cut operation is torn: an erase leaves random bytes, a program leaves half its bytes.
The scenarios are install, fallback, upload, upload resume, each of them across a log sector switch, and the
boot after two failing images (UP.B.ONEBAD). After every
cut the boots that follow must start a whole image (the new one, or the old one where a fallback is the expected
end). Also, nothing outside the writer's allow list may change. The SDCC build of the same code runs in emu2 with
cuts at sampled operations, and its flash after every boot equals the host build's, byte for byte.
