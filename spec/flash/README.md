# Flash engine: the MCU's own reads, programs and erases of the SPI flash (milestone M3)

One small engine (`ip/flash`) does every flash write of the firmware: the settings log now (`spec/settings/`) and the
firmware-assisted updater later (BL-107, path A of the flash tool design). It knows nothing of settings: it takes an
address and bytes, and refuses every address outside the allow list the build gives it (rule FL.ALLOW). Register
names are the functional names of `chip/rl6492/regs.tsv` (MCU_FLASH_*); the sectors and the write window come
from `build/board/<board>/flash_layout.h` ("Places" below). The facts below name the PCB800869
unless they say otherwise.

## Controller facts

| item | fact |
|---|---|
| common instruction | FF60 bits 7:5 type (001 write the opcode only, 010 opcode then read, 011 WREN pre-opcode + opcode + bytes, 100 EWSR pre-opcode + opcode + bytes, 101 erase: opcode + address), bits 4:3 bytes sent from FF64-FF66 after the opcode, bits 2:1 bytes read into FF67-FF69, bit 0 go (clears itself when done); FF61 opcode; FF62 WREN opcode (reset 06h), FF63 EWSR opcode (reset 50h) |
| page program (ISP engine) | FF6D program opcode (02h), FF64-FF66 start address, FF71 length - 1, data to FF70 (the page buffer), then FF6F bit 5 (start). **Host (ISP mode) only**: FF6F bit 7 gates the 8051 clock and the engine is made for that mode. The firmware never writes FF6F, FF70 or FF71 (rule FL.PORT) |
| port program | FF7C bit 0 on (bit 1 address auto-increment, kept on), FF78-FF7A the flash address, then each write to FF7B programs that byte at the port address and moves the address on. The controller sends FF6D (02h) with the address and the byte, and first a pre-opcode: from FF63 while FF60's type field is 100, so FF63 = 06h (WREN) around the writes and 50h again after. The stock firmware programs only this way (one address set-up per page, then the bytes) and never references FF62, FF6F, FF70 or FF71 |
| read port | FF78-FF7A 24-bit flash address, FF7B data (each read returns the next byte) |
| status | RDSR 05h (SR1: bit 0 WIP, bit 1 WEL), 35h (SR2) by common instruction type 010, one byte read |
| volatile status write | type 100 with FF63 = 50h, opcode 01h, two bytes SR1 SR2: changes only the volatile copy; power-up loads the non-volatile copy again |
| status protection | the board's non-volatile SR1/SR2 = FC/18: every block protected, SRP0 = 1, so a status write needs /WP high |
| /WP | pin 29, FE02 bit 0 (pin function 0x1012 = 0x01 push-pull from M0); each chip's `flash_pin.h` drives the pin of `hw/boards/<board>.conf` |
| /WP and status of the RTD2556T board | P7.1: level FE19 bit 0, function 0x1029, an output only inside the write window; let go, the board holds it low. SR1 / SR2 as the board came: BC/00, every block protected, SRP0 = 1 |
| block protection | SR1 bit 6 SEC, bit 5 TB, bits 4:2 BP2-BP0, SR2 bit 6 CMP. SEC = 0, TB = 1: BP 001 / 010 / 011 / 100 protect the lowest 64 / 128 / 256 / 512 KB, TB = 0 the highest; BP 000 nothing, 101 and 11x all; SEC = 1 counts in 4 KB sectors (4-32 KB); CMP = 1 protects the rest instead. An erase or program that touches a protected byte is ignored |
| 4 KB erase | 20h + 3 address bytes (type 101); about 128 ms per sector through the ISP slave including its polls |
| page program time | about 2.5 ms for 256 bytes through the ISP slave |

## Places

| file | what it says |
|---|---|
| `hw/boards/<board>.conf` | the board: size and ID (`flash`), the status bytes the part had when the board came (`flash status`), what must stay (`[protected flash]`) |
| `places_1mb.tsv` | the project: which places Silma uses in a flash of 1 MB, for every board with one. A flash of another size gets a table of its own |
| `protect.tsv` | the parts Silma writes, by their ID: which map their protection bits have, which status write they take, their longest erase, and whether a board has tried them (FL.PARTS) |
| `write.tsv` | the project: how the parts of a map are written (windows, length of a piece) |
| `spec/hdcp/block.tsv`, `spec/update/ids.tsv` | the form of a key block; the numbers of boards and chips in an update |

