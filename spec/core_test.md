# 8051 core test on DEBUG builds (C5 41, export block DC00-DC4F)

The core SFRs (direct addresses 0x80-0xFF) are out of reach of the debug slave: the 0x35 peek reads XDATA only, so
no SFR row of `chip/rl6492/regs.tsv` has a chip read yet (column `seen` empty), and the open core facts (OF-CORE-1 to
OF-CORE-6 in `open_facts.md`) cannot be settled from the bench side. The reference build gives no answer either: its
image has no idle, stop, MOVX @Ri, second data pointer or SPC_FNC use (silma2 bl-145 opcode scan), so Silma reads
the core on itself. One DEBUG command runs a numbered test in the main loop and copies what it saw into its own
export block; the bench reads the block with the 0x35 peek (BL-145 stage 1: a command plus export block, like
`video/lab_tmds_crc.md`, instead of a separate test image, so the DEBUG image keeps its registration, emu2 precheck
and bench gate path).

DEBUG builds only (`make DEBUG=1`; LAB and DP builds include it, release links none of it). The emulator runs every
test first (it also checks emu2's CPU model against the firmware); the bench then runs the same suite on the board.

## Command `C5 41 t a` (DEBUG, debug service)

| item | definition |
|---|---|
| code | `CORE_TEST` = 0x41, three bytes after C5 (code, t, a); build DEBUG; service debug (k_dbg_req). The `spec/debug_cmds.tsv` row comes with the code (bl-145c): a row alone makes `DBG_CMD_TO_DEBUG` post a command the main loop does not serve yet |
| INT1 check | three bytes, 1 <= t <= 8, a within the test's range (table below), no debug request pending; else refused (refused counter + 1, nothing posted) |
| main check | test-specific owner checks (column "refuses while"); a refusal writes state 4, nothing else |
| run | the debug service runs the test to its end in one main loop pass (T8 in soak mode excepted), bounded by the test's own count; the watchdog check-in comes before and after the test |
| restore | every SFR a test changes is put back before the test returns, and before EA = 1 where the test ran with EA = 0 |
| a new C5 41 | while a T8 soak runs: only `C5 41 8 0` (end) is taken; any other test is refused in main (state 4, the soak goes on) |
| t = 9 (stop mode) | refused in this design: stop mode leaves only by reset, and whether the board's watchdog runs with the core clock stopped is not known; it comes only after `benchrun power proof` PASS and an emu2 stop model (lead, OF-CORE-6) |

## Export block DC00-DC4F (DEBUG builds, cleared at boot)

| offset | content |
|---|---|
| 0x00-0x01 | tag `43 54` ("CT") once the block is set up at boot |
| 0x02 | sequence: + 1 for every command main takes (also a refused one) |
| 0x03 | t of the last command |
| 0x04 | a of the last command |
| 0x05 | state: 0 none, 1 running (T8 soak), 2 done, 3 refused (argument, main side), 4 refused (owner busy), 5 ended early (flood guard or bound reached, detail in 0x06) |
| 0x06 | detail: E_OK or an E_* code of `lib/records.h` (bl-145c adds the codes it needs) |
| 0x07 | number of result bytes written from 0x10 |
| 0x08-0x0F | test-specific header (table below) |
| 0x10-0x4F | result bytes (64) |

The block sits in the poke scratch DB40-DFFF of `debug_poke_allow.tsv` row PO.RAM.FIXED: bl-145c adds a refuse row
for DC00-DC4F (like PO.NO.HR), so a poke cannot show the bench a result the firmware never wrote.

## Tests

| t | a | what | refuses while | runs with | result |
|---|---|---|---|---|---|
| 1 dump | 0 / 1 | read the 64 direct addresses 0x80-0xBF (a = 0) or 0xC0-0xFF (a = 1) with a generated table of `MOV A,dir` (one per address, also the addresses no row names) | - | EA as it is (reads only: no core SFR read has a side effect) | 0x10 + i = SFR (0x80 + 64 a + i); header 0x08-0x09 = the dump routine's own SP / PSW at entry, so the bench can tell live bytes (SP, PSW, ACC, B, DPL, DPH) from register values |
| 2 masks | 0-11 = row of the safe list | for one SFR of the safe list: write 00, read back, write FF, read back, write the saved value back, read back | - | EA = 0 | header 0x08 address, 0x09 the bits the test may change; 0x10 saved, 0x11 read after 00, 0x12 read after FF, 0x13 read after the restore |
| 3 @Ri page | 0 | marker bytes in two RAM pages (DC80 / DD80 range, `5A` / `A5`), MPAGE = one page, P2 = the other, `MOVX A,@R0` then `MOVX @R0,A` of a third value | - | EA = 0, RAM only | which page the read and the write used (both orders), MPAGE / P2 saved and restored |
| 4 second DPTR | 0 | DPS.SEL = 1, `MOV DPTR,#x`, a MOVX read and write of RAM scratch, read DPL / DPH / DPL1 / DPH1, DPS.SEL = 0 | - | EA = 0 (every handler uses the first data pointer and assumes DPS = 0) | the four bytes before / after, the RAM byte written through DPTR1 |
| 5 timer rates | 0-7 = timer (0 / 1) x mode (0-3) | run the timer for a fixed count of Timer2 ticks with T0M / T1M = 0 then 1 | the timer's owner runs (Timer1: the DEBUG backlight PWM, `backlight.md`) | EA = 1 (Timer2 ticks), the timer's own interrupt off | counts per tick at /12 and /4, mode 3 split counts; TMOD / CKCON / TCON restored |
| 6 MOVX stretch | 0-7 = CKCON.MD | 256 MOVX reads of RAM scratch timed by Timer0 at /4 | Timer0's owner runs | EA = 0, CKCON restored to its build value | Timer0 counts per MD (2 + MD cycles per MOVX is the emulator's model) |
| 7 priorities | 0-3 = case | software-set TF0 / TF1 (TCON) and EXIF.5 (INT3) with IE / IP / EIE / EIP variations, entry order logged by counting handlers | the PWM runs (Timer1 vector) | EA = 1 for at most 2 ms; EX3 only inside that window | entry order (up to 8 entries), whether a software EXIF.5 raises INT3 |
| 8 idle | 0 = end, 1 = n single entries, 2 = soak | PCON.IDL set in the main loop: a Timer2 tick or INT1 (debug slave) wakes the core | - | EA = 1 | entry count (16 bit), wakes per source, longest idle in Timer2 TL2 counts, 0x35 requests served while idle |

