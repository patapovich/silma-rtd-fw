# Build cache, build reuse and parallel make

The firmware build, the gates and the gate self-test give the same results as a build from scratch; they only do
less work twice. `make FORCE_FULL=1` (below) uses nothing stored.

| part | what it saves | off switch |
|---|---|---|
| one compile per module | the gates read the typed AST that the build's own compile wrote; no module is compiled twice | - |
| object cache (`sdcc_cache.py`) | a module whose preprocessed source, source files, flags and toolchain were compiled before is not compiled again | `SILMA_CACHE=0` |
| build reuse (`reuse.py`) | `make` of a source tree that was built before (same toolchain, same variant) restores that build | `SILMA_REUSE=0` |
| parallel make | one make job per core (`SILMA_JOBS`, `-jN` given wins); the gates of one build run in parallel too | `-j1`, `SILMA_JOBS=1` |
| parallel self-test | the gate self-test runs its cases in parallel, each in its own tree, through the object cache | `SELFTEST_JOBS=1` |
| checkpatch results | the style gate runs checkpatch once per file and keeps the findings by file content and checker (`tools/style/run_checkpatch.py`); `FORCE_FULL=1` runs every file and compares | `SILMA_CACHE=0` |
| check results | a slow check that passed (the style gate's two cppcheck runs, the OSD page check `gen_osd_page.py --tiles --check`) is not run again on the same real inputs (`check_cache.py`, below); `FORCE_FULL=1` runs and compares | `SILMA_CACHE=0` |

The store is `SILMA_CACHE_DIR` (default `$HOME/.cache/silma-build`), shared by every tree and variant of the
user. `make cache-clean` empties it. Layout: `common.py`. After each stored build, object entries not used for 30
days go (and the oldest beyond 6000), and only the 32 newest stored builds stay (`reuse.py`).

## One compile per module

The C rule compiles each module once with `sdcc -c ... --dump-ast` (stdout = the typed AST, written to
`build/<variant>/astc/`). `tools/gates/run_gates.sh` copies those ASTs next to the preprocessed modules
(`build/<variant>/ast/`) instead of compiling every module a second time with `sdcc -S --dump-ast`, which was 91 %
of a gate run.

Equivalence (checked for every module of the four variants, 2026-12-07): the object files (`.rel .asm .lst .sym`)
are byte for byte those of the compile without `--dump-ast`, and the AST equals the one of the separate
`sdcc -S --dump-ast` of the module except for the heap addresses SDCC prints as node and symbol ids (`(0x...)`,
`name=0x...`, `@ 0x...`). Those addresses differ on every run (address-space randomisation) and no gate reads them.

## Object cache

`sdcc_cache.py` wraps the compile of one module. Key = SHA-256 over:

- the toolchain id (`toolchain.py`): `sdcc --version` and the contents of every SDCC file a compile, assemble or
  link reads (sdcc, sdcpp and its back end, sdas8051, sdld, the headers, the mcs51-large libraries);
- the compile command as given: every flag, the defines included, the output name and the source path;
- the preprocessed source (`sdcc FLAGS -E SOURCE`);
- the SHA-256 of every file the preprocessed source names in a line marker: the source, every header, the
  generated headers (`build/<variant>/gen/`, e.g. `dbg_tables.h`) and SDCC's own headers. This is needed because
  `--fverbose-asm` copies source lines, comments included, into the `.asm` and the listings: a comment edit changes
  the listing but not the preprocessed text;
- the environment variables that change SDCC's behaviour or output (locale, `SDCC_*`; `common.ENV_KEYS`).

A hit copies the stored `.rel .asm .lst .sym` and AST into place (their SHA-256 checked first) and replays the
compiler's messages. The `.rst` listings are written by the linker at every link. A miss compiles and stores. The
compile command is printed with `# cache hit KEY`, `# cache miss KEY` or `# cache force KEY`.

The build id (`-DSILMA_BUILD_ID`, a hash of all sources) is passed only to the modules in `BUILD_ID_SRCS`
(`kernel/bootrec.c`), so that a change in one module leaves the other modules' commands, and their cache keys, as
they were. The Makefile stops when another file uses the macro (`BUILD_ID_USERS`).

Outputs do not depend on where the tree is: the same module compiled in two different directories, and into a
different output directory, gives the same bytes (checked 2026-12-07), so the cache serves every copy of the tree.

`make cache-verify [CACHE_VERIFY_PCT=10] [CACHE_VERIFY_SEED=N]` recompiles a random 10 % (at least one) of the
modules the last build took from the cache, with the recorded command, and compares the outputs with the build's
files: byte for byte, the AST without its heap addresses (`verify.py`). `make FORCE_FULL=1` compares every module
with its cache entry (when there is one) and fails when they differ. `make cache-test`
(`tests/cache/test_build_cache.py`) checks the key against the real compiler in a scratch tree: a comment edit in a
header or the source, or another define, is a miss; a copy of the tree elsewhere is a hit with the same bytes; a
damaged entry is found; `force` finds a wrong entry. Its second part is the stale-build test (below).

## Build reuse

`make` (goal `firmware`) computes a key and restores `build/<variant>/` from the store when the same key was
built before; otherwise it builds and stores the result after every gate passed. The restore says so:

    reuse: build/pcb800869 restored: the stored build of source tree <id> (toolchain <id>, built <time>; ...)
    reuse: nothing was compiled or gated in this run; 'make FORCE_FULL=1' builds from scratch.

Key = SHA-256 over:

- the source tree id: the git tree-object id of the working files (`build/`, `.git/`, `__pycache__/`, `*.pyc`
  left out), computed without git (the build host has none). It equals `git rev-parse HEAD^{tree}` for a clean
  checkout or a `git archive` extract (`make tree-id` prints it). Ignored or untracked files are included when
  present: more files can only change the id, never make a false match;
- whether the tree is a git work tree (the Makefile and the clean-room gate list files with git then: a git
  checkout and an extract of the same commit do not share stored builds);
- the toolchain id; the Python that runs the gates (`sys.version` and the SHA-256 of its executable); the style
  gate's host tools (the SHA-256 of the clang-format and cppcheck executables); the make variables (board,
  `DEBUG`, `SILMA_LAB`, `SILMA_CLK_RUN`, `SDCC_BIN`, `PYTHON`, make version);