A name in `places_1mb.tsv` may have several rows. Of these the first one counts that is free on the board: nothing of `[protected flash]`
and no place of the rows above lies in it. So the RTD2556T board, whose factory firmware keeps data at 0xBB000, has its settings at 0xBD000.
A place that the board calls `settings N` or `calibration N` is Silma's own, when it is the very sector of a row.
A saved setting is lost when its sector moves: a row that a board uses is never changed, and no row is put above it that is free there.

`tools/board_spec.py` puts them together for every tool (packer, gates, installer, update), and `tools/gen_flash.py` for the
firmware: `flash_layout.h`, `upd_layout.h` and `hdcp_cfg.h` of the board. It refuses a write window that leaves the image or the keys open.
`python3 tools/board_spec.py places BOARD --layout l1b` prints what a board gets.

## Flash parts

`parts.tsv` has one row per SPI flash part: every SPI part of flashrom's list at one pinned commit, and the parts that list
lacks. A board can come with another part than the first one did, so a tool that meets an ID it does not know looks it up
here. The table names facts of parts. It gives nobody the right to write: a board's file (`flash` in `hw/boards/<board>.conf`)
names the part that board has. What Silma writes is a smaller list, `protect.tsv`: an image made for one of its parts is taken by
every other one with the same protection map (FL.PARTS), and a tool refuses every other ID.

`tools/gen_flash_parts.py` makes the file; its data is GPL-2.0-or-later as flashrom's part list is, and the file's first
lines name flashrom's authors. Of flashrom only files under that licence are read (the part list and the ID header). The
erase commands of the AT45 family stand only in files that are GPL-2.0-only, so those cells keep the command's name. Hand-written
beside it: `parts_own.tsv` (parts from their datasheet) and `parts_status.tsv` (second IDs and status bytes).
`tools/gen_flash_parts.py --find 5E6014` prints a part.

| column | content |
|---|---|
| `origin` | `flashrom` or `silma` (from the hand-written tables; vendor and name `-` = only the ID and the status bytes are known) |
| `vendor`, `name` | as the list or the datasheet names them; several parts can share one ID |
| `id_op`, `id` | the command that reads the ID (9F, 90, AB; `AT25F`, `ST95` = a command of that family; `-` = no ID) and its answer in the order it comes; `..` = one byte that is not looked at |
| `id2` | a second ID read, `command:answer`; several, split by a bar, tell parts with one `id` apart |
| `size_kb`, `page` | size in KB, page of a program in bytes |
| `erase` | erase commands with their block size: `20:4K` = opcode 20h, 4 KB; `C7:chip`; `D8:2x8K+1x16K` = blocks from address 0 up |
| `sr_we` | the command before a status write: 06, 50, `06/50` = either |
| `sr_write` | forms of the status write: `01` one byte, `01x2` / `01x3` two or three bytes, `31` register 2, `11` register 3 |
| `sr_bits` | place of the protection bits, `register.bit` (S = security, C = configuration register; `otp` = can be set once) |
| `mv` | supply range in mV |
| `features` | flashrom's feature names; `SR_VOLATILE_50`: 50h before a status write changes only the volatile copy |
| `sr1_open`, `sr1_lock` | status register 1 with the part writable / protected as the factory firmware writes it; several values belong to the several `id2` |

## The target proof

The name of a board on a command line proves nothing. Before its first write enable a flash tool reads who is there and compares
it with the image's `manifest.json`, whose `target` `tools/pack.py` writes. `tools/target_id.py` holds the comparison; it touches
no bus. The reads are the flash part's ID and the registers of `target.tsv`, through the programming slave. Nothing is written
but the slave's own address and page registers, and the page is put back.

