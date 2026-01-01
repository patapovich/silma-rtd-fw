# Build gates

`run_gates.sh` runs every gate on one linked build (`make` calls it; the image is packed only when all pass).
Reports go to `build/<variant>/gates/`. The gate stamp depends on every file of the repository; `make gates
FORCE_GATES=1` runs the gates even when nothing changed. The typed ASTs are the ones the build's compile of each
module wrote (`sdcc -c --dump-ast`, `build/<variant>/astc/`; `tools/build_cache/README.md`), so no module is
compiled twice. `make gate-selftest` injects one known fault per check into a scratch copy of the tree and checks
that the gate fails (and runs the clean-room gate with made-up indexes that must pass); the cases run in parallel,
each in its own tree, with their modules from the object cache, and print in the case order. Every gate has at least one
case; a new gate comes with its own. A case runs only the gate
it is about (`SILMA_GATES_ONLY="NAME ..."`, plus `threads`, whose `threads.json` other gates read); a run with that
variable always ends with status 1, so that no image comes from it. After a change of one gate or its rules run its
cases alone: `SELFTEST_GATES="neverwrite dbgallow" make gate-selftest` (`SELFTEST_CASES=ERE`: by case name;
`SELFTEST_MODE=list`: which cases there are). `SELFTEST_MODE=edits make gate-selftest` takes seconds and builds
nothing: it only puts the faults in and fails for a case whose edited line is no longer in the tree.

A trial image (`make trial`, `docs/porting-guide.md`) runs the same gates. One that cannot judge the new chip yet passes with the
line `# SKIP: reason`; the report shows `SKIP`, and the reason goes to `gates/skipped.tsv` and `trial.json`. In every other build
such a line is a failure.