Safe list of T2 (SFRs with no function Silma relies on, and bits whose write has no effect outside the core):
MPAGE, DPL1, DPH1, CKCON bits 7:6 (MD kept: it times every MOVX), IP bit 7, EIE bits 7:5, EIP bits 7:5, PCON bits 7:2
(never bits 1:0: idle / stop), TA (read back only: whether address C7 holds a value), SBUF0 / SBUF1 and SCON0 / SCON1
(no serial pin is wired: the transmit of an FF write goes nowhere). Never in T2: SPC_FNC (a MOVX write would leave
XDATA), PCON bits 1:0, EICON (its bit positions are not in the spec; its flags belong to the watchdog and power-fail
inputs), any address no row names.

## Decisions (bl-145b)

- T7 counting handlers: EXIF flags are cleared by software only, so a software-set EXIF.5 into today's
  RETI-only INT3 vector would enter again after every RETI (main stalls, watchdog reset). DEBUG builds therefore
  give INT3 (vector 0x4B) a handler that clears EXIF.5 and logs the entry; a flood guard clears EIE.EX3 after 8
  entries in one window (INT3 also has a hardware source, the USB3 retimer route of `irq.tsv`, which may fire while
  EX3 is on). Release keeps the RETI-only vector. INT4 / INT5 are not tested (their routes are not known).
- T3 needs `MOVX @R0`, which the neverwrite gate refuses everywhere (class RI): bl-145c either confines it to one
  audited function with an allow line or adds the gate exception with a self-test case; MPAGE gets its `sfr.h`
  declaration in the same stage, DEBUG module only.
- T8 is the evidence of the M3 idle (the design notes, not published: busy loop until a bench check): idle must leave
  the timers, the scaler and the debug slave running, keep the watchdog check-in, and lose no 0x35 request; the
  bench then runs a LIT soak of at most 15 min with idle on every main pass (D / I / M CRC, lock, 0x35 replies).
- emu2 models before the code stage: idle halts until an enabled interrupt (timers run on; fast-forward to the next
  timer event), stop halts until reset, software EXIF.5-7 delivers INT3-5 when EIE and EA allow; the read-back masks
  of T2 go into the model once the bench has them.

## Stages

bl-145b spec (this file, the regs rows, OF-CORE); bl-145b2 the never-write rule of SPC_FNC (spec/never_write.tsv
CORE.WRS, gate neverwrite NW-SFR, self-test case); bl-145b3 the emu2 models; bl-145c code (DEBUG
module, generated dump table, `debug_cmds.tsv` row, poke refuse row, host test, emu2 run of T1-T8); bl-145d bench
(`benchrun gate`, emu2 first); bl-145e regs.tsv seen / access / reset from the bench (key B-BL145-CORE), the DESIGN
M3 idle note, emu2 masks.
