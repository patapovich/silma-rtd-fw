# Key move: the HDCP key sector between 0x5F000 and 0xBF000 (layout L1b, decision D16)

Status 2026-12-18: the tool is built (`make keymove`: `loader/km_main.c`, km-up.bin and km-down.bin) and proven on
emu2 with power cuts (below); the bench stages K1 / K2 are user steps (D16 AUTO: L1b taken). The user allowed on 2026-12-17 that the key sector moves when a flash layout needs
it, in a dedicated planned stage: copy to the new place, compare, then erase the old sector; a restore of the
reference build (reference build) puts the keys back at 0x5F000, because reference build reads them there. Layout L1b (`layout.md`)
needs the move. Unchanged: the key bytes never leave the chip (no repository, image, log, emu2 trace, bench result
or chat holds one, nor a CRC of them), the local 1 MB key images stay untouched, eFuse is never programmed.

## Who moves the keys

| key | rule | reason |
|---|---|---|
| KM.TOOL | Only the key move tool moves the keys: a small image of bank 0 alone, built in two variants, UP (0x5F000 -> 0xBF000) and DOWN (0xBF000 -> 0x5F000), written by path B in a stage of its own. No loader, image or bench restore ever writes either key place. `make keymove` links `loader/km_main.c` (its own `ldr_main()`) with the loader's vectors, crt0 and bank 0 flash primitives (`boot.md` UP.B.FLDRV), once per direction (SILMA_KM_UP / SILMA_KM_DOWN), packed by `tools/ldr_pack.py` like the loader (boot marker, hand-over bytes); it runs on the crystal clock | the move is a planned stage, never a side effect of an ordinary run |
| KM.ALLOW | The tool's allow list is three sectors: the destination D, the source S (erase only, once VERIFIED is in P) and its own progress sector P in bank 0 (0x0F000, programmed only, never erased: path B writes it erased with the tool). S and D come from the update table (`UPDL_OLD_KEYS_START`, `UPDL_KEYS_START`); static asserts keep them three distinct sectors and P in bank 0 above the code and the marker sector. The one erase function takes D, or S only while the state is VERIFIED. P is why the tool's write window opens the whole part (`keymove_unlock_sr1`), while the loader's keeps bank 0 protected (`layout.md` UP.L.BP) | the tool cannot reach anything else |
| KM.CHIP | The copy goes one byte at a time from the read port (FF7B read at S + i) into a CPU register and from there into the port program (FF7B write at D + i): no buffer, no XDATA variable; the compare reads both places the same way, the KSV ones come from a nibble table. The tool enables no debug slave and answers nothing about the bytes. The port and program steps are macros (`loader/ldr_fl.h`), so no call falls between the read and the last use of a byte; `tests/host/test_keymove.py` checks the compiler's listing of the byte functions (the byte never in its memory home, XDATA writes only to registers, the offset counters and the function's arguments, no call before the byte is used) | as the HDCP loader's rule S3 (`spec/hdcp/README.md`): no byte is kept anywhere |
| KM.VALID | A place holds a key sector when the KSV at the block offset (`build/board/pcb800869/hdcp_cfg.h`, today 0xBD8) has exactly 20 ones of its 40 bits, counted while the bytes pass (an erased sector has 40) | a public property of every valid KSV; nothing secret is kept or reported |
| KM.KSV | The copy programs the KSV bytes last; a place that reads valid therefore holds a whole sector (or the keys themselves) | a copy cut short never looks like a key sector |
| KM.CODE | 0x5F000 holds code in layout L1b, and five code bytes have 20 ones of 40 about one time in eight; 0xBF000 holds a key sector or nothing (no image writes it). So a valid 0xBF000 is the keys, a valid 0x5F000 may be code | the rules below never erase a valid 0xBF000 that differs from 0x5F000 |

## The move, from the flash alone

The tool runs at every power-on until it is replaced. Each run decides from S, D and its progress records in P; it
keeps no state in RAM between runs, so a power cut anywhere resumes.

| state found | action |
|---|---|
| P holds DONE, D valid | nothing; report DONE (no new record) |
| P holds VERIFIED or DONE, D valid, and S not valid or equal to D (KM.STALE) | erase S unless it reads erased; check it reads erased; program DONE |
| otherwise (no record, or a stale one), S valid, D equals S byte for byte | program VERIFIED, then as above |
| S valid, D valid and different, D = 0xBF000 (UP) | nothing; report BOTH (KM.CODE: S may be code, D is the keys) |
| S valid, D not valid, or D valid and different with D = 0x5F000 (DOWN: D is code) | erase D, copy S to D (KM.KSV), compare the whole sector; equal: program VERIFIED, then as above; differs: erase D again and report FAIL (S untouched, the next run starts clean) |
| S not valid, D valid | nothing; report ALREADY (a move done before, or keys never at S) |
| neither valid | nothing; report LOST: the keys are at neither place (ATTENTION; recovery from the local 1 MB key images is a user step) |