| item | what is compared | unknown when |
|---|---|---|
| flash | the part's ID with the ID of the board's flash map | no answer (`000000`, `FFFFFF`) |
| chip | the identity registers P00.00 and P00.0F | all read 00, as a page without power does (the RL6492 answers in power saving too) |
| board | pin functions that every firmware of the board sets alike | all read as after a reset: no firmware ran |
| key place | the address where the tool's record says the HDCP key lies, with the `hdcp_key` range of the image's map | there is no record |
| content | the image in bank 0, known by the check sums of its sectors | no known image has them |

A difference or an unknown item stops the write, and the refusal names the item, what the image is for and what was found.
A tool may report an unknown content and go on, because a board after a cut write holds no known image and needs the write most.
The key place is an address: what is stored there is never read for this. A board without `board` rows in `target.tsv` cannot
be told from another board of the same chip, so its item is unknown until somebody has read its pins. Both boards of today have rows. The rows
of the RTD2556T board hold with a picture, with the panel off and in power saving, under Silma and under its first firmware;
its write protection is no row, because Silma drives that pin only round a flash write.

## Reading a device

`tools/device_read.py` describes a running device without changing it: the chip, every pin, the link to the panel, how the HDMI input is wired, and which board it is.
The device keeps the firmware it has, Silma or the one it came with. `device_read.tsv` lists what is read of each chip; the chip is
known by its rows in `target.tsv`. The tool that owns the cable halts the MCU with the programming slave, gives the reader a way to read
and write one byte of that slave, and restarts the MCU afterwards. One read takes well under a second.

What is written: the slave's own address and page registers, and FE60 / FE61, which choose whether a pin register shows the pin or the
output latch. All are put back. The latch is needed: an open drain output that is let go can read 0, as the backlight pin of the
PCB800869 does, so its level alone does not tell whether the firmware holds it.

| part | what it gives |
|---|---|
| pins | function, level and latch of every pin |
| link, timing | lanes, their order and polarity, speed, spread, drive, pre-emphasis, and the timing sent to the panel. Read only while the transmitter's clock runs, so only with a picture |
| two reads | one with a picture, one after the source was switched off: the outputs that change are the panel supply, the backlight, a light |

A board is recognised by the pins of its file `hw/boards/<board>.conf`: every output of the file has the function the file gives it, and
the outputs with a known job are held as that job needs (panel supply and backlight on with a picture and off without one). One
difference and the board is not recognised; the tool then says what did not fit. A write protection pin that is an input says nothing:
a firmware may drive it only round a flash write, as Silma does on the RTD2556T board. An image that keeps the backlight off is
not recognised with a picture, for its backlight pin does not do its job.

## Rules

