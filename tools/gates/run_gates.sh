#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
#
# run_gates.sh BUILD_DIR "C_SOURCES" "ASM_SOURCES"     (called by the Makefile; env: SDCC_BIN, CFLAGS, PYTHON,
#                                                      BOOT_MARKER, VARIANT, SILMA_JOBS, SILMA_GATE_CACHE_MODE,
#                                                      SILMA_CACHE_DIR)
# Every gate of design:build-gates on one linked build. Exit 1 if any gate fails; reports in BUILD_DIR/gates/.
# The image is packed only after this script passes. The gates run in parallel (SILMA_JOBS at a time; each writes
# only its own reports, the three that read threads.json start after threads.py); their lines are printed in the
# order below once all have finished.
set -u
B=$1; CSRCS=$2; ASRCS=$3
G=$(dirname "$(readlink -f "$0")")
ROOT=$(cd "$G/../.." && pwd)
PY=${PYTHON:-python3}
CC=${SDCC_BIN:?}/sdcc
AST=$B/ast; OUT=$B/gates; OBJ=$B/obj; LNK=$B/link; GEN=$B/gen; ASTC=$B/astc
NAME=silma
mkdir -p "$AST" "$OUT"
rm -f "$OUT"/*.txt "$OUT"/*.csv
rc=0
GJ=${SILMA_JOBS:-1}
CHIP=${CHIP:?}                  # the chip of the board (Makefile passes it)
BOARD=${BOARD:?}                # the board (Makefile passes it): its flash map names the HDCP key range
PAIR_DIR=${PAIR_DIR:?}          # the folder of the files made for the board and its panel (Makefile passes it): the style gate checks them
export BOARD PAIR_DIR
XRAM_WINDOW=${XRAM_WINDOW:?}    # FIRST:LAST of the linker's XRAM (the chip's boot.tsv; the Makefile exports it)
RC=$(mktemp -d "$B/.gates-rc.XXXXXX")
trap 'kill $(jobs -p) 2>/dev/null; wait 2>/dev/null; rm -rf "$RC"' EXIT
ORDER=()
# SILMA_GATES_ONLY="NAME ...": the gate self-test's cases run the gate they are about and threads (other gates read its
# threads.json); such a run always ends with status 1, so that no image comes from it
ONLY=${SILMA_GATES_ONLY:-}
only() { [ -z "$ONLY" ] || case " $ONLY threads " in *" $1 "*) ;; *) return 1 ;; esac; }
# A gate that cannot judge a chip yet passes with the line "# SKIP: reason". Only a trial image (make trial of a FIRST_ONLY
# board: the Makefile sets TRIAL) may have such gates, in every other build they fail; trial.json
# names them. A reason that ends with "; on a board: why it does no harm" lets the image run on a board without the gate
# (tools/trial_board.py); without these words it is for the emulator only
SKIPPED=0
: > "$OUT/skipped.tsv"
run() {   # name cmd...: start a gate (at most GJ at a time), output in OUT/name.txt, status in RC/name
  local n=$1; shift
  only "$n" || return 0
  while [ "$(jobs -rp | wc -l)" -ge "$GJ" ]; do wait -n; done
  ( t0=$(date +%s.%N); "$@" > "$OUT/$n.txt" 2>&1; echo $? > "$RC/$n.tmp"
    printf '%s\t%s\t%s\n' "$n" "$t0" "$(date +%s.%N)" > "$RC/$n.time"; mv "$RC/$n.tmp" "$RC/$n" ) &
  ORDER+=("$n")
}
# srun name [--env VAR | --env-file VAR | --allow-exec NAME]... -- PYTHON SCRIPT ARGS: a SOURCE gate (it reads only
# the source tree, never a build output of this variant): run through tools/build_cache/gate_cache.py, which replays
# the pass of an earlier run with the same key (tree id, command, interpreter, the named variables and files) and
# proves at every real run, by tracing it, that the gate read nothing else. So the variants of one tree, the merge
# queue and the nightly run each source gate once per tree. SILMA_GATE_CACHE_MODE (Makefile): on / force / off.
GC_TID=
srun() {
  local n=$1; shift
  only "$n" || return 0
  local o=()
  while [ "$1" != -- ]; do o+=("$1"); shift; done
  shift
  [ -n "$GC_TID" ] || GC_TID=$($PY "$ROOT/tools/build_cache/gate_cache.py" tree-id "$ROOT")
  run "$n" $PY "$ROOT/tools/build_cache/gate_cache.py" --name "$n" --root "$ROOT" --tree-id "$GC_TID" --python --env SILMA_BOARD --env SILMA_PANEL "${o[@]}" -- "$@"
}
need() {   # name: wait until that gate has finished; stop when none runs any more and it left no result (build directory gone)
  local w
  until [ -e "$RC/$1" ]; do
    wait -n 2>/dev/null; w=$?
    [ $w -ne 127 ] || [ -e "$RC/$1" ] || { echo "run_gates: no result of gate $1 in $RC" >&2; exit 1; }
  done
}
report() {   # name: the gate's line (and its findings when it failed)
  local n=$1 r why
  r=$(cat "$RC/$n" 2>/dev/null)
  case $r in ''|*[!0-9]*) echo "run_gates: no result of gate $n in $RC (did another run share the build folder?)" >&2; r=1 ;; esac
  why=$(sed -n 's/^# SKIP: //p' "$OUT/$n.txt" | head -n 1)
  if [ -n "$why" ]; then
    SKIPPED=$((SKIPPED + 1))
    printf '%s\t%s\n' "$n" "$why" >> "$OUT/skipped.tsv"
    if [ -z "${TRIAL:-}" ]; then r=1; fi
    if [ "$r" -eq 0 ]; then printf '  %-12s %-4s %s\n' "$n" SKIP "$why"; return; fi
  fi
  if [ "$n" = pollloops ]; then
    printf '  %-12s %-4s %s\n' pollloops INFO "$(grep '^# ' "$OUT/pollloops.txt" | tail -1 | cut -c3-140)"
    return
  fi
  printf '  %-12s %-4s %s\n' "$n" "$([ $r -eq 0 ] && echo PASS || echo FAIL)" "$(grep '^# ' "$OUT/$n.txt" | tail -1 | cut -c3-140)"
  if [ $r -ne 0 ]; then rc=1; grep -v '^# ' "$OUT/$n.txt" | head -20 | sed 's/^/      /'; fi
}

# 1. preprocessed modules (same compiler and flags as the build) and the typed ASTs: the build's compile of each
# module wrote its AST (sdcc -c --dump-ast in the Makefile's C rule, build/<variant>/astc), so no module is compiled
# twice. The AST of the compile equals the one a separate 'sdcc -S --dump-ast' of the module gives (heap addresses
# aside, which no gate reads; tools/build_cache/README.md, equivalence)
T0=$(date +%s.%N)
rm -rf "$AST"; mkdir -p "$AST"
for s in $CSRCS; do
  m=$(echo "${s%.c}" | tr / _)
  if only codebank || only ppwidth; then   # the readers of the preprocessed modules
    $CC $CFLAGS -E "$s" > "$AST/$m.i" || { echo "preprocess $s failed"; exit 1; }
  fi
  cp "$ASTC/$m.ast" "$AST/$m.ast" 2>/dev/null || { echo "no typed AST of $s from its compile ($ASTC/$m.ast)"; exit 1; }
done
# macro set of the whole configuration (every header) for gate_ppwidth
{ for h in $(cd "$ROOT" && ls port/*.h chip/*.h chip/$CHIP/*.h hal/*.h kernel/*.h lib/*.h svc/*.h ip/*/*.h build/board/$BOARD/*.h 2>/dev/null); do
    echo "#include \"$h\""; done; } > "$AST/all_headers.c"
$CC $CFLAGS -E -dM "$AST/all_headers.c" > "$OUT/macros.txt" 2>/dev/null
# .rst listings next to the linker outputs (sp_gate reads them from one directory)
cp "$OBJ"/*.rst "$LNK"/ 2>/dev/null

T1=$(date +%s.%N)
echo "gates: $B"
# 2. call graph, threads, handler rules (design:interrupts)
run threads     $PY "$G/threads.py" "$OBJ" "$OUT" --allow-shared _hal_spin --seq "$GEN/seq_tables.json" --ast "$AST" --root "$ROOT"
# 3. SDCC hazard gates on the typed AST (coding rules 2-8)
run bitnot      $PY "$G/gate_bitnot.py" "$AST" --csv "$OUT/bitnot.csv"
run narrow      $PY "$G/gate_narrow.py" "$AST" --csv "$OUT/narrow.csv"
run signedchar  $PY "$G/gate_signedchar.py" "$AST" --csv "$OUT/signedchar.csv"
run proto       $PY "$G/gate_proto.py" "$AST" --csv "$OUT/proto.csv"
run rdorder     $PY "$G/gate_rdorder.py" "$AST" "$OBJ" --csv "$OUT/rdorder.csv"
need threads
run isrshared   $PY "$G/gate_isrshared.py" "$AST" "$OUT/threads.json" --csv "$OUT/isrshared.csv"
# coding rule 6 on the generated code: multi-byte reads of handler-written RAM inside one masked window, or the
# audited tick re-reads (maskwin.allow); the main loop never masks Timer2 (spec/watchdog.md, halt evidence)
# (priorities and enable bits as spec/chip/rl6492/irq.tsv: Timer2 and INT2 high, INT0 and INT1 low; Timer1 of the backlight PWM
# high. While the PWM runs Timer2 is low: it then interrupts less than checked here)
# (SILMA_BL_HW=1: a PWM of the chip dims the light, hal/bl_hw.c, and there is no Timer1 handler)
BLPWM=(); case " $CFLAGS " in *" -DSILMA_BL_HW=1 "*) ;; *" -DSILMA_BL_PWM=1 "*) BLPWM=(--enable isr_timer1=ET1 --high isr_timer1);; esac
run maskwin     $PY "$G/gate_maskwin.py" "$OBJ" "$OUT/threads.json" "$LNK/$NAME.noi" --enable isr_timer2=ET2 \
                    --enable isr_exint0=EX0 --enable isr_exint1=EX1 --enable isr_int2_wdt=EX2 --high isr_timer2 --high isr_int2_wdt "${BLPWM[@]}" \
                    --never-clear main=ET2 --allow "$G/maskwin.allow" --report "$OUT/maskwin_report.txt" \
                    --seq "$GEN/seq_tables.json" --ast "$AST" --root "$ROOT"
run codebank    $PY "$G/gate_codebank.py" "$AST" "$LNK/$NAME.noi" --idir "$AST" --bankarea "$((MAIN_END + 1))" --rst "$OBJ" \
                    --csv "$OUT/codebank.csv"
run ppwidth     $PY "$G/gate_ppwidth.py" "$ROOT" "$AST" "$OUT/macros.txt" --csv "$OUT/ppwidth.csv"
run pollloops   $PY "$G/scan_pollloops.py" "$AST" --csv "$OUT/pollloops.csv"      # report only (INFO)
# 4. linked image: stack layout, vectors, crt0, stack bound, memory windows, budget. Stack bound (imgcheck G6): the
# worst case fits [stack] limit_bytes below the IDATA area, and stack + IDATA leave 16 B of upper IRAM free
run sp_gate     $PY "$G/sp_gate.py" --link "$LNK" --name $NAME --startup crt0 --allow "$G/sp_gate.allow" \
                    --out "$OUT/sp_gate_report.txt"
STACK_LIMIT=$($PY -c "import tomllib; print(tomllib.load(open('$ROOT/budget.toml','rb'))['stack']['limit_bytes'])")
# crt0's first bytes: the board's first pins (tools/gen_board.py --crt0; the first board: clr P3.7), then the code bank
# register FFFF = the home bank (spec/update/layout.md UP.R.CRT0: 0 in layout l0, 1 in l1b, where the link gates read the
# build on its L0 addresses, tools/gates/layout_view.py), FFFC-FFFE = 1F 00 00, then the pins that need the pages mapped
# (the second value; the first board: pin 23 push-pull, 100F = 01: the VBUS switch is driven off) (seq crt0 steps 0-4a)
STARTUP=90ffffe4f0
if [ "${LAYOUT:-l0}" = l1b ]; then STARTUP=90ffff7401f0; fi
read -r CRT0_FIRST CRT0_MAPPED < <($PY "$ROOT/tools/gen_board.py" --crt0 "$BOARD") || CRT0_FIRST=none      # "none" is no hex: imgcheck stops
STARTUP=${CRT0_FIRST#-}${STARTUP}90fffc741ff0a3e4f0a3f0${CRT0_MAPPED#-}
# (--vectors: every entry up to 0x63, the last one the core has, is a handler or a reti, spec/chip/rl6492/irq.tsv)
run imgcheck    $PY "$G/imgcheck.py" --noi "$LNK/$NAME.noi" --ihx "$LNK/$NAME.ihx" --rst "$OBJ" --cinfo "$OUT/cinfo" \
                    --xram "$XRAM_WINDOW" --reset-label __crt0 --vectors 13 --startup-prefix "$STARTUP" --boot-chain silma_main \
                    --stack-start 0x80 --prio "m0:5,8;blpwm:3,8" --stack-margin $((128 - STACK_LIMIT)) \
                    --idata-margin 16 \
                    --stack-report "$OUT/stack.txt" --out "$OUT/imgcheck_report.txt"
# code bank 1 (docs/banking.md): banked entry only through the trampoline, no bank 1 label in bank 0 code, no
# HICODE label reached from bank 1 code, handlers only in the common area (main area, up to MAIN_END)
run xbank       $PY "$G/gate_xbank.py" --rst "$OBJ" --cinfo "$OUT/cinfo" --common-end "${MAIN_END:?}" --layout "${LAYOUT:-l0}" \
                    --report "$OUT/xbank_report.txt"
# build flags of this variant (DEBUG, LAB) as the compiler saw them
DBG=0; case " $CFLAGS " in *" -DSILMA_DEBUG=1 "*) DBG=1;; esac
LAB=0; case " $CFLAGS " in *" -DSILMA_LAB=1 "*) LAB=1;; esac
DPB=0; case " $CFLAGS " in *" -DSILMA_DP=1 "*) DPB=1;; esac
# the boot marker reserve (spec/image.md BM1-BM3; BOOT_MARKER from the Makefile); the packed bytes, the sector list and
# the write-order stage are checked after the pack (gate_bootmark.py). LAB: a LAB image only as a DEBUG image under its
# own name, no LAB code in any other image (spec/edp/lab.md, build rules)
run image       $PY "$G/gate_image.py" "$LNK" $NAME "$ROOT/budget.toml" --marker "${BOOT_MARKER:?}" --xram "$XRAM_WINDOW" \
                    --debug $DBG --lab $LAB --variant "${VARIANT:-unknown}" --board "$BOARD" --obj "$OBJ" --layout "${LAYOUT:-l0}" --report "$OUT/image_report.txt"
# memory budget per area (spec/build/memory_margin.tsv): free bytes of IRAM, the main area, HICODE, banks 1-5 and the
# linker XRAM; WARN below the area's margin, FAIL only past the limit (where the link itself fails); the IRAM table
# (every IRAM symbol with size, kind, references, threads) into memory_report.txt / memory.json
run memory      $PY "$G/gate_memory.py" "$LNK/$NAME.map" --budget "$ROOT/budget.toml" --xram "$XRAM_WINDOW" \
                    --margins "$ROOT/spec/build/memory_margin.tsv" --variant "${VARIANT:-unknown}" --layout "${LAYOUT:-l0}" \
                    --json "$OUT/memory.json" --report "$OUT/memory_report.txt" --obj "$OBJ" --threads "$OUT/threads.json"
# no HDCP key material (design:hdcp): nothing linked in the board's key range, no facsimile value in the image or the
# repository, tagged HDCP test data, key bytes only streamed from the flash read port into the HDCP ports
run hdcpguard   $PY "$G/gate_hdcpguard.py" "$ROOT" --board "${BOARD:?}" --ihx "$LNK/$NAME.ihx" --obj "$OBJ" \
                    --layout "${LAYOUT:-l0}" --report "$OUT/hdcpguard_report.txt"
# 5. recovery invariant R1, VBUS, MOVX @Ri, handler template; registers only from the spec
run neverwrite  $PY "$G/gate_neverwrite.py" "$OBJ" "$GEN/nw_rules.json" "$LNK/$NAME.noi" --report "$OUT/writes.txt" \
                    --allow "$G/neverwrite.allow" --seq "$GEN/seq_tables.json" --ast "$AST" --root "$ROOT"
# the pin table of the board against gpio_safe_init, the pins of crt0 and the never-write rules (spec/board/README.md)
run board       $PY "$G/gate_board.py" "$ROOT" "$OBJ" "$GEN/nw_rules.json" "$LNK/$NAME.noi" --board "${BOARD:?}"
# the debug slave's peek and poke allowlists against the never-write rules and the linker XRAM window, and the
# tables in the image (spec/chip/rl6492/debug/debug_peek_allow.tsv, spec/chip/rl6492/debug/debug_poke_allow.tsv; DEBUG DP: spec/chip/rl6492/debug/dp/debug_peek_allow_dp.tsv)
run dbgallow    $PY "$G/gate_dbgallow.py" "$GEN" "$OBJ" "$LNK" "$ROOT/spec" --chip "$CHIP" --debug $DBG --lab $LAB --dp $DPB \
                    --xram "$XRAM_WINDOW" --report "$OUT/dbgallow_report.txt"
run speccov     $PY "$G/gate_speccov.py" "$ROOT/spec" "$OBJ" "$LNK/$NAME.noi" --chip "$CHIP" \
                    --sfr "$ROOT/chip/$CHIP/sfr.h" --seq "$GEN/seq_tables.json" --ast "$AST" --root "$ROOT"
# register model (spec/chip/README.md): the committed generated headers equal a fresh generation; the writes of the
# generated code against the access column
# (gen and cleanroom start programs a trace cannot follow (gen_regs.py itself per chip, git ls-files): per variant)
run gen         $PY "$ROOT/tools/gen_regs.py" --check
run access      $PY "$G/gate_access.py" "$GEN/fields.json" "$OBJ" "$LNK/$NAME.noi" --report "$OUT/access_report.txt" --seq "$GEN/seq_tables.json" --ast "$AST" --root "$ROOT"
# the service and library layers against the generated headers of a second chip: nothing of them may depend on this
# chip's registers (spec/chip/README.md, "Second chip")
run chipcompile "$G/gate_chipcompile.sh" "$CHIP" "${CHIP2:?}" "$B/chipcc" "$CSRCS"
# sequence tables (spec/chip/seq.md): machine-readable rows, accesses only as steps, timing bounds in columns
srun seqlint -- $PY "$G/gate_seqlint.py" "$ROOT/spec" --allow "$G/seqlint.allow"
# 6. clean room and publication lint (private index from SILMA_CLEANROOM_INDEX when present)
run cleanroom   $PY "$G/gate_cleanroom.py" "$ROOT" --allow "$G/cleanroom.allow"
# ratchets (docs/architecture.md, "Checks"; counts in tools/gates/ratchet.counts may only go down): raw literals in
# register calls, conditional lines inside function bodies, register calls and chip/ includes in svc/ and lib/
srun rawreg -- $PY "$G/gate_ratchet.py" "$ROOT" --kind rawreg
srun ifbody -- $PY "$G/gate_ratchet.py" "$ROOT" --kind ifbody
srun layer -- $PY "$G/gate_ratchet.py" "$ROOT" --kind layer
# 7. coding style (CONTRIBUTING.md): clang-format, the assembler layout, checkpatch, cppcheck with this variant's
# flags, on the hand-written C and assembler files and the generated headers
srun kdoc -- $PY "$G/gate_kdoc.py" "$ROOT"
srun docs -- $PY "$G/gate_docs.py" "$ROOT"
srun stepref -- $PY "$G/gate_stepref.py" "$ROOT"
# the files ./silma lets a person choose from (hw/README.md) equal the tables the images are made from, both boards
srun hwfiles -- $PY "$G/gate_hwfiles.py" "$ROOT"
# and nothing else describes a board or a panel: no code by hand, no name in the shared sources
run hwdata      $PY "$G/gate_hwdata.py" "$ROOT"       # (it reads build/board/: not through the cache of the source gates)
run style       "$G/gate_style.sh" "$ROOT" "$GEN" "$CSRCS"
wait
{ printf 'prologue\t%s\t%s\n' "$T0" "$T1"; cat "$RC"/*.time; printf 'all\t%s\t%s\n' "$T0" "$(date +%s.%N)"; } > "$OUT/time.tsv"
for n in "${ORDER[@]}"; do report "$n"; done
grep -h '^WARN' "$OUT/cleanroom.txt" "$OUT/image.txt" "$OUT/memory.txt" 2>/dev/null | sed 's/^/  /'
if [ -n "$ONLY" ]; then echo "gates: only $ONLY ran (SILMA_GATES_ONLY, gate self-test): no image"; exit 1; fi
[ $rc -eq 0 ] && echo "gates: all passed$([ $SKIPPED -eq 0 ] || echo " but $SKIPPED skipped: a trial image only")" || echo "gates: FAILED"
exit $rc