| key | rule | reason |
|---|---|---|
| KM.ORDER | S is erased only after VERIFIED is in P, and VERIFIED is written only after the whole of D compared equal to S | at every moment at least one place holds the whole key sector |
| KM.REC | A progress record is 16 bytes like a boot record (`boot.md` UP.B.REC1): kind, check, commit byte programmed last and alone; a torn record counts as absent, and as used space. Records are only appended; the state is the newest VERIFIED or DONE of the tool's own direction, records of the other direction count for nothing | a cut while writing VERIFIED repeats the compare (D still equals S); a cut while writing DONE repeats the erase check |
| KM.STALE | A VERIFIED or DONE record counts only while D is valid, and VERIFIED erases S only when S is not valid (an erase cut short) or equals D. A record left from an earlier move (P not erased by the writer) can therefore never erase the only key sector | P is written erased by path B with the tool, but a writer that skips erased sectors would keep old records |
| KM.REPORT | The tool writes its result as a record of P (DONE, ALREADY, FAIL, LOST or BOTH, plus the direction and the step reached; not again when the newest record says the same) and shows it on the LEDs: DONE LED2 on, ALREADY both on, FAIL / LOST / BOTH LED1 (red) on. The bench reads P through the ISP slave 0x4A; P never holds key bytes | the bench needs the result before it writes the next image |

The record (offsets in the 16 bytes):

| offset | size | field | values |
|---|---|---|---|
| 0 | 1 | kind | VERIFIED 1, DONE 2, ALREADY 3, FAIL 4, LOST 5, BOTH 6 |
| 1 | 1 | direction | UP 0x55 (ASCII U), DOWN 0x44 (ASCII D) |
| 2 | 1 | step | where the run ended: start 0, erase D 1, copy 2, compare 3, record 4, erase S 5, S not erased 6, end 7 |
| 3 | 1 | format | 1 |
| 4 | 7 | - | 0xFF |
| 11 | 4 | check | CRC-32 of bytes 0-10, high byte first |
| 15 | 1 | commit | 0x00, programmed last and alone |

## Bench stage (after the emu2 proof, its own user step)