| key | rule | reason |
|---|---|---|
| FL.ALLOW | Every erase, program and read address range is checked against the build's allow list (the board table's rows with `write = settings`, then those with `write = calib`: the two sectors of the calibration table; in layout L1b builds the update scope while the updater sets it, FL.UPD) before any register write of the operation; a range that is not inside one allowed sector returns E_ARG and sends nothing (a refused read gives erased bytes). The HDCP key sector and every code sector are outside the list by construction, so the engine never reads the key sector (spec/hdcp/README.md S5; gate_hdcpguard K5 row in tools/gates/hdcpguard.allow) | E3.1; the never-write rule of `image.md` |
| FL.UPD | Builds with the image's updater only (`SILMA_UPD`: layout L1b release and DEBUG; `flash_scope()`): while the image's updater (`svc/svc_upd.c`, `spec/update/protocol.md` UP.T.IMAGE) sets the update scope, the allow list is the staging slots and the boot record log of the board's update layout (`build/board/<board>/upd_layout.h`; the updater's list UP.L.ALLOW), and for reads also the live image header's sector (0x17000), which is never erased or programmed; the settings sectors are outside that scope. The updater sets it around each of its calls and clears it before it returns, in the same main-context pass, so the settings service always sees the settings list. Static asserts in `ip/flash/flash.c` keep both key places (0x5F000, 0xBF000), every settings sector, bank 0 and the live slot (banks 1-8) out of the scope, so the engine still never reads or writes a key place (S5, K5) | the user's update path writes the staging slots; one flash engine, one register order (no second flash path); layout L0 builds compile no part of it |
| FL.WINDOW | A write window opens with /WP high, then the volatile status write of `unlock_sr1`, and closes with the volatile status write of `lock_sr1` (the board's `flash status`), WRDI (04h) and /WP low, on every path, the error paths included. No non-volatile status write ever (no WREN before 01h) | BLD.FLASH (no non-volatile status write on a save); a power cut inside the window reloads the protected non-volatile copy. A reset of the MCU alone inside it does not: the open status stays until the next window closes, /WP is let go, and the lower half stays protected |
| FL.PARTS | Silma writes the parts of `protect.tsv` and no other one. A row comes from the data sheet of the part: the protection map, the status write after 50h, the longest erase. An image names in its manifest (`flash.parts`) every part it can write: those with the map of the board's own part, at least as large, with an erase of 500 ms at most. `./silma` compares the ID of the device with that list and refuses the rest with the reason. The firmware does not look at the ID: FL.SR2 shows it whether the part did what was asked. `tried` = `no`: no board has shown it, and `./silma` says so before it asks for the word `write`. Only 5E6014 has been on a board | most parts of 8 Mbit share one map, so one image serves them; a part without the volatile write (Macronix, Eon, Boya) would wear its lasting bits with every save, and a cut in such a write could leave it locked |
| FL.SR2 | Status 2 is never a constant: the firmware reads it (35h; a read that did not finish ends the write) and sends it back with CMP = 0 alone changed, when a window opens and when it closes. The bits LB1-LB3 (5-3) can be set once and for good, and QE may be how the chip reads its code. Then status 1 must read back as written, and status 2 too, else nothing is erased. When status 1 did not change, the same is tried once with status 1 alone (01h and one byte): such a part ignores the longer write. It is no first choice, since others clear CMP, QE and SRP1 with it | the value 18h of the first board, which images before 2027-01-01 wrote as a constant, is a set of one-time bits |
| FL.HALF | The window's unlock status of the image leaves the lower half of 1 MB protected: `unlock_sr1` = 30h with CMP = 0, so 0x00000-0x7FFFF (code banks 0-7, the key place 0x5F000, the L1b live slot) refuses every erase and program while a window is open; everything the image writes lies above it (settings and calibration sectors, staging slots, boot record log). `tools/gen_settings.py` works the protected end out of the status value (`FLASH_GUARD_END`) and refuses a board table whose code or key region is outside it or whose settings sector is inside; static asserts in `ip/flash/flash.c` do the same for the update scope. The loader writes the lower half: its window (`loader_unlock_sr1` = 24h) leaves bank 0 alone protected, and it locks the whole part at every boot (`spec/update/layout.md` UP.L.BP). The key move tool programs its progress sector in bank 0, so it keeps the full unlock (`keymove_unlock_sr1` = 00h). Not covered: a key place at 0xBF000 (layout L1b) and code bank 8 of the live slot lie in the upper half; there only FL.ALLOW holds | a fault in the engine or in its caller cannot damage code or keys: the flash itself is the second lock behind FL.ALLOW |
| FL.WEL | Before each erase a WREN (06h, type 001); a program gets its WREN from the controller. After a failed or refused step the window closes with WRDI | never leave the write-enable latch set |
| FL.VERIFY | Every program and erase is read back through the read port and compared (erase: all 0xFF over the sector) | a silent failure (protected block, worn cell) is an error, never a stored setting |
| FL.PIECE | A program is at most `FLASH_PIECE_BYTES` bytes and never crosses a 256-byte page. Each port byte is its own stall (FL.STALL), so the settings service programs its pieces one byte per step, each byte after its own PWM quiet check | BLD.FLASH: one stall must fit inside the longer phase of the backlight PWM (FL.STALL); a port piece of 8 bytes (about 8 x 30 us) would not fit at mid duty of the 1815 Hz PWM |
| FL.STALL | While the controller works for the MCU (a common instruction, an erase, a port program byte) the 8051 stands still, interrupts included, until the flash is idle again: no poll is needed for the CPU to go on, the go bit and WIP are read only as a check. A port program byte stalls about one byte program (typical 30 us; each FF7B write is its own program); an erase stalls for the whole erase (~45-300 ms) | (FFEE bit 6, set by M0: the other blocks go on during an 8051 stall for a flash access; FFEA bit 5: the watchdog counter stops for such a stop only when set, Silma leaves it 0); m3-3q 2026-12-16 (the MCU came through its sector erase of A and the 4096-byte read-back after it); the emu2 flash model stalls the CPU this way. bl-188 2026-12-23 (run 20261223T215418-silma_bl188_flash-hw): a sector erase held the firmware's millisecond clock back by 72 ms against the host's clock; a port byte costs about 4 us more than one the flash refuses (OF-FL-PORT) |
| FL.PORT | The firmware programs only through the port (Controller facts "port program"): /WP high and the unlock status write (FF60 type 100), FF6D = 02h, FF63 = 06h, FF7C port on, FF78-FF7A the address, the piece's bytes one FF7B write each (inside one page), FF7C port off, FF63 = 50h. It never writes FF6F, FF70 or FF71 and never reads FF6F | m3-3q 2026-12-16 (run 20261216T135029-silma_m3_b32_powercut-hw): the ISP engine (FF6F bit 5) started from the running MCU wrote no byte and stopped the MCU: SR1 still unlocked and /WP high 3 s later (the window never closed), FF71 = 07 (the firmware's 8-byte piece), 0x35 silent, the ISP's CRC self-test failing until the ISP restarted the MCU; (stock firmware and reference build program through FF7B, Controller facts) |
| FL.BP.READ | DEBUG builds read SR1 (05h) and SR2 (35h) once, when the bench's read arm is taken (settings hook DB65, rule SL.ARM of `spec/settings/README.md`), before any write window of that boot, and export them in the settings hook block (DB63 / DB64, "Power-cut hook"); FF = the instruction did not finish, 00 = not armed yet. Expected on this board: FC / 18 (status protection row). m3-3g 2026-12-16 (run 20261216T002558-silma_m3_arm-hw, read-arm step 1 alone): read FC / 18 = FLASH_LOCK_SR1 and the status 2 of the board, 0x35 answered 4 s and 11 s later, no reset. m3-3i 2026-12-16 (run 20261216T055546-silma_m3_arm-hw): SR1 reads FC on the first boot after the ISP flash but 00 on a boot after a plug cut (SR2 18 both): FC is the writer's volatile lock, the board powers up with SR1 00 (belief; DB63 is read at every arm, so a test compares it with the boot cause). No common instruction runs at boot before the arm | OF-FL-BP and OF-FL-PROG: the first proof that the running MCU's common instruction reads the status, and the protection the board powered up with, read without the ISP. At the arm, not at boot: m3-3 2026-12-15, the first M3 debug image read the status and erased sector A at boot and the board went silent on 0x35; armed, 0x35 is proven alive before the first common instruction |
| FL.CODE | The engine's code is one block that starts at the module's first global function: ip/flash/flash.c defines its static helpers after its global functions, so the link map's global symbols of module `flash` bound the code of every flash register write. The emulator's never-write rule R1.FLASH (`never_write.tsv`, "engine module flash") and its static flash-op scan allow FF60-FF6F / port writes only from that block, in a code bank, never bank 0 or the common area (m3-red2) | the map lists globals only: helpers before the first global would lie outside every known range and fail the checks |
| FL.DOG | An erase starts right after a watchdog kick and the stall (at most 450 ms, the longest maximum among the parts of an image; `protect.tsv` allows 500) stays below the 586 ms warning threshold (`watchdog.md`) | an erase must never end in the crash path |