| gate | input | checks | rule |
|---|---|---|---|
| `threads.py` | assembly | call graph from the reset and interrupt vectors; handler code disjoint from main-loop code, no runtime helpers or indirect calls in handlers; writes `threads.json` and the vector map | design:interrupts |
| `gate_bitnot.py` | typed AST | `~` or unary `-` on a truth value | coding rule 2 |
| `gate_narrow.py` | typed AST | byte or bit taken from an already narrowed value | coding rule 4 |
| `gate_signedchar.py` | typed AST | plain `char` widened, compared, divided or shifted | coding rule 5 |
| `gate_proto.py` | typed AST | caller's prototype differs from the definition | - |
| `gate_rdorder.py` | AST + assembly | order of volatile register reads within one line | coding rule 3 |
| `gate_isrshared.py` | AST + `threads.json` | non-volatile globals shared by main and a handler | coding rule 6 |
| `gate_maskwin.py` | assembly + `threads.json` + `.noi` + `maskwin.allow` | a multi-byte value written by a returning handler (fields of RAM it writes) read by code the handler can interrupt outside one window that masks it (EA or its enable bit known 0 on every path; interprocedural), except the audited tick re-readers, whose read order it checks (carry byte before and after the low byte, a comparison after, higher bytes after the first carry-byte read); the main loop clearing ET2 while it may be 1 (NEVER-CLEAR) | coding rule 6; `spec/watchdog.md` halt evidence |
| `gate_codebank.py` | AST + `.noi`, `.rst` | a code-space table passed to a function in another code bank that uses the pointer (reads it, copies it, has no C source); the common area (up to `MAIN_END`) is in every bank. A pointer variable is only listed (UNRESOLVED): its table is not known there | coding rule 8; `docs/banking.md` |
| `gate_xbank.py` (gate `xbank`) | `.rst`, handler map | banked functions entered only through the trampoline and it only for them (X1, X2), no label of a code bank named from outside it (X3), nothing outside the common area reached from banked code (X4) or a handler (X5), kernel and HAL resident (X6), no read of the bank register (X7), layout L1b: bank 0 calls map the home bank (X8) | `docs/banking.md` |
| `gate_ppwidth.py` | preprocessed modules + macros | `#if` results that depend on 32 vs 64-bit preprocessor arithmetic | - |
| `scan_pollloops.py` | typed AST | report: call-free loops polling a register | coding rule 10 |
| `sp_gate.py` | `.rst`, `.noi`, map, image | code that depends on the hardware-stack layout; SP set only by crt0 | - |
| `imgcheck.py` | `.rst`, `.noi`, image | G1 vector table (every entry up to 0x63 a handler or a RETI), G2 crt0 prefix (the board's part of it: `CRT0_FIRST`, `CRT0_MAPPED` of its `board.mk`), G6 worst-case stack (main + low + high handler) within the budget | design:memory-map |
| `gate_image.py` | map, image, `budget.toml` | DATA <= 0x7F, linker XRAM E800-FCFF, absolute XDATA only in D700-DFFF, nothing in DDC RAM, no initialised RAM data, banned library symbols, code size budget; BOOTMARK (`--marker 0x7000=55AA`): the reserve `_silma_boot_marker` linked at 0x7000, no relocatable code area in the marker sector 0x7000-0x7FFF, no linked byte in that sector but the marker (absolute areas included, B1); the main area's limit 0x6FFF itself is a link error (`tools/linkcheck.py`, Makefile); `--marker none`: no reserve linked, a jump at address 0 | design:memory-map, design:build-gates; `spec/image.md` BM1, BM3 |
| `gate_memory.py` (gate `memory`) | map, `budget.toml`, `spec/build/memory_margin.tsv` | free bytes per area: direct IRAM (to `[data] limit_end`), the IDATA area (`[idata] start`-0xFF), the main area (to `main_end`), HICODE, banks 1-5 (to `bank<n>_end`), the linker XRAM; WARN when an area's free bytes are below its margin, FAIL only past the limit (where the link itself fails); writes `memory.json`; with `--obj` / `--threads` (run_gates.sh) also the IRAM table: every IRAM symbol of the modules (statics and the compiler's spill temporaries too) with size, kind, references and threads, into `memory_report.txt` and `memory.json`. `--summary [VARIANT=]BUILD_DIR...` reads the maps of several builds (a `-l1b` directory as layout l1b), also of a link that failed (the map stays in `link/`), and prints one table line (the CI quick check, the nightly, the status page's memory card) | `docs/banking.md` |
| `gate_bootmark.py` | packed outputs (`out/`) | after `tools/pack.py`: bank 0 holds 55 AA at 0x7000, the unmarked stage is bank 0 with FF FF there, the 1 MB image starts with bank 0, the sector list holds the sixteen bank-0 sectors (0x07000 included) with their SHA-256, the manifest and the write plan match the files, the reserve symbol is in the copied `.noi`; sector 0x07000 holds no byte besides the marker (B8, a failure since B1; Q27 closed). A failure removes `out/` | `spec/image.md` BM1, BM2, BM3, BM5 |
| `gate_hdcpguard.py` | linked image, objects, repository; packed outputs (`out/`) | no HDCP key material: nothing linked in the board's `hdcp_key` range and that range 0xFF in every packed 1 MB image (K1), no public facsimile value in an image, a packed file or a tracked text file (K2), HDCP test data tagged PUBLIC FACSIMILE / SYNTHETIC (K3), a byte read from the flash read port goes only into the HDCP ports or registers (K4), no other reader of the port without a `hdcpguard.allow` row (K5). A failure after the pack removes `out/` | `design:hdcp`, `spec/hdcp/README.md` S3-S5 |
| `gate_neverwrite.py` | assembly + `.rst` + `nw_rules.json` | writes to the registers of `spec/never_write.tsv` (values and functions), with DPTR arithmetic followed (`inc/dec dpl/dph`, `inc dptr`, register copies, indexed writes as address sets, static objects at a fixed address by the equates of the listings); unresolved writes in a function that writes a never-write register; SCL-hold paths (FF2E bit 0 released on every return, before any park or soft reset, first in the crash path); P3.7, DPS, MOVX @Ri outside the compiler's PDATA access (hand-written, constant offsets, addresses outside PSEG), MPAGE written outside crt0 and the DEBUG core test or not set by crt0 (`NW-MPAGE`), FFF4 saved by handlers; M1a (`spec/edp/never_write_panel.tsv`): registers that only named functions may write (`NW-FUNCS`), FE21 = 0 only after FE23 = 1 on every path of its function (`NW-ORDER`, M1A.BL.FIRST), no handler write of the panel pins, the M1a pages or the eDP pin functions but the crash path's two switch-off writes (`NW-ISR`, M1A.ISR) | rule R1, coding rules 7, 11; `spec/edp/safety.md` |
| `gate_dbgallow.py` | `dbg_tables.json`, `nw_rules.json`, `.rst`, image, `spec/chip/rl6492/regs.tsv`, `spec/release_state_trail.tsv` | the debug slave's allowlists: no poke target that a never-write rule covers or that lies in the linker XRAM window, poke registers only single named registers of the register table; peek only RAM, MCU registers and the scaler pages the table specifies; a page no M0 row (column `use`) specifies needs a gate (GA, TX, DCLK; `PK-GATE`); the tables in the image, gate bytes included, equal the generated ones (no poke table in release builds); every row of `spec/release_state_trail.tsv` is plain RAM inside one ungated peek entry (`PK-TRAIL`) | rule R1; `spec/debug_slave.md` allowlists and release state trail; `spec/edp/debug_panel.md` |
| `gate_speccov.py` | assembly + register headers | every register the code names or touches is a row of `spec/chip/rl6492/regs.tsv` | clean-room rule |
| `gen_regs.py --check` (gate `gen`) | `spec/chip/<chip>/regs.tsv`, `chip/<chip>/fields.h`, `sfr.h`, `names.tsv` | the committed generated files of every chip equal a fresh generation | `spec/chip/README.md`; plan decision D-R4 |
| `gate_access.py` | `fields.json`, assembly | writes against the access column: a register whose specified bits are all RO/reserved written, or a known value with an RO/reserved bit set, fails; W1C and RW4 writes listed (INFO) | `spec/chip/README.md` |
| `gate_seqlint.py` | `spec/seq/*.tsv`, `seqlint.allow` | the fourteen columns, unique step ids (number + optional letter), known ops, `ctx` main/isr/any, `max_gap_us` `-` or a positive number, `atomic_group` steps consecutive; no register access in step syntax inside a note or a NOTE/CALL target (each access is a step), no timing bound between steps in free text; waivers name when they go away | `spec/seq/README.md` |
| `gate_style.sh` | C and assembler files, generated headers | layout (clang-format, `tools/style/asmfmt.py`), checkpatch of Linux v7.0 (`tools/style/run_checkpatch.py`, SDCC false positives in `tools/style/checkpatch.filter`), cppcheck with the variant's flags and for the host tests; `SILMA_STYLE_GATE=0` skips it (the gate self-test sets it for the cases of the other gates) | coding style (CONTRIBUTING.md) |
| `gate_chipcompile.sh` (gate `chipcompile`; `make compile-rl6432`) | the `svc/` and `lib/` modules of the build, `chip/rl6432/` | each compiles with the flags of the build against the generated headers of a second chip: no service or library module names a register, address or constant only this chip has, not even through a block header | `docs/architecture.md` L4, L5; `spec/chip/README.md` "Second chip" |
| `gate_kdoc.py` (gate `kdoc`) | hand-written headers and the `.c` files | every function a header declares has a kernel-doc block, at the prototype or at the definition; the `@name:` lines of a block are the parameters of the prototype | `docs/DECISIONS.md` 2026-12-07 (Idiom) |
| `gate_docs.py` (gate `docs`) | `README.md`, `CONTRIBUTING.md`, every `.md` under `docs/`, `spec/`, `tests/`, `third_party/`, `tools/`; `Makefile`; `docs/regbook/` | the relative links, paths and make targets the pages name exist; a function a guide names is in the source; `docs/architecture.md` names every top-level directory; the register book equals a fresh generation of `tools/gen_regbook.py`; dated records are not checked; a tree without `docs/architecture.md` passes | `docs/architecture.md`, "Checks" |
| `gate_stepref.py` (gate `stepref`) | comments of the C, header and assembler files, generated ones too | no shorthand for a step of a sequence table (a short key such as `a` + two digits, `#12`, `step 12`); step numbers only directly after the path of their file or as the line numbers of an evidence tag; every `spec/` path a comment names exists; in those comments and in every text file under `spec/`: no design section or decision number (`design 4.6b`, `design D20`), no step id of the private receiver bring-up trace (`seq H11.56g`, `HZ.21`: say the phase in words, `reference build M-domain set-up step`), every `design:<slug>` has its heading in `docs/design_notes.md`, no id of a private review or stage decision (`R-M1B-7`, `AUTO-GS3`, `check 3 r2`, `review round 3`, `AUTO-44`), no stage label of the private work plan (`B.budget`, `D.hw`: say what the work did and its milestone phase) | `docs/code_style_examples.md` 63 |
| `gate_ratchet.py` (gates `rawreg`, `ifbody`, `layer`) | hand-written C files and headers, `ratchet.counts` | counts per file that may only go down: numeric literals in register calls; `#if` lines inside function bodies; `reg_*()` calls and `chip/` includes other than `chip/chip.h` in `svc/` and `lib/`. A count above the file's row fails (GROW), one below it fails until the row is lowered (`gate_ratchet.py . --write`), so a converted file stays at 0 | `docs/architecture.md` rules L1, L11, section 8 |
| `gate_cleanroom.py` | repository files (none read = FAIL) | private paths and addresses, blocked terms, SPDX headers; with `SILMA_CLEANROOM_INDEX`: code-shaped identifiers (underscore, digit or camelCase; plain words never) and 6-token sequences of protected sources | clean-room rule |

Shared modules: `sdccast.py` (reader of SDCC `--dump-ast` output), `asmscan.py` (reader of the generated assembly:
value sets for A, C, R0-R7, DPL and DPH, module-local symbols from the `.rst` listings, control-flow successors),
`cleanroom_tok.py` (the tokenizer of the clean-room lint and its index).

## Clean-room index

`cleanroom_index.py --out DIR [--exclude-corpus DIR]... SOURCE_DIR...` builds the private index from the sources
Silma must not copy from. Run it outside this repository, keep `DIR` private, and point `SILMA_CLEANROOM_INDEX` at
it for local builds. Without it `gate_cleanroom.py` runs only its public checks and prints a warning.

## Allowlists

- `sp_gate.allow`: audited routines (`KIND LABEL SKEL8 reason`); empty in M0.
- `neverwrite.allow`: audited unresolved writes in functions that write never-write registers (`COMPUTED`, function,
  C source text, reason, tab-separated); M0: the DEBUG poke, whose target and value are checked at run time against
  the poke allowlist (gate `dbgallow` checks the allowlist itself).
- `cleanroom.allow`: audited identifiers or files (`IDENT name`, `NGRAM6 path`); empty in M0.
- `maskwin.allow`: audited unmasked reads of a counter field by the re-read rule (`REREAD module:function symbol
  reason`); M0: `k_now16` and `k_now32` of `kernel/tick.s` on `_k_tick`. An entry that matches no read fails
  (REREAD-STALE). What the functions make of the bytes is tested by `tests/sim/ucsim_tick.py`.
- `threads.py --allow-shared _hal_spin`: the busy-wait loop uses registers only and is called by main and by the
  crash path.