| step | what | stops on |
|---|---|---|
| K1 UP | path B writes the UP tool to bank 0 (bank 0 only); power-on; the bench polls P until DONE or ALREADY; the bench records the board's key place 0xBF000; then layout L1b images only (loader + relinked image, stage S1) | FAIL or LOST: no further write; FAIL leaves S whole (KM.ORDER) |
| K2 DOWN | before any L0 image (reference build, a silma_home of today's layout): path B writes the DOWN tool; power-on; DONE; the bench records 0x5F000; then the L0 image | as K1 |

| key | rule | reason |
|---|---|---|
| KM. | The bench writer refuses a sector list that writes the board's recorded key place, and refuses an image whose layout does not match it (an L1b image while the keys are at 0x5F000, an L0 image while they are at 0xBF000) | an L1b image writes 0x5F000 (bank 5 code); an L0 image reads the keys at 0x5F000 |
| KM.REST | After K1 the bench rest image is an L1b image; the automatic reference build fallback runs K2 first | today's rest and fallback images are L0 |

## The block of the firmware a board came with

The firmware a PCB800869 came with has code at 0x5F000. Its keys are one block of 325 bytes (KSV, then the 320 bytes of the download port,
`spec/hdcp/README.md` H14) among the constants of a code bank, at another address in every build. `make keymove-block
KM_BLOCK=0x..... KM_PLACE=0x.....` builds two more variants of the tool for one such address and one of the two key places: km-in.bin (block
to place) and km-out.bin (place to block).

Firmware for other boards of the family has more cases: a second set, for the DisplayPort output of the chip; keys of the one
unit in a sector of their own, which the code asks first; the block in bank 0.

| key | rule | reason |
|---|---|---|
| KM.BLOCK | IN: erase the place, copy the block to offset 0xBD8 of it, the KSV last, compare, DONE; the rest of the sector stays erased. OUT: copy from the place into the bytes that the writer left erased for the block, the KSV last, compare, DONE. The source is never written: IN erases only the place, OUT nothing at all, so there is no VERIFIED. A place that equals the source already is DONE without a write. A source without a valid KSV is LOST; IN to 0xBF000 with another valid KSV there is BOTH. Records as KM.REC, direction IN 0x49 (ASCII I), OUT 0x4F (ASCII O). Both ends lie in one bank each, at any offset; the block may be in bank 0 when the tool has nothing in its sectors (0x2000 to 0x6FFF and 0x9000 to 0xEFFF), which then stay as they are beside the tool; it is in no key place and not in P (static asserts, and `keymove.py` tool_fits() with the linked tool) | the order of KM.ORDER without an erase of the source: what gives the source up is the next image, after the compare |

## From the computer of a person

`./silma install` and `./silma restore` (`tools/silmalib/device.py`, `keymove.py`) use the same tool on the person's own device. A Silma of
layout L0 reads the keys at 0x5F000, one of layout L1b at 0xBF000, the firmware the board came with in its own code (KM.BLOCK). The first
install takes them from there to the place of the image, a change of the layout moves them between the two places, and the restore of the
copy from before puts them back into the block.

| key | rule | reason |
|---|---|---|
| KM.PCSAME | The keys that move are those the device holds, by the tool inside the device. They are never written from the computer: no plan of a write may change either place while the tool goes in, or the place the new firmware reads afterwards (`spec/flash/README.md` FT.NEVER). One case is left: when the device holds no keys at all, the copy of a firmware with its own block goes back whole, as for a board nobody knows. The computer holds them only in the copy of the whole flash, a file of the person alone; no text, log or message has a byte of them or a sum over them | the keys belong to that one board; KM.CHIP |
| KM.PCSHAPE | The computer looks at more than the tool: a KSV with 20 ones, then 320 bytes without a top bit (`spec/hdcp/README.md` H6) and with more than 40 different values. Five bytes of code fit KM.VALID one time in eight, and do in the firmware of the PCB800869 | public properties of every key block |
| KM.PCPORT | Which set is the one for the inputs is read from the code, which is followed and never run (`tools/silmalib/keycode.py`): from the calls of the routine that reads the 320 bytes on to the port they are written to. A receiver's port (P02.C1, P71.C1, P72.C1, P0B.18, PB0.18): the keys for Silma. Only the port of the DisplayPort output (PBB.32): not for Silma, which has no such output; that set stays in the copy and goes back with it. No port seen, two different sets for the inputs, or none: the command stops. The same bytes at two addresses are one set | a set that only the output uses would leave Silma with keys no source expects |
| KM.PCFIRST | When the routine that reads a set has a branch before it makes its pointer, the firmware looks for keys at another place first. The flash bank it reads there is followed the same way. A sector at the start of that bank that fits KM.PCSHAPE: the keys are there, and that sector is the block. No sector of that bank starts with a KSV of 20 ones: the set in the code. Anything else (no bank seen, a KSV without keys, another sector): the command stops | the set in the code is then a common one, the sector has the keys of the unit |
| KM.PCSEEN | When the code names no set, and no key place holds one, but somewhere 320 bytes without a top bit have 100 different values or more, the command stops: there are keys, and nothing tells their exact address. The bytes alone never tell: in most files they fit at several addresses a few bytes apart | a key set has about 117 of 128 values; nothing else in the 51 files comes to 100 |
| KM.PCBLOCK | In a flash without a whole Silma the block is where the code says: one routine makes the pointer to the KSV, another one the pointer to the keys 5 bytes on, and the bytes there fit KM.PCSHAPE. All three, or it is no block. Which of two or more, and whether the firmware uses it: KM.PCPORT, KM.PCFIRST. One the tool cannot reach (KM.BLOCK, or a sector with settings that no write touches): the command stops. A place that holds the same block already (a cut after the move) comes before the block | the shape alone fits up to 14 addresses in one file, the code names one |
| KM.PCNONE | No block, nothing valid at 0x5F000 and nothing by KM.PCSEEN: an image of layout L0 goes in and the person is told that no keys were found; an image of layout L1b does not go in | L0 changes neither place; the copy has everything |
| KM.PCWHERE | Where the keys are is read from the flash each time, nothing is remembered. After KM.PCBLOCK, one place valid by KM.PCSHAPE: there. Both valid and equal: a move cut after its copy; the place that is wanted has them already. Both valid and different: at 0xBF000 when the header of an L1b image is there (KM.CODE); else at the place that equals the key sector of a copy made from such a board on this computer; else at 0x5F000 when a whole firmware of layout L0 is there (its bank 0 has code at 0x08000, the tool and the loader do not); else unknown, and the command stops. A rule by the image alone would fail after a cut write, when code of bank 5 with 20 ones lies at 0x5F000 | a wrong guess would erase the keys |
| KM.PCSTOP | The command stops before it writes when neither place is valid and a move would be needed, when 0xBF000 holds something else that is valid before a move up (the tool would answer BOTH), when the tool cannot be made, and when the answer before the person's word is another one than that from the whole flash after it | no write on a guess |
| KM.PCORDER | Copy of the whole flash; tool into bank 0 (`FT.ORDER`, both key places and the settings in the never list); restart; wait for DONE or ALREADY; both places read and compared with what was read before; then the image or the copy. Which way a block has to go only the whole flash tells, so the tool for it is made after the copy, before any write. The last write checks every sector of the flash against that, the key place too (`FT.WHOLE`) | at every moment one place holds the whole sector (KM.ORDER) |
| KM.PCOUT | A copy with a block goes back in two writes. First the tool and the banks of the copy, the 325 bytes of the block left erased, both key places and the settings as the device has them; km-out.bin puts the keys into the block; then bank 0, both places and the settings of the copy | the keys go from the place to the block inside the device, and the place is given up last |
| KM.PCLOOK | P is read with the MCU halted, 3 s after a restart, at most eight times; each look ends in a restart of the chip, so the tool begins again from the flash (KM.REC). A FAIL is not the end, the next start tries again; LOST and BOTH are | the tool needs about a second |
| KM.PCCUT | After a cut the same command goes on, or the copy goes back; a device with only the tool in it is known by the records in P. The code that named the block may be gone or half written then. So when it says nothing, or nothing certain: a key place whose sector has the block and is erased around it, as only the tool makes it, has the keys; else the block still stands where a copy of such a device on this computer has the same bytes, when that is one set only; else the command stops and asks for the folder of the copy | the tool shows no picture and answers nothing |
| KM.PCBOARD | Only for a board whose update table names both places. A board that `./silma learn` wrote has none: nothing is moved there, and no image exists that would need it. `./silma learn` looks for the keys in the copy it makes, by the same rules, and writes the address, or why it cannot tell, beside the line `keys of the board` of the board file. The value of that line stays `not known`: where a Silma for the board would have them is a decision of its flash map | a place is a fact of the board, not a guess |

Proof, 2026-12-28, no board: `tests/host/test_device_keys.py` (made-up device, a model of the tool written from the tables above, cuts at
every operation of the tool and in the writes, both directions, code with 20 ones at 0x5F000). On emu2 the real tool, a release image of each
layout and a made-up key sector: install, install again, an L0 image, L1b again, restore, each flash as wanted; 160 random cuts in the
writes, at the erases, the last copied bytes and the records of the tool: after each one a whole key sector was there, and the same command
or the restore ended right. The same with the real firmware of the PCB800869 in emu2, its block replaced by a made-up one: install and restore
for both layouts, after the restore every byte of the flash as before, and 48 random cuts. Not run on a board: KM.PC* waits for the bench stages above.

Proof of KM.PCPORT and KM.PCFIRST, the same day, no board: `keycode.py` finds the port of every set in the 51 files, 49 with one set (one of them twice)
and 2 with a second one for the output, and the one file that asks a sector first, with its bank. Independent of it, whole firmware files ran on emu2,
each set replaced by its own made-up one, and the bytes at the ports were compared: the first set at all receiver ports, the second at the output's
only; the sector's keys when it is there, else those of the code. Three of these files stood in for the firmware of the board in emu2 (two sets, own
sector, block in bank 0): install, install again and restore for both layouts, after the restore every byte of the flash as before; and random cuts.