## The flash tool of a computer

`tools/silmalib/flash.py` writes the flash of a device over the programming slave (I2C 0x4A) of the display cable; the commands of
`./silma` (`tools/silmalib/device.py`) use it. The rules are those of the bench's flash writer, which has written every image since M0. An
install and a restore on the PCB800869 ended whole.

| key | rule |
|---|---|
| FT.ORDER | The boot marker goes first: its sector is written without the marker. Then every other sector that differs, then a check of the whole flash. The marker comes last, as a program without an erase. So a cut at any moment leaves a flash the chip does not start, and the slave answers all the same |
| FT.NEVER | The plan of a write names the ranges that must not change (the keys, and for an image the settings). A plan that would change one is refused before anything is sent. A copy that is put back gets the keys the device holds. Only the tool of `spec/update/keys.md` moves them, inside the device (KM.PC*) |
| FT.TARGET | Chip, flash ID and board are compared first; an image fits every part its manifest names (FL.PARTS), a copy only the part it came from. A device that cannot say its board after a cut write: the person types the text printed on it |
| FT.SR | Only the volatile copy of the status registers is written (50h first), and only the bits that protect something change: the one-time bits keep their value. The next power-up brings the lasting protection back whatever happened |
| FT.TRIAL | Before the first erase the part must take the status of the image's own window (30h) and show it, and then the open status. A part without the volatile write is found here, also one that came unprotected: it would take the image and then never save a setting. A part that ignores the two bytes gets status 1 alone (FL.SR2) |
| FT.PROOF | The address and command registers must first prove that they show what was written. Then no erase and no page gets its go bit unless its address and command were seen there |
| FT.WEL | A write enable that nothing used up is taken back at once: with it a disturbed status read could become a lasting status write |
| FT.READ | Every sector is read back and compared byte for byte; one that differs is erased and written again, five times at most |
| FT.WHOLE | At the end every sector of the flash is checked, those that were not written too, so an erase at a wrong place is found before the marker is set |
| FT.CRC | The chip's own check of a flash range: start in FF64-FF66, last byte in FF72-FF74, FF6F bit 2 starts, bit 1 = done, result in FF75: CRC-8, polynomial 07h, start value 0. Trusted only after it was right on eight ranges with data; else the sectors are read |
| FT.HELD | With the MCU running the slave answers every read with the last byte that was read in the halt, so the last read of a halt is a register with bit 7 clear |
| FT.GAP | At least 15 ms without traffic between a transfer to the firmware's own slaves (0x35, 0x37) and the halt; the tool waits 20 ms |
| FT.PORT | The index of the register port (F4) counts up after each access to its data (F5), a read too, so it is set before every access. A register that was written is read back |
| FT.SHORT | A page goes over in one write. After a sector that reads back wrong the pieces have three bytes: some computers repeat or tear long writes on the display bus |
| FT.OWN | The tool never sends anything to an output of the computer's own panel (eDP, LVDS, DSI): a panel's own chip may answer at the same address |
| FT.USBC | Over the USB-C cable the same writer runs (below). Refused there before anything is written: what needs a program that stands alone in bank 0, so an install or a restore that may have to move the keys, and the learner |
| FT.USBLINK | The end of a halt over USB-C: its answer may be lost and is not asked for again. The device is back when 0x50 gives a good EDID; then 3 s more before the next halt, since the firmware makes the link then. A restart that did not arrive leaves the MCU standing (FF6F bit 7 still answers): it is sent again, three times at most |
| FT.USBPIC | An install or a restore over USB-C does not start while the computer sends a picture to that output (Linux: `enabled` of the output): the person switches that screen off first |
| FT.USBCUT | A write over USB-C that fails begins again from what the flash holds then, three whole writes at most, with the MCU standing all the time. After the last one the MCU is left standing: that way 0x4A still answers on this cable and the same command can go on. A look at a device that stands without a boot marker does not let it go either. When nothing answers any more the person is sent to the HDMI cable |
| FT.USBAWAKE | During a write over USB-C the computer is kept from sleeping (systemd-inhibit); when that is refused the person is told. Before the word `write` the person is told that a cut write can be finished over HDMI only, and whether the new firmware has the USB-C input |
| FT.CHIP | A chip without a boot marker (RL6432) is refused: the order that protects it is another one |