- the effective make variables, exported by the Makefile as `SILMA_CFG_*`: the compiler flags as the compile
  commands get them, which modules get the build id, the linker flags, the compiler and assembler paths, the
  module lists, the image layout, and every variable given on the make command line (`MAKEOVERRIDES`) except
  those that only choose how the same build is made (`CFG_NEUTRAL` in the Makefile: `FORCE_FULL`, `SILMA_JOBS`,
  `SILMA_CACHE`, ...);
- `SILMA_CLEANROOM_INDEX` (the SHA-256 of its index files), locale, `SDCC_*` and the gates' variables
  (`SILMA_STYLE_GATE`, `SILMA_AST_PREFIXES`; `common.BUILD_ENV_KEYS`).

`build/<variant>/.reuse-key` holds the key of the build the directory holds. `FORCE_GATES=1`, `FORCE_FULL=1` and
`SILMA_REUSE=0` never restore; `make gates` and the gate self-test never use stored builds.

## Build configuration and builds in a used directory

A build in a directory that already holds a build must give the files a build from scratch gives. File times
alone cannot promise that: a flag given on the command line, another `SDCC_BIN`, a toolchain header changed in
place or a new build id change no file time of the tree. Two stamps in `build/<variant>/`, written by
`reuse.py prepare` in every run before any other rule (the Makefile's stamp rule), close this:

- `.config` is the build configuration: every part of the reuse key except the source tree id. A directory whose
  `.config` differs (or is missing) is removed before anything is built in it. The modules then come from the
  object cache where their keys allow it, so the cost is one link and one gate run.
- `.tree` is the source tree id. Every C module and the gates depend on it: after any change of the tree each
  module goes through `sdcc_cache.py`, and the object key (the command with its defines, the preprocessed text,
  every included file) decides what is compiled. A changed module is a miss; `kernel/bootrec.c` is a miss after
  every change because its command holds the new build id; the others are hits. With `SILMA_CACHE=0` every module
  is compiled again after every change of the tree.

Within one tree id and one configuration nothing can differ, so make's file times only continue a build that was
interrupted.

Two empty files in the repository root, `.checkpatch-camelcase.date.0` and `.checkpatch-camelcase.git.`, are the
names under which checkpatch keeps its (here empty) list of camel-case names of an `include/` directory, for a tree
without and with git. checkpatch reads the file when it exists and writes it otherwise; being part of the tree,
they keep a gate run from adding a file to the tree (a tree that changed during its build is not stored).

`make cache-test` (second part, `tests/cache/test_stale_build.py`; several full builds) makes the release variant
in copies of the tree the ways that gave stale builds before 2026-12-07 and compares every file of the build
directory with a build from scratch of the same tree (`SILMA_CACHE=0 SILMA_REUSE=0 make -j1`, empty directory; not
compared: `gates/time.tsv`, the gates' run times; the style gate is off in all of them):
flags on the make command line, another `SDCC_BIN` (`CACHE_TEST_SDCC2=<bin dir>` names a second installation;
without it a copy with a changed header), a toolchain header changed in place, and one edited module (the build
id), each in the directory of an earlier build and in an empty one (where a stored build may be restored). The
nightly run of the whole suite makes `make cache-test`.

## FORCE_FULL=1

`make FORCE_FULL=1 [DEBUG=1] [LAB=1] [SILMA_CLK_RUN=0]`: removes `build/<variant>/`, hashes the toolchain again,
compiles every module (no cache lookup; every module is compared with its cache entry when there is one, a
difference fails the build), runs every gate and packs. The result is stored for reuse. It trusts no stored
object, no stored build and no toolchain memo: the build for a release image, and the check of the cache itself
(CONTRIBUTING.md).

## Check results

`check_cache.py` wraps a check that only reads files and prints
findings: the style gate's cppcheck of the variant's modules (`cppcheck-fw`) and of the host tests (`cppcheck-host`,
the same in every variant), and the OSD page check (`osd-page`, `osd-page-dp`), a minute or more each and before
2026-12-17 run again in every variant, every quick and every gate self-test case. A pass (exit 0) is kept in the
store (`checks/KK/KEY.json`: stdout, stderr, the key's description) and replayed on the same key; a failing check
always runs. Key = SHA-256 over the check's name, its command (the tree's own path written as `.`), the SHA-256 of
every input file, the existence of every `--exists` path, the executables (`cppcheck`, Python), locale and the
named variables. The inputs are found, not listed by hand:

- cppcheck: the C files named, the `--library` file and the closure of their `#include` lines, each name looked up
  next to the including file and in every `-I` directory; places that do not exist are recorded absent, so a header
  that appears in front of the one used changes the key. `#if` is not followed (the closure holds every
  configuration); a computed `#include` adds every header below the `-I` directories.
- Python checks: the inputs the call site declares (the Makefile rule's prerequisites) and the script's own modules
  (those not part of Python, from the last traced run). Every run is traced (Python audit hooks and `os.stat`): a
  file opened or tested, a directory listed or a program started that the key does not cover fails the run with
  `CHECK-CACHE ... which its key does not cover`, and so does a write into the tree. The declared list is therefore
  proven complete by every run. Listings of `sys.path` by the import system are not inputs (a new module that
  would shadow a loaded one is not seen).

Runs of the same check on the same declared inputs take turns (a lock per check in `checks/locks/`): the variants
a quick or a nightly builds side by side wait for the first one's pass instead of running the same check again.
`SILMA_CACHE_MODE=force` (`FORCE_FULL=1`, the nightly) runs every check and fails with `CHECK-CACHE ... differs
from cache entry` when the pass differs from the stored one (the entry is replaced). `tests/host/test_check_cache.py`
proves the keys in scratch trees: a changed input, a header in an earlier search place, a changed module of the
script, another executable = a run; an unrelated file = a hit; a copy of the tree elsewhere = a hit naming the copy;
a failing run is never kept; reads, tests, listings, writes and programs outside the key fail; force finds a wrong
entry; off writes nothing.

## Source gates

`gate_cache.py` runs the gates of `run_gates.sh` that read
only the source tree (never an AST, object, listing, linker output or generated table of a variant): `seqlint`,
`rawreg`, `ifbody`, `layer`, `kdoc`, `docs`, `stepref` and `hwfiles` (`srun` in `run_gates.sh`). `gen` and
`cleanroom` also read only the tree but start programs the trace cannot follow (gen_regs.py again per chip; git
ls-files, which reads the index): they stay per variant. Their reports are the same in every variant of a tree, so the variants of one quick, the merge
queue and the nightly run each of them once per tree; the other gates (and `style` and `chipcompile`, which take the
variant's module list and flags; their slow parts already go through `check_cache.py`) run per variant as before.
A pass (exit 0) is kept in the store (`gates/KK/KEY.json`: the report with the tree's own path written as a marker,
the key's description) and replayed on the same key; a failing gate always runs. Key = SHA-256 over the gate's name,
its command (the tree's path written as `.`), the source tree id (`common.git_tree_id`: every file but `build/` and
`.git/`, so the gate's own code, its modules and every file it may read are in it), whether the tree is a git work
tree, the interpreter (SHA-256 and version line), locale, `PYTHONPATH`, and per gate the named variables (`--env`)
and the content of the files or directories named by variables (`--env-file`). Every real run is traced as in `check_cache.py`, against the tree instead of a declared
list: a file read or tested outside the tree (Python itself, the temporary directory and the `--env-file` paths
aside), anything under `build/` or `.git/`, a write, a module loaded from outside the tree, a program not named by
`--allow-exec` or a `SILMA_*` variable outside the key fails the gate with `GATE-CACHE ... which the source tree id
does not cover`. A pass is kept only if the tree still has the id it had when `run_gates.sh` started. Runs of the
same key take turns (`gates/locks/`). `SILMA_GATE_CACHE_MODE` (the Makefile): `on` with the object cache, `force`
with `FORCE_FULL=1` or `FORCE_GATES=1` (every gate runs; a pass that differs from its entry fails with `GATE-CACHE
... differs from cache entry`), `off` with `SILMA_CACHE=0`. `tests/host/test_gate_cache.py` proves it in scratch
trees: any file of the tree, the gate's source, the command, a `--tool` executable, an `--env` value, an `--env-file`
content = a run; `build/` = a replay; a copy of the tree elsewhere = a replay naming the copy; a failing gate is never
kept; reads outside, writes, programs and undeclared `SILMA_*` variables fail; force finds a wrong entry; off writes
nothing; a tree edited during the run keeps nothing.

## Parallel make

The Makefile adds `-j<cores> --output-sync=target` unless a `-j` is given, `clean` runs among other goals, or the
goal is `gate-selftest`. `tools/gates/run_gates.sh` runs the gates `SILMA_JOBS` at a time (each writes only its own
reports; the three that read `threads.json` start after `threads.py`) and prints their lines in the fixed order
once all have finished. The generated headers come first: `dbg_tables.h` and `dbg_tables.json` are one grouped
target (one generator run, before every module that includes the header; before, the two-target rule ran the
generator again after the compile and made every later `make` recompile all modules). The project's build host has
2 cores; when the machine under it is busy, the container's CPU share rather than its core count limits a build,
and `-j2` then gains little (measured 2026-12-07 on a busy host: 0.8 to 1.3 times as fast as `-j1`).

## Gate self-test

`tests/gates/selftest.sh` builds the unchanged tree first in each variant the cases use (all gates must pass), then
runs the cases in parallel, each in its own copy of that tree (with its build when the case edits only C or
assembler files) with `make gates` and the one gate the case is about (`SILMA_GATES_ONLY`, `tools/gates/README.md`;
`SILMA_REUSE=0`, one make job per case). Modules the case does not change come from the cache; the changed module is
compiled once and cached, so a second self-test run compiles nothing: the listing a case's gate reads is the
compiler's own output for that fault, never a hand-edited one. Results are printed in the case order with the same
lines as before.
`SELFTEST_KEEP=DIR` keeps each case's make output and gate reports (`DIR/NNN/`).

## Equivalence record (2026-12-07)

Against the old build system (3c51aee) and the speed baseline of 2026-12-07 (13cf0fd), for release, DEBUG,
DEBUG+LAB and xtal, in seven ways of building (empty cache, every module from the cache, a restored stored build,
`FORCE_FULL=1`, `-j1` and `-j2` without the cache, and the old system's own second build): every file of
`build/<variant>/` identical (objects, listings, `.rst`, generated tables, linker outputs, preprocessed modules,
every gate report, the packed `out/` = the baseline's 161 SHA-256), except that `astc/`, `cache/` and `.reuse-key`
are new, the old second compile's `ast/*.err` are gone, the ASTs differ only in their heap addresses, and the
clean-room gate counts the new files. `make cache-verify` at 100 % and `FORCE_FULL=1` found every cached module
equal to a fresh compile. The sim-test and host-test result lines equal the baseline's. In the gate self-test,
every case (65 trees, 78 checks) gives the same gate lines and the same gate reports as the old self-test (case
scratch paths, the clean-room count and the Makefile line number in make's own error message aside).
