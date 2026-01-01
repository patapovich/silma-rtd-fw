# DEBUG eFuse dump (C5 4C t a, BL-159)

A read-only look at the whole eFuse array for the bench: the boot read of the eDP drive byte
(spec/chip/rl6492/seq/dptx_init.tsv steps 25-32) run with a chosen address type and start address, all 16 data
bytes copied out. writes to the address, type and read-control bits only, never the
program enable; nothing is ever programmed, and no burn plan exists without a new USER decision.

## Command

| item | value |
|---|---|
| code | `C5 4C t a` (spec/debug_cmds.tsv EFUSE_DUMP, nargs 3) |
| t | 0 = address type 0, 1 = address type 1 (the boot read's type); higher: refused |
| a | start address written to P24_A1, any value 0x00..0xFF |
| builds | DEBUG images; LAB images refuse it (their main area has no room for the INT1 and debug service part), DP images refuse it (their XDATA has no room for the 18-byte window, 2026-12-17: 2 bytes free before it); release has no C5 at all |
| refused | safe mode; while 80 01 holds the main loop or an earlier C5 has not run (the handler's common checks) |
| runs in | the debug service (main context), function `edptx_efuse_dump()` in ip/edp/edp_efuse_dbg.c, code bank 5 |

## Sequence (the boot read with t and a)

1. P24_A3 bit 0 = 0 (efuse clock on), read-modify-write.
2. P24_A2 bit 7 = t, read-modify-write (each value a constant write).
3. P24_A1 = a.
4. P24_A3 bits 7:5 = 010 (read enable 1, read select 0 = 16 bytes, program enable 0), read-modify-write.
5. Wait 10 us, then poll P24_A3 bit 6 = 0 up to 1 ms (as step 29).
6. Done: read P24_A6..P24_B5 (16 bytes) into the window; timeout: 16 zero bytes.
7. P24_A2 bit 7 = 0 (type 0), P24_A3 bit 0 = 1 (clock off), as steps 31-32.
8. Window status = E_OK or AUX_REPLY_TIMEOUT (the boot read's codes), then the sequence byte + 1.

The program enable, P24_A0 (lock code) and P24_A4..P24_B5 are never written: gate_neverwrite proves the
P24_A3 and P24_A2 writes of `edptx_efuse_dump` by value (rules M1A.EFUSE.PROG, M1A.EFUSE.ADDR, the same
(mask, value) pairs as the boot read) and allows the variable P24_A1 write only in that function.

## Result window

`edptx_efuse_win` (XDATA, linker RAM; its address from the image symbols): bytes 0..15 = the data
window P24_A6..P24_B5 after the read, byte 16 = status, byte 17 = sequence. A host sends C5 4C, waits
for the sequence byte to step, then reads the 18 bytes with two bursts (13 + 5; the peek allowlist row
PK.RAM.LINK covers the linker RAM).

## Bench read rules (bl-159c)

- Key rule (as the HDCP keys): the bench logs print per 16-byte block only the count of nonzero bytes and
  a sha256 of the block; byte values only for the known trim items (efuse 0xA9, 0xBF, 0xC0 of the
  type-1 layout, kept in the design notes, not published here). Two full reads, compared.
- Run through the bench gate (emu2 first, must_accept on the command), as every new debug command.
- Open facts: the array size (where answers wrap or go constant), type 0 vs type 1, whether the start
  address counts bytes or 16-byte rows: the bench read answers them (below).

## Bench result (DEBUG image of main 552fa18, two runs)

| fact | finding |
|---|---|
| reads | every C5 4C read of both runs accepted, status E_OK, sequence + 1; two passes of the same starts give the same sha per start (types 1 and 0); the refusal test (t = 2) is refused |
| start address | counts bytes, 8 bits, wraps: the step-1 sweep 00..2F gives a new block at every start up to 1E, and the nonzero count changes by at most one per step (one zero byte enters the window at start 03 and leaves at start 13: a single zero byte at offset 0x12); start FF differs from every other block (offset FF then 00..0E) |
| type 1 layout | offsets 0x00..0x1E hold the data (31 bytes: 30 nonzero, offset 0x12 zero); every offset from 0x1F up reads one constant nonzero byte (blocks of starts 1F..F0 have the same sha, which is the sha of 16 equal bytes); read order does not change it (start 30 first, 21 right after 00, 80 after 1F: a fixed answer, not the previous window) |
| type 0 layout | all 256 offsets read zero (starts 00..F0 step 10) |
| trims | the three trim reads give the drive byte 0x61 (OF-EFUSE, as the boot read) and two other nonzero trim bytes (values in the bench log only) |
| free space | none known in type 1 (no zero run; whether the constant byte above 0x1E is the array end or unwritten cells is not known); type 0 reads as 256 zero bytes. No burn plan without a new user decision |