### Over the USB-C cable

An RTD2556VD board with a Silma that has the DP receiver, a laptop as the source (the reads and the halt, the writes):

| fact | what follows |
|---|---|
| 0x4A answers over the AUX channel by the chip itself (FF20 bit 3, `spec/chip/rl6492/never_write.tsv` R1.ISP.DDC0), with a running MCU and in the halt, also with the laptop's picture on. A halt of five minutes held: 475 looks, two a second, all answered, the USB-C contract and DPCD unchanged | the same registers and the same code as over HDMI |
| 64 KB take 6.3 s (10 KB/s), one access to a register 3 ms, the chip's own check of a sector 25 ms; none of some 10 000 transfers was lost | a copy of the whole flash, read twice, takes about 3.5 minutes |
| A sector erased, programmed and read back takes 1.8 s; 119 of them in one halt, no page and no erase had to be done again. An install with its copy before took 440 and 460 s, a restore 334 s | "up to 8 minutes" holds here too |
| The restart takes the link away before its own write is answered: the host sees a time-out, then "no such device". 0x4A and the EDID are back after 0.8 s | no answer to the restart is no fault; the proof is that the EDID is good again |
| In the halt 0x50 gives one and the same byte for the whole EDID, another one in each halt. Native DPCD reads stay right | nobody reads the EDID in the halt; it tells the halt from a running firmware |
| 0x35 is served on HDMI only | the build id cannot be asked over USB-C. After a write whose every piece was read back a good EDID is the proof that the new firmware runs: only a running one gives it. 0x37 is no proof, a DEBUG image leaves it silent (`spec/ddcci/README.md`, row "when on") |
| A laptop that keeps its picture on through the restart does not see the board again (Linux i915: the port stays "disconnected", two of two) until that output is switched off and on; without a picture it is back by itself, three of three | the picture of that computer goes off before the halt. A desktop switches the output off by itself (belief) |