## emu2 proof (before K1)

Both variants on the emu2 board flash model (models/mcu_flash.py, port program) with a made-up key sector (a KSV of
20 ones and random bytes: never the board's), power cuts at program and erase operations of the tool: after every
cut the next runs end in DONE, D equals the made-up sector, S reads erased, nothing outside KM.ALLOW changed, and after
every cut at least one place equals the made-up sector byte for byte. Also: LOST and ALREADY touch nothing; an L1b
loader on a board with the keys still at 0x5F000 installs nothing (`layout.md` UP.L1B.GUARD).

Run 2026-12-18 (the tool of `make keymove`, emu2 M0 board + mcu_flash): a move is 4115 flash operations (erase D,
about 4080 byte programs, VERIFIED, erase S, DONE), 1.0 board seconds with the model's stall times. UP from the
factory state, DOWN from the state after UP with code at 0x5F000 (once with a KSV of 20 ones by chance): DONE,
records VERIFIED + DONE, LED2; the next power-on writes nothing. Cuts at every erase and record operation, every
32nd operation, the first copy bytes, the KSV bytes and random ones (about 230 per move), and double cuts: every
check above held. ALREADY (both directions), LOST and BOTH: one record, no erase. Stale VERIFIED / DONE records of
the same direction and records of the other direction: no erase of S before the whole copy compared equal (DOWN
included, with code of 20 KSV ones at 0x5F000). KM.CHIP on the binary: inside the byte functions every XDATA write
goes to the counters or the arguments, and no 4-byte window of the made-up sector lies in XDATA or internal RAM
after a run. Three mutation builds fail as they should: S erased before the copy (KM.ORDER), the byte kept in an
XDATA variable (KM.CHIP), the KSV copied in order (KM.KSV: a cut copy reads valid, the next run stops at BOTH).
