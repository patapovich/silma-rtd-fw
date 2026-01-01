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
| KM.VALID | A place holds a key sector when the KSV at the block offset (`board/pcb800869/hdcp_cfg.h`, today 0xBD8) has exactly 20 ones of its 40 bits, counted while the bytes pass (an erased sector has 40) | a public property of every valid KSV; nothing secret is kept or reported |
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