The board has no hot plug line and no port controller on this port: the USB PD messages, the alternate mode and the hot plug message are the
firmware's work (`spec/board/pcb800869.md` "USB-C DP input"). A chip without a running firmware that does this has no AUX channel at all. So
(bl-662 for the first line, not tried on a board):

- A write that was cut, by the power, the cable or a restart of the computer, can be finished over HDMI only. One that failed with the cable and the
  power in place can go on (FT.USBCUT): the halt keeps the channel.
- The same after a program that stands alone in bank 0: the key move (`spec/update/keys.md`), the learner, the loader while it installs. A first
  install over the factory firmware moves the keys, so it cannot be done over USB-C with that program.
- An image without the USB-C input can be installed over USB-C once, and not left again.
- With USB-C as the only cable the computer is the board's supply: taking the power away means pulling that cable. With a second supply both have to go.

The factory firmware of the PCB800869 keeps the same path open: FF20 = 1C while it runs, and it leaves PB7.D1 bit 0 (I2C over AUX
answered by the MCU) at 0 as Silma does. So 0x4A should answer over USB-C there too (belief: not tried).

## Open facts

| key | question | test |
|---|---|---|
| OF-FL-STALL | Does the MCU wait (code fetch held) while the flash is busy, or does it fetch garbage? m3-3 2026-12-15: the first erase from the running MCU (SL.FIRST of sector A at boot) left 0x35 silent and the ISP's JEDEC command unfinished: not answered, the step that failed is not known. m3-3c 2026-12-15: the read arm alone (status read, load start, slave 1 on; no erase) already silences 0x35, so the m3-3 run does not answer this question; the erase is tried only after the read steps pass one by one. ANSWERED YES for the erase, m3-3q 2026-12-16 (run 20261216T135029-silma_m3_b32_powercut-hw): the MCU's erase of sector A completed (A all FF) and the MCU ran on: the 4096-byte read-back passed and the next program was set up (OF-FL-PROG). FFEE bit 6 names the stop. Release image too, m3-4d 2026-12-17 (runs 20261217T210525-silma_m1b_gamma_rel-hw and 20261217T211246-silma_home_wake-hw, release build B3DEE454): the first boot found a foreign sector A, erased it and wrote the header (SL.SPARE, no arm in release), and the same runs then passed the picture check and 10 wakes. CLOSED for the erase. The stall of a port program byte stays with OF-FL-PORT | Bench, DEBUG image (rule SL.ARM of `spec/settings/README.md`): boot, 0x35 alive, read arm DB65 = A5 (DB63 / DB64 = FC / 18, 0x35 alive), then write arm DB66 = A5 on a board whose settings sectors hold the factory data: the SL.FIRST erase of sector A runs at the next plan (at most 1 s); 0x35 answers after it, the boot record shows no reset, the ISP crc-map of sector A reads "erased + header". Silent after the arm: power cut (safe boot), the failure is the erase |
| OF-FL-PROG | Does FF6F bit 5 start a page program from the running MCU (outside ISP mode)? ANSWERED NO, m3-3q 2026-12-16 (run 20261216T135029-silma_m3_b32_powercut-hw): after the erase and its read-back the first header piece (8 bytes) was set up (FF71 = 07 read by the ISP 3 s later), no byte reached the flash and the MCU never closed the window (SR1 00, /WP high): the MCU stopped at that program. Replaced by the port program (FL.PORT) | Closed; the port program is OF-FL-PORT |
| OF-FL-PORT | Port program from the running MCU (FL.PORT): does one FF63 = 06h set-up per piece give every FF7B byte its write enable (the stock firmware: one per page; the reference build: one unlock per byte), and how long does one byte stall the MCU (typical 30 us)? ANSWERED YES for the write enable, m3-3s 2026-12-16 (run 20261216T193208-silma_m3_b32_powercut-hw, DEBUG build 35D667F2): the SL.FIRST headers of both sectors and 21 hook saves went in through the port, every piece read back equal, the 24-byte block reloaded after each of 21 plug cuts, 0x35 answering through every save within the share retry (67 retried NACKs in the run, at most 10 in one transfer, the CI windows of the share rule; no bad reply). The release build's header program went in the same way (m3-4d 2026-12-17, OF-FL-STALL). The stall per byte, bl-188 2026-12-23 (run 20261223T215418-silma_bl188_flash-hw, DEBUG measurement build, 2 x 1792 single-byte programs of 00 and A5, every byte read back right): one `flash_program` call of one byte takes at least 60.9 us, the same call refused by the block protection at least 56.9 us, so the program itself adds about 4 us (mean over the run 3 to 4 us, both values alike), not the 30 us of the data sheet. Timer2 is a fair clock for it: over a run with 1792 programs the firmware's clock and the host's agreed within 2 ms, where a clock that stops for 30 us a byte would lose 54 ms. A wait that a refused byte has too is not visible this way; the whole call bounds it. `piece_bytes` and the one byte per step rule stay (they are on the safe side). CLOSED | Bench, DEBUG image with the write split (DB67 of `spec/settings/README.md`): one header piece alone after a proven erase, read back over the ISP (8 known bytes, the rest of the sector FF), 0x35 answering after it; then the whole save. emu2 first (its flash model takes FF7B programs and treats an MCU write of FF6F bit 5 as the bench saw it) |
| OF-FL-BP | Which volatile SR1/SR2 leaves only the upper half writable (protects code and key sectors during the window)? Board table today: full unlock 00/18 (the ISP writer's proven value). m3-3g 2026-12-16 (run 20261216T002558-silma_m3_arm-hw): the first step is answered: the running MCU reads the status (FL.BP.READ): SR1 FC / SR2 18 (the lock row) after the ISP flash, SR1 00 / SR2 18 after a plug cut (m3-3i 2026-12-16): the power-up value is not the lock row. ANSWERED, bl-188 2026-12-23 (run 20261223T215418-silma_bl188_flash-hw): SR1 30 / SR2 18 protects 0x00000-0x7FFFF (rule FL.HALF). 15 status values were written in the window and one byte programmed into settings sector B (0xBC000) under each; taken or refused as the maps say in all 15: taken under 00/18, 30/18, 0C/18, 08/18, 2C/18, 24/18, 50/18 and 10/58, refused under 10/18, 14/18, FC/18, 30/58, 0C/58 and 2C/58. A settings save then went in under 30/18 and was there after a plug cut. No byte was tried in the lower half: that side is the map, with its mirror values seen at 0xBC000. CLOSED | table + LAB: program one byte of 0xFF-preserving data into an unprotected and a protected sector, read back (the status read FL.BP.READ is done: DB63 / DB64 = FC / 18 after the ISP flash, 00 / 18 after a plug cut) |
