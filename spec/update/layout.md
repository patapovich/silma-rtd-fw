# Flash layout for firmware updates (draft)

Chip facts this layout rests on (`image.md`, `docs/banking.md`):

| fact |
|---|
| Every reset starts the MCU in bank 0 with code banking off; a power-on needs 55 AA at bank 0 0x7000 |
| No register remaps or offsets the code banks: MCU.FFFF.PBANK_SWITCH holds an absolute bank number and maps the whole 64 KB code window to flash N * 0x10000 |
| Interrupts are taken in the mapped bank, so every bank an image maps carries that image's common area |
| A banked call carries its bank number from the link; an image runs only in the banks it was linked for |
| The stock firmware family has a software two-image scheme on larger flash parts: a fixed first image in the low banks checks a signature of the second image, writes FFFF once from an address where both images hold the same switch code (padded with NOPs) and so continues in the second image. It is software, not a chip feature |
| MCU flash writes: 4 KB erase (20h) and the port program (FF7B) work from the running MCU; the ISP engine program (FF6F bit 5) does not |
| The board powers up with SR1 = 00 (no block protected) after a plug cut; FC is the ISP writer's volatile lock |

## Space today (main 3357d3b, release builds of 2026-12-17)

| variant | banks written | unique bytes (common area once + every bank's code area) | as LZSS (4 KB window, 12/4 bit) | as zlib -9 |
|---|---|---|---|---|
| release | 0-5 (95 sectors, 380 KB) | 172823 B | 96.6 KB | 79.8 KB |
| DEBUG | 0-5 | 184087 B | 103.2 KB | 85.4 KB |
| DEBUG LAB | 0-5 | 191374 B | 108.0 KB | 89.5 KB |

The M3 settings branch adds code bank 6 (about 10 KB). Each bank repeats the 28 KB common area, so an image of 7 banks
writes 444 KB though it holds about 180 KB. (pack of the built bank files, firmware update survey 2026-12-17).

## Options weighed

| option | layout | for | against |
|---|---|---|---|
| L1 fixed loader bank (recommended) | bank 0 = loader only, never rewritten; the image lives in banks 1-8 (one live slot, home bank 1); two staging slots hold compressed packages | interrupted update never touches the boot path; the whole common area stays the image's; the loader has room for a recovery receiver; one 64 KB block to protect; the stock family's own pattern | one relink: the image's home moves from bank 0 to bank 1 (crt0, trampoline start bank, link areas, pack, gates, bench writer sector lists); an install copies about 400 KB with the screen dark (about 30-60 s) |
| L2 frozen first sector | sector 0x00000 (vectors + loader core) frozen, an installer bank (15) frozen, the image stays in banks 0-7 | no relink of the home bank | the frozen sector lies in the common area, which DEBUG / LAB have 37-1100 B left of: about 4 KB of common code must leave it; frozen vector table (every interrupt one extra jump); 4 KB block protect needs an unproven status bit |
| T two executable slots | loader bank 0, slot A banks 1-7, slot B banks 8-15 without 11 | fallback without a copy | an image needs 7 banks today and 8 soon; two 8-bank slots do not fit 1 MB with bank 5 (HDCP) and bank 11 (settings) short |
| M self-rewrite, no loader | the image erases bank 0 marker first, rewrites itself, marker last | smallest | a power cut leaves a board that only path B can bring back; no fallback |

## Layout L1 (decision D2; the live slot of L1b replaces its two parts, below)

| range | sectors | use | written by |
|---|---|---|---|
| 0x00000-0x0FFFF | 16 | loader (own vectors, boot marker 55 AA at 0x7000, installer, decompressor, CRC table, later the recovery receiver) | path B / C only (UP.LOADER) |
| 0x10000-0x5EFFF | 79 | live slot banks 1-5 (bank 1 = home: common area, image header at 0x17000, home code 0x18000-0x1FDFF; bank 5 code ends at 0x5EFFF) | the loader's installer |
| 0x5F000-0x5FFFF | 1 | HDCP key data, never touched (UP.HDCP) | nobody |
| 0x60000-0x8FFFF | 48 | live slot banks 6-8 (all 8 banks used by today's L1b image after the move: bank 8 = code bank 7, the updater) | the loader's installer |
| 0x90000-0xBAFFF | 43 | staging slot B (172 KB) | the image's updater |
| 0xBB000-0xBCFFF | 2 | settings (UP.SETTINGS) | the settings store |
| 0xBD000-0xBEFFF | 2 | boot record log (two sectors, one erased at a time) | loader and image (records only) |
| 0xBF000-0xBFFFF | 1 | spare (erased) | nobody |
| 0xC0000-0xFDFFF | 62 | staging slot A (248 KB) | the image's updater |
| 0xFE000-0xFFFFF | 2 | calibration table (UP.L.CALIB) | the image, `svc/svc_calib.c` |

Rules of the layout:

| key | rule | reason |
|---|---|---|
| UP.L.SIZE | A package is at most the size of the smaller staging slot (172 KB); the packer refuses a larger one | both slots alternate as "new" and "previous" (`boot.md`) |
| UP.L.ALLOW | Three generated allow lists, each from the board flash map and this table: the updater's (staging A + B + boot record), the installer's (live slot sectors + boot record), the settings store's (settings). No list holds a bank 0 sector, 0x5F000 or another list's data sectors | one writer per area; a fault in one cannot reach the boot path or the key sector |
| UP.L.CALIB | The top two sectors are the calibration table's (`spec/settings/README.md` "Calibration sectors"), in no list of the updater or the installer, so an update keeps the table. Slot A was 256 KB until 2026-12-25; the largest package is unchanged (slot B), and a loader built before reads a package from the start of the slot | the settings sectors have no room for 2 KB |
| UP.L.TOPBANK | Banks 9-11 are never code banks of the live slot (staging B and the settings sit there); growth beyond bank 8 shrinks staging B and needs a new row here first | the settings sectors stay where the board keeps them |
| UP.L.FREE | The ranges used for staging and the boot record are erased on the factory board and outside the reference build's banks 1-10, except staging B, which a reference-build restore on the bench overwrites (harmless: the loader checks every package's CRC before use) | from the flash survey 2026-12-17 (vendor image: 0x88000-0xBAFFF, 0xBD000-0xFFFFF erased) |
| UP.L.BP | Bank 0 is block protected from the start of every boot. The loader writes the lock status (FC / 18, the whole part) before it reads the boot record: `flash_lock` in `loader/ldr_main.c` opens and closes its write window once, right after the PLL clock is on (the clock at which the MCU's status writes are bench proven). Its write window for an install is SR1 24 / SR2 18 (`loader_unlock_sr1`), which protects 0x00000-0x0FFFF alone; the image's window is 30 / 18 (`spec/flash/README.md` FL.HALF); both close with the lock status, so no window of the updater or the installer lifts the protect of bank 0. The bit map is proven (OF-FL-BP, bl-188 2026-12-23), the loader's use of it on emu2 only (`boot.md` UP.B.LTEST). A part that does not take the status changes nothing: the loader goes on, FL.ALLOW and UP.L.ALLOW hold as before. The one tool that writes bank 0 is the key move tool, which runs in place of the loader (`keymove_unlock_sr1`, `keys.md` KM.ALLOW). Path B lifts the lock itself, as after every ISP flash | a plug cut leaves the part unprotected (SR1 00); a runaway write cannot reach the loader; volatile, so a bad value is gone after a power cycle |

## Layout L1b: the key sector moved (decision D16, as recommended)

The user allowed on 2026-12-17 that the HDCP key sector moves when a flash layout needs it: in a stage of its own,
copy to the new place, compare, then erase the old sector (`keys.md`). L1 needs the move: its live slot keeps a hole
at 0x5F000, so live bank 5 is short (code ends at 0xEFFF) and the relink must reorder banks to fit. With the key
sector moved out of the live slot, the live slot is banks 1-8 whole and contiguous.

| range | sectors | use | written by | change from L1 |
|---|---|---|---|---|
| 0x00000-0x0FFFF | 16 | loader | path B / C only (UP.LOADER) | none |
| 0x10000-0x8FFFF | 128 | live slot banks 1-8, every bank whole (bank 5 = 0x50000-0x5FFFF) | the loader's installer | one range instead of two; holds 0x5F000 |
| 0x90000-0xBAFFF | 43 | staging slot B (172 KB) | the image's updater | none |
| 0xBB000-0xBCFFF | 2 | settings (UP.SETTINGS) | the settings store | none |
| 0xBD000-0xBEFFF | 2 | boot record log | loader and image (records only) | none |
| 0xBF000-0xBFFFF | 1 | HDCP key sector, moved here from 0x5F000 by the key move stage (`keys.md`); never written after it | the key move tool only | was the spare sector |
| 0xC0000-0xFDFFF | 62 | staging slot A (248 KB) | the image's updater | none |
| 0xFE000-0xFFFFF | 2 | calibration table (UP.L.CALIB) | the image, `svc/svc_calib.c` | none |

Where the key sector goes:

| place | for | against |
|---|---|---|
| **0xBF000, next to the settings (recommended)** | erased on the factory board and in every board state so far; no Silma image, no reference-build restore (0x00000-0x87FFF) and no older bench writer copy writes there; 0xBB000-0xBFFFF becomes one board-data zone (settings, boot record, keys) that no code or staging range touches; staging A stays one block | block protect cannot guard it (it is not at either end of the part); its neighbours are the boot record log (two writers) and the start of staging A: an off-by-one-sector fault there reaches it, so the allow lists keep a static assert on it as today on 0x5F000 |
| 0xFF000, the top sector | the only place a 4 KB block protect could guard (SEC 1, TB 0: survey-chip.md, OF-UP-BP) | that protect excludes the bank 0 protect of UP.L.BP (the part has one protected range), so it buys nothing while bank 0 is guarded; staging A shrinks to 252 KB and its end touches the keys (an upload overflow is the nearest fault) |
| inside bank 0 (0x0F000) | guarded together with the loader by the one bank 0 block protect | every path B write of bank 0 (every bench restore today) must skip it; a writer copy with the old map erases the keys; every L0 image (silma_home, reference build) uses that sector for code |

| key | rule | reason |
|---|---|---|
| UP.L1B.KEYS | In L1b the board's key sector is 0xBF000; the board flash map names it (protect row, reason hdcp_key, writer refuse), and every allow list, the HDCP loader of the image (`build/board/pcb800869/hdcp_cfg.h`, generated from the map) and the bench writer take it from there | one source for the key place |
| UP.L1B.ORDER | An L1b loader or image is written to a board only after the key move stage put the keys at 0xBF000 (`keys.md` KM.DONE); an L0 image (any image linked for bank 0 home, reference build included) only after the key move back to 0x5F000 | an L1b install writes 0x5F000 (bank 5 code); an L0 image reads the keys at 0x5F000 |
| UP.L1B.GUARD | Before the installer erases the sector 0x5F000 it checks on the chip that 0xBF000 holds a key sector (the KSV at its block offset has 20 ones of 40 bits, `keys.md` KM.VALID) and that the two sectors differ, or that 0x5F000 reads erased; otherwise it installs nothing and the loader goes to RECOVER. Nothing of either sector leaves the chip | a loader that reached a board before the key move must not erase the only copy of the keys |
| UP.L1B.GUARD1 | The check is `upd_keys_guard()` of the update core (`lib/upd_flash.c`): `upd_install()` runs it before it writes anything, and `upd_erase()` again in front of the installer's erase of 0x5F000. It reads both places one byte at a time through the platform primitive `upd_fl_key_byte()` (the one read of the key sector a loader driver serves; its plain read keeps refusing it), stops at the first difference once 0x5F000 holds data, and clears the byte it read. A refusal is E_UPD_KEYS: the INSTALL counts as BAD, the fallback's INSTALL is refused the same way, and the loader starts the live slot only if it still holds a whole image (nothing was written), else RECOVER | one check for the loader and the host tests (`test_upd` t_keys / t_keys_unmoved, `test_silma_update` boards carry a made-up key sector; the emu2 run of the SDCC build: install and fallback over 0x5F000, a board whose keys are not moved) |
| UP.L1B.TABLE | The places of the update are the rows `l1b` of `spec/flash/places_1mb.tsv`, on this board: the live slot 0x10000-0x8FFFF (banks 1-8 whole), `keys_start` 0xBF000 (in no list), `old_keys_start` 0x5F000 (a live slot sector, UP.L1B.GUARD), `ksv_at` / `ksv_len` / `ksv_ones` of the key guard. `tests/host/test_update_layout.py` checks it against the L1b map, the key line of the board's file and `build/board/pcb800869/hdcp_cfg.h`; `tools/fwpkg.py` and the core take every value from them (`tools/board_spec.py` update_layout) | the update core runs only in layout L1b (the loader of bank 0) |
| UP.L1B.MAP | The bank move adds one to every bank (0:1, 1:2, ..., 6:7); bank 8 is for growth: code bank 7 (docs/banking.md "Bank 7"; the image's updater since 2026-12-20, in both layouts the audio code since 2026-12-22) | no short bank: the reorder of L1 (`package.md`) goes away |

Decision D16 (the recommendation; the bench key move K1 stays a user step): **L1b with the
key sector at 0xBF000.** The live slot gets its whole bank 5 back (+4 KB code area,
no reorder in the relink), the installer allow list is one range, and the keys sit where no image, restore or old
writer copy has ever written. Cost: the key move stage (`keys.md`) with its emu2 proof before the bench, and the
bench tooling learns the key place of the board (the rest image becomes an L1b image; the reference build fallback first moves
the keys back).

## The RTD2556T board (rtd2556t_97)

The same layout from bank 0 to the end of staging slot B, with two differences (the second rows of `spec/flash/places_1mb.tsv`, `keys of the board = none`):

| key | rule | reason |
|---|---|---|
| UP.L.TLOG | The boot record log is at 0xFC000-0xFDFFF, behind staging slot A, which is 240 KB there (0xC0000-0xFBFFF). 0xBB000-0xBCFFF hold the data of the board's own firmware, 0xBD000 / 0xBE000 our settings; 0xBF000 and 0xFE000-0xFFFFF stay free, the last two for a calibration table as on the first board | 0xBD000, the log of the first board, was taken for the settings before an update was planned, and settings that move would be lost. The package limit does not change: slot B is the smaller one on both boards (UP.L.SIZE) |
| UP.L.NOKEY | This flash holds no key to keep (`keys of the board = none` in its file), so the layout has no key places, the installer erases 0x5F000 like any other live sector and the build has no key guard: `lib/upd_keys.c` is empty, `upd_fl_key_byte()` does not exist, and there is no key move. One flash map serves both layouts (`tools/board_spec.py`) | a guard without a key would refuse every install (UP.L1B.GUARD) |
| UP.L.TEMPTY | Every range of the update but the live slot's banks 1-7 was blank on the board as it came (0x80000-0xBAFFF, 0xBF000-0xFFFFF) | the staging slots and the log start empty without an erase |
| UP.L.TBOOT | The chip starts without a boot marker (`spec/chip/rl6432/boot.tsv`), so `tools/ldr_pack.py` writes none; the marker sector stays free in the loader all the same. The write that puts the loader on the board writes sector 0x00000 last | a cut before it leaves the jump of the image that was there, or an erased vector: the programming slave answers in both cases |
| UP.L.TBP | The write window of the loader is SR1 24 / SR2 00 (bank 0 alone protected), the closed state BC / 00, the status the board came with. /WP is P7.1, an input outside the window (`chip/rl6432/flash_pin.h`) | the same flash part as the first board; that this part's TB bit is taken with 24h is shown there, not here: BC / 00 was back after two installs in a row, the state inside the window was not read |
| UP.L.TSTATE | The image's updater keeps its state (the log's records and the session, 96 B each) at XDATA 0xDF00-0xDFBF (`state_at`, `kernel/upd_state_abs.s`), below the linker's window. Nothing clears it at boot: `svc_upd_start()` closes the session and the first ticks read the log. The loader has its own copy in its own window | the window of the RL6432 has no room for it: a release image was 72 B over, a DEBUG image 139 B |
| UP.L.TPACK | `make trial LAYOUT=l1b` packs this layout for the emulator, with the loader as bank 0 and the update package beside it; `make trial-board LAYOUT=l1b` makes the files for the first write: loader, live slot, staging slots and log (these blank), no free sector, the image header 0x17000 and then 0x00000 last. The writer knows the board by 0xBB000-0xBCFFF, which nothing of ours writes | an install erases every sector of a bank (UP.B.INST), so a sector kept free would lose what the board's own firmware has there and the way back would miss it; a blank log lets no old record meet a new image; a cut leaves no header over a mixed image |

The loader's start code takes the pins of the board from `build/board/<board>/crt0_pins.s`, as `kernel/crt0.s` does; on this board
it writes none. On emu2 (2026-12-26, bench log ddc-bridge-2026-12-14 (private log, t-board/loader)) the loader starts a stub image,
installs a package with banks 5 and 8, falls back, comes through power cuts, and writes no register against the board's
never-write table. On the board (2026-12-27): first write over a layout L0 image, updates over DDC/CI, the
fallback after three unconfirmed starts, a broken upload taken up again. No power cut was tried there.

## The relink (build knob LAYOUT=l1b)

`make LAYOUT=l1b` links the image for layout L1b; `LAYOUT=l0` (the default) is every image so far and stays byte
for byte as before (only the build id differs). Built 2026-12-17: the link (relink stage 1), then the packing and the
post-pack gates (relink-pack: `make LAYOUT=l1b` builds, gates and packs the release image whole; code bank 6 of M3
lies in bank 7, 0x78000).

| key | rule | reason |
|---|---|---|
| UP.R.LINK | The main area stays linked at 0x0080-0x6FFF (it is the common area of every bank); HICODE is linked at 0x18000 and code bank N at bank N + 1, every bank to 0xFDFF | four HICODE modules hold BANKED functions: a banked call carries its target's address >> 16 as the bank, which at 0x8000 would be 0, the loader |
| UP.R.LOW | In the L1b images with the USB-C input (DP, release and DEBUG) the code banks 1-7 begin at 0x7000, not at 0x8000: 4 KB more each. The home bank keeps its image header there and HICODE at 0x8000. Every other image is linked as before | these images had 0.1 to 4.8 KB free in a bank and the updater needs 12.9 KB (2026-12-30, BL-663); the live slot cannot grow by a bank, as a package of nine would not fit a staging slot. That sector was 0xFF in every bank but the home bank, and the core sees the bank from 0x7000 up as well |
| UP.R.CRT0 | In L1b crt0 writes the home bank into FFFF (the loader mapped it already) and sets the bank shadow `k_pbank` to it after clearing the linker XRAM; the image holds the hand-over bytes at 0x0078 (UP.B.HAND). The assembler takes HOME_BANK from the build's `gen/layout.inc` | crt0's bank 0 write of L0 would map the loader under the running image; a banked return to home code restores the shadow |
| UP.R.CALL0 | In L1b the trampoline (`kernel/bankcall.s`, `.if HOME_BANK`) maps the home bank for a banked call whose bank byte is 0. That is the call of a BANKED function of the main area (linked below 0x8000, so address >> 16 = 0) or a pointer to one; the release image has one (`edptx_training_begin`, called from code bank 5). `gate_xbank.py` rule X8 fails an l1b link with such a function when the trampoline lacks the mapping; L0 links assemble without it (byte for byte as before) | bank 0 is the loader in L1b: emu2 2026-12-18 (emu-l1b-boot) showed the call at the first eDP training mapping the loader under the running image, which started the image again every 0.74 s and never lit the panel; the relink had moved HICODE for this reason (UP.R.LINK) but not the main area's banked functions |
| UP.R.EMU2 | Proof on emu2 (M1 board with an HDMI source, the MCU flash controller model, a made-up key sector at 0xBF000): the real loader and the real L1b release image boot from the factory state (one hand-over, LIT, first lock, the HDCP block read at 0xBFBD8 and none at the old place, keys armed, the loader writes nothing) and restore an erased live slot from staging A (the fallback install, then the same boot; flash at the hand-over equal to the host build of the core; power cuts in the restore finish on the next power-on) | the layout, the loader and the image checked together before any board runs them |
| UP.R.KEYS | The L1b build reads the HDCP key block in the key sector of the L1b flash map (`keys` of `spec/flash/places_1mb.tsv`, `hdcp_cfg.h` under SILMA_LAYOUT_L1B) | UP.L1B.KEYS |
| UP.R.PACK | The packer of an L1b image (`tools/pack.py --layout l1b`) writes no boot marker into the image (bank 0 is the loader's), joins the main area and HICODE into the home bank file, writes the image header (`package.md`, every code area to 0xFDFF, as L1b banks are whole, and from 0x8000, or from 0x7000 where a bank has code there: UP.R.LOW) at 0x7000 of the home bank, and, given the loader binary (`make LAYOUT=l1b LOADER_BIN=...`), adds it as bank 0 with its marker and hand-over bytes checked, so the outputs flash by path B like any image (BM5 write order, marker in the loader) | a live slot without a valid header is never started (UP.B.DEC "plain") |
| UP.R.ORDER | The write plan of an L1b image erases the header sector 0x17000 first and writes it last of the image (with a loader: before the loader's marker sector) | a cut during the write leaves no valid header over a mixed image: the loader starts nothing and the ISP slave answers |
| UP.R.ID | The header the packer writes equals the one `tools/fwpkg.py` makes from the same bank files (tests/host/test_pack_l1b.py) | the installer writes the package's header into the live slot: an image written by the ISP tool and the same image installed from a package have one image id |
| UP.R.GATE | `gate_bootmark.py --layout l1b` checks the L1b outputs (B11 header, B12 hand-over, banks 1-7, the header sector order), `gate_hdcpguard.py --layout l1b` the key range of the L1b map. The link gates gate_xbank, gate_image and gate_memory read an l1b link on its L0 addresses (`tools/gates/layout_view.py`: code at 0x18000 and up one bank down), so the L0 rules and budgets apply, but for what only this layout has (`[areas_l1b]` and `[code_l1b]` of budget.toml): bank 5 is whole, and code banks begin at 0x7000 (UP.R.LOW); imgcheck expects crt0's home bank write (`74 01` for `e4`). The Makefile passes LAYOUT to run_gates.sh and the post-pack gates | the L0 checks (marker in the image's bank 0, HICODE at 0x8000, bank 5 short) would refuse every L1b image |
