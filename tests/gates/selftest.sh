#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
#
# selftest.sh   (make gate-selftest) - each case injects one known fault into a scratch copy of the tree and
# expects that gate to fail. Proves that the gates see what they claim to see. Two cases run the unchanged tree
# with a made-up clean-room index and expect a pass (no false positives from plain words).
#
# Each case has its own copy of the tree; the cases run in parallel (SELFTEST_JOBS, default one per core) and their
# results are printed in the case order, the same lines as when they ran one after another. The unchanged
# tree is built first in each variant the cases use (it must pass every gate: a gate that already fails would make its
# cases prove nothing). A case that edits only C or assembler files starts from a copy of that build, any other case from
# the tree alone; it puts its fault in and runs the gate it is about
# (SILMA_GATES_ONLY, tools/gates/run_gates.sh; such a run never makes an image). After the fault every module goes
# through the object cache (tools/build_cache/README.md): a module the case does not change is the cached compile of
# the same source, the changed module is compiled once and then cached too, so that a later self-test run compiles
# nothing.
# SELFTEST_KEEP=DIR keeps every case's make output and gate reports (DIR/NNN/).
#
# A part of the cases (the last line then says how many were left out; default: all of them):
#   SELFTEST_GATES="neverwrite dbgallow"  the cases of these gates ('build' = the cases that expect the build to stop);
#                                         the unchanged tree must pass these gates (not every gate). A name without
#                                         a case is an error
#   SELFTEST_CASES=ERE                    of them, the cases whose name matches
# Without a build (seconds):
#   SELFTEST_MODE=list                    one line per chosen case: gate, variant, checksum of its definition, name
#   SELFTEST_MODE=edits                   only puts the faults in: fails for a case whose anchor is no longer in the
#                                         tree (a change of the edited line; that case would prove nothing)
# Every gate of tools/gates/run_gates.sh has at least one case; one without fails the whole self-test and the edits run.
set -u
ROOT=$(cd "$(dirname "$(readlink -f "$0")")/../.." && pwd)
# several GB with all the cases at once: on the disk (/var/tmp), not in a /tmp that is often a small file system in memory
WORK=$(mktemp -d -p "${TMPDIR:-/var/tmp}" silma-selftest.XXXXXX) || exit 2
BASE=$WORK/base                 # the unchanged tree with its builds
set -m                          # each case is a process group of its own: when the self-test is stopped, its make, the
                                # gates and what they started end with it, not only the shell around them
stop_cases() { local p; for p in $(jobs -p); do kill -- "-$p" 2>/dev/null; done; wait 2>/dev/null; rm -rf "$WORK"; }
trap stop_cases EXIT
JOBS=${SELFTEST_JOBS:-$(nproc 2>/dev/null || echo 1)}
MODE=${SELFTEST_MODE:-run}      # run | list | edits
case $MODE in run|list|edits) ;; *) echo "selftest: SELFTEST_MODE $MODE is not run, list or edits" >&2; exit 2 ;; esac
WANT_GATES=" $(echo "${SELFTEST_GATES:-}" | tr ',' ' ') "; WANT_CASES=${SELFTEST_CASES:-}
PART=0; [ -z "${WANT_GATES// /}$WANT_CASES" ] || PART=1
# every case makes its own gate run (never a stored build) with one make job (the cases are the parallel jobs)
unset MAKEFLAGS MFLAGS MAKELEVEL
export SILMA_REUSE=0 SILMA_JOBS=1
# the same for the unchanged tree and the cases: another value is another build configuration, so that a case could not
# start from the unchanged tree's build
export SILMA_STYLE_GATE=1
# the faults go into the image without the USB-C input and the updater: each case builds in a third of the time, and a gate reads every image the same way
export PARTS=-usb-c LAYOUT=l0
T=$'\t'
pass=0; fail=0
n=0; C=""; US=$'\x1f'
CHECKS=(); NEXT=0
left_out=0; SKIP=0; SEEN=" "      # SEEN: the gates that have a case
chosen() {   # name gate: 0 when the case is one to run (SELFTEST_GATES, SELFTEST_CASES)
  case $SEEN in *" $2 "*) ;; *) SEEN="$SEEN$2 " ;; esac
  if [ -n "${WANT_GATES// /}" ]; then case $WANT_GATES in *" $2 "*) ;; *) return 1 ;; esac; fi
  [ -z "$WANT_CASES" ] || [[ $1 =~ $WANT_CASES ]]
}
copy_tree() { EDITS=(); REGEN=0; }   # a new case: the edits up to its expect_* belong to it (start_case applies them)
edit() { EDITS+=("$1" "$2" "$3" "$4"); }   # file mode(insert|replace) anchor text
regen_modules() { REGEN=1; }   # after an edit of the module table (spec/build/modules.tsv) or its generator
plain_copy() {   # from to: a tree without its build
  mkdir -p "$2" && (cd "$1" && tar --exclude=./build --exclude=./.git -cf - .) | tar -C "$2" -xf -
}
sources_only() {   # the case edits only C and assembler files: make makes all that follows from them anew. A product of the
  # Makefile, a tool or a spec table could stay from the unchanged tree and hide the fault: such a case builds from nothing
  local i
  [ $REGEN = 0 ] || return 1
  for ((i = 0; i < ${#EDITS[@]}; i += 4)); do case ${EDITS[i]} in *.c|*.h|*.s) ;; *) return 1 ;; esac; done
}
start_case() {   # name gate variant: the case's own copy of the tree in $C/t with its edits; 1 when it is not chosen
  local i e b
  SKIP=0
  if ! chosen "$1" "$2"; then SKIP=1; left_out=$((left_out + 1)); return 1; fi
  n=$((n + 1)); C="$WORK/c$(printf %03d $n)"; mkdir -p "$C/t"
  echo "$1" > "$C/name"; echo "$2" > "$C/gate"
  case $3 in *"DEBUG=1 LAB=1"*) echo lab ;; *DEBUG=1*) echo debug ;; *) echo release ;; esac > "$C/variant"
  : > "$C/def"; define "$2" "${3//"$WORK"/}" $REGEN "${EDITS[@]}"
  [ $MODE != list ] || return 0
  if [ $MODE = run ]; then plain_copy "$BASE" "$C/t"; fi
  if [ $MODE = run ] && sources_only; then   # the build of this variant, without the gates' reports and stamp
    case $(cat "$C/variant") in lab) b=pcb800869-debug-lab ;; debug) b=pcb800869-debug ;; *) b=pcb800869 ;; esac
    if [ -d "$BASE/build/$b" ]; then
      mkdir -p "$C/t/build" && cp -a "$BASE/build/$b" "$BASE/build/board" "$C/t/build/" && rm -rf "$C/t/build/$b/gates"
    fi
  fi
  for ((i = 0; i < ${#EDITS[@]}; i += 4)); do
    e=("${EDITS[@]:i:4}")
    # (without a build the edited files are enough)
    [ -e "$C/t/${e[0]}" ] || { mkdir -p "$(dirname "$C/t/${e[0]}")"; cp "$ROOT/${e[0]}" "$C/t/${e[0]}"; }
    apply_edit "${e[@]}"
  done
  if [ $REGEN = 1 ] && [ $MODE = run ]; then   # mk/modules.mk anew
    (cd "$C/t" && python3 tools/gen_modules.py > "$C/gen_modules.txt" 2>&1) || echo "  (gen_modules failed in $C)"
  fi
}
define() { printf '%s\x1f' "$@" >> "$C/def"; }   # the case's definition, for its checksum
launch() {   # cmd...: run in the case's tree in the background, at most JOBS at a time; output $C/out.txt, status $C/rc
  [ $MODE = run ] || return 0
  while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do wait -n; flush; done
  ( cd "$C/t" && "$@" > "$C/out.txt" 2>&1 < /dev/null; echo $? > "$C/rc.tmp"; mv "$C/rc.tmp" "$C/rc" ) &
}
apply_edit() {   # file mode anchor text; an anchor not in the file fails the case's checks (edit_failed)
  python3 - "$C/t/$1" "$2" "$3" "$4" <<'PY' || printf '%s: %s\n' "$1" "$3" | head -1 >> "$C/edit_failed"
import sys
p, mode, anchor, ins = sys.argv[1:5]
s = open(p).read()
assert anchor in s, 'anchor not found: ' + anchor
s = s.replace(anchor, anchor + '\n' + ins if mode == 'insert' else ins, 1)
open(p, 'w').write(s)
PY
}
# the checks, registered in the case order and evaluated (printed) in that order once their case has finished
add_check() { define "${1/"$C"/}"; CHECKS+=("$1"); }
expect_gate() {   # name gate want(FAIL|PASS) envs
  start_case "$1" "$2" "${4:-}" || return 0
  launch env ${4:-} SILMA_GATES_ONLY="$2" make gates
  add_check "gate$US$C$US$1$US$2$US$3"
}
expect_lines() {   # name report pattern...: every pattern matches a line of the gate's report (path in the case tree)
  [ $SKIP = 0 ] || return 0
  local name=$1 f=$2 IFS=$US; shift 2
  add_check "lines$US$C$US$name$US$f$US$*"
}
expect_build() {   # name gate: 'make' (gates, pack, post-pack gate) must fail in that gate
  start_case "$1" "$2" "" || return 0
  launch env SILMA_STYLE_GATE=0 make    # (the style gate has its own cases)
  add_check "build$US$C$US$1$US$2"
}
expect_stop() {   # name text: make must stop before building, with TEXT in its message
  start_case "$1" build "${*:3}" || return 0
  launch make "${@:3}"
  add_check "stop$US$C$US$1$US$2"
}
check_gate() {   # case name gate want
  local C=$1 name=$2 gate=$3 want=$4
  if grep -qE "^  $gate +$want" "$C/out.txt"; then
    echo "  ok    $name: $gate $( [ "$want" = FAIL ] && echo fails || echo passes)"; pass=$((pass + 1))
  else
    echo "  FAIL  $name: $gate did not $( [ "$want" = FAIL ] && echo fail || echo pass)"
    grep -E '^  \w+ +(PASS|FAIL)' "$C/out.txt" | sed 's/^/        /'
    grep -A6 -E "^  $gate +(PASS|FAIL)" "$C/out.txt" | tail -6 | sed 's/^/        /'
    tail -5 "$C/out.txt" | sed 's/^/        /'; fail=$((fail + 1))
  fi
}
check_lines() {   # case name report pattern...
  local C=$1 name=$2 f=$3 miss=""; shift 3
  for pat in "$@"; do grep -qE -- "$pat" "$C/t/$f" 2>/dev/null || miss="$miss [$pat]"; done
  if [ -z "$miss" ]; then echo "  ok    $name"; pass=$((pass + 1))
  else echo "  FAIL  $name: no line for$miss"; fail=$((fail + 1)); fi
}
check_build() {   # case name gate
  local C=$1 name=$2 gate=$3
  if grep -qE "^  $gate +FAIL" "$C/out.txt" && [ ! -e "$C/t/build/pcb800869/out/manifest.json" ]; then
    echo "  ok    $name: $gate fails, no image left"; pass=$((pass + 1))
  else
    echo "  FAIL  $name: $gate did not fail (or an image was left)"; tail -8 "$C/out.txt" | sed 's/^/        /'
    fail=$((fail + 1))
  fi
}
check_stop() {   # case name text
  local C=$1 name=$2 text=$3
  if [ "$(cat "$C/rc")" = 0 ]; then
    echo "  FAIL  $name: the build did not stop"; fail=$((fail + 1))
  elif grep -q "$text" "$C/out.txt"; then
    echo "  ok    $name: the build stops"; pass=$((pass + 1))
  else
    echo "  FAIL  $name: failed for another reason"; tail -3 "$C/out.txt" | sed 's/^/        /'
    fail=$((fail + 1))
  fi
}
finish_case() {   # case dir: keep its output and gate reports (SELFTEST_KEEP=DIR: DIR/NNN, NNN = case number), remove it
  local c=$1 k g o
  if [ -n "${SELFTEST_KEEP:-}" ]; then
    k="$SELFTEST_KEEP/$(printf %03d $((10#${c##*/c} - 1)))"; mkdir -p "$k"
    cp "$c/out.txt" "$k/out.txt" 2>/dev/null
    for g in "$c"/t/build/*/gates; do
      [ -d "$g" ] && { mkdir -p "$k/$(basename "$(dirname "$g")")"; cp -r "$g" "$k/$(basename "$(dirname "$g")")/"; }
    done
    for o in "$c"/t/build/*/out; do [ -d "$o" ] && ls "$o" > "$k/$(basename "$(dirname "$o")").outls"; done
    echo "$c" > "$k/workdir"
  fi
  rm -rf "$c"
}
LASTC=""
no_build() {   # SELFTEST_MODE list / edits: the cases without a build, in order
  local c f
  for f in "${CHECKS[@]}"; do
    IFS=$US read -r -a c <<< "$f"
    [ "${c[1]}" != "$LASTC" ] || continue
    LASTC=${c[1]}
    if [ $MODE = list ]; then
      printf '%s\t%s\t%s\t%s\n' "$(cat "$LASTC/gate")" "$(cat "$LASTC/variant")" "$(sha256sum < "$LASTC/def" | cut -c1-16)" "$(cat "$LASTC/name")"
    elif [ -s "$LASTC/edit_failed" ]; then
      echo "  FAIL  $(cat "$LASTC/name"): the case's edit did not apply, anchor not found in $(head -1 "$LASTC/edit_failed")"
      fail=$((fail + 1))
    else
      pass=$((pass + 1))
    fi
  done
  NEXT=${#CHECKS[@]}; LASTC=""
}
every_gate() {   # a gate of run_gates.sh without a case fails the self-test (a run of a part of the cases does not look)
  local g
  [ $PART = 0 ] || return 0
  for g in $(sed -nE 's/^s?run +([a-z_]+) .*/\1/p' "$ROOT/tools/gates/run_gates.sh"); do
    case $SEEN in *" $g "*) ;; *) echo "  FAIL  gate $g: no case here plants a fault for it"; fail=$((fail + 1)) ;; esac
  done
}
flush() {   # print the results of the finished cases, in order; a case's directory goes once all its checks are done
  local f
  while [ $NEXT -lt ${#CHECKS[@]} ]; do
    IFS=$US read -r -a f <<< "${CHECKS[$NEXT]}"
    [ -e "${f[1]}/rc" ] || return 0
    if [ "${f[1]}" != "$LASTC" ]; then [ -z "$LASTC" ] || finish_case "$LASTC"; LASTC=${f[1]}; fi
    if [ -s "${f[1]}/edit_failed" ]; then   # the fault never went in: the case proves nothing (anchor moved)
      echo "  FAIL  ${f[2]}: the case's edit did not apply, anchor not found in $(head -1 "${f[1]}/edit_failed")"
      fail=$((fail + 1))
    else
      "check_${f[0]}" "${f[@]:1}"
    fi
    NEXT=$((NEXT + 1))
  done
}
case_() {   # name gate file anchor insertion [ENV=value]: insert after the anchor, expect the gate to fail
  copy_tree; edit "$3" insert "$4" "$5"; expect_gate "$1" "$2" FAIL "${6:-}"
}
caser() {   # name gate file old new [ENV=value]: replace old by new, expect the gate to fail
  copy_tree; edit "$3" replace "$4" "$5"; expect_gate "$1" "$2" FAIL "${6:-}"
}
if [ $PART = 1 ] && [ $MODE = run ]; then   # the chosen cases, their gates and variants; a gate name without a case is an error
  CHOSEN=$(SELFTEST_MODE=list "$0") || { echo "$CHOSEN"; exit 2; }
  GATES_HERE=$(cut -f1 <<< "$CHOSEN" | sort -u | grep -vx -e build -e bootmark | tr '\n' ' ')
fi
[ $MODE = list ] || echo "gate self-test"
# the unchanged tree in every variant the cases use: it must pass every gate (and it fills the object cache); in a
# run of a part of the cases it must pass their gates
if [ $MODE = run ]; then
  VARIANTS=("" "DEBUG=1" "DEBUG=1 LAB=1"); ONLY=""
  if [ $PART = 1 ]; then
    VARIANTS=(); ONLY=$GATES_HERE
    for v in "release:" "debug:DEBUG=1" "lab:DEBUG=1 LAB=1"; do
      cut -f2 <<< "$CHOSEN" | grep -qx "${v%%:*}" && VARIANTS+=("${v#*:}")
    done
  fi
  n=1; C="$WORK/c001"; mkdir -p "$C/t"; ln -s "$BASE/build" "$C/t/build"; U=$C; mkdir -p "$U/v"; plain_copy "$ROOT" "$BASE"
  for v in "${VARIANTS[@]}"; do
    ( cd "$BASE" && SILMA_GATES_ONLY="$ONLY" make $v gates > "$U/v/${v:-release}.txt" 2>&1 < /dev/null
      echo $? > "$U/v/${v:-release}.rc" ) &
    while [ "$(jobs -rp | wc -l)" -ge "$JOBS" ]; do wait -n; done
  done
  wait
  : > "$U/out.txt"
  for v in "${VARIANTS[@]}"; do
    v=${v:-release}; bad=0
    if [ -z "$ONLY" ]; then [ "$(cat "$U/v/$v.rc")" = 0 ] || bad=1   # (a run of chosen gates never ends with 0)
    else for g in $ONLY; do grep -qE "^  $g +(PASS|INFO)" "$U/v/$v.txt" || bad=1; done; fi
    if [ $bad = 1 ]; then
      echo "  FAIL  unchanged tree ($v): make gates fails, the cases of this variant would prove nothing"
      grep -E '^  \w+ +FAIL' "$U/v/$v.txt" | sed 's/^/        /'; tail -5 "$U/v/$v.txt" | sed 's/^/        /'
      fail=$((fail + 1))
    fi
    cat "$U/v/$v.txt" >> "$U/out.txt"
  done
  finish_case "$U"
fi
case_ "ISP enable cleared"      neverwrite kernel/wdt.c "${T}reg_wr_byte(MCU_IRQ_ROUTE, MCU_IRQ_ROUTE_WDT_IRQ_PRI_INT2 | MCU_IRQ_ROUTE_DDC_IRQ_PRI_INT1);" "${T}reg_wr(0xFF2Eu, 0x10u);"
case_ "VBUS switched on"        neverwrite chip/rl6492/gpio.c "${T}BOARD_PINS_LEVEL_FIRST();" "${T}P3_7 = 1;"
case_ "port pin of the SFR space without a row written" neverwrite chip/rl6492/gpio.c "${T}BOARD_PINS_LEVEL_FIRST();" "${T}__asm__(\"clr${T}0xB6\");"
expect_lines "  the rule of the port pins named" "build/pcb800869/gates/neverwrite.txt" "NW-SFR .*P3.6 = 0, PORT.BITS"
case_ "USB-C power on by an address in another form" neverwrite chip/rl6492/gpio.c "${T}BOARD_PINS_LEVEL_FIRST();" "${T}__asm__(\"setb${T}183\");"
expect_lines "  the write found in the machine code" "build/pcb800869/gates/neverwrite.txt" "NW-SFR .*writes P3.7 in a form the gate does not read"
case_ "USB-C power moved with its whole port by a pop" neverwrite chip/rl6492/gpio.c "${T}BOARD_PINS_LEVEL_FIRST();" "${T}__asm__(\"push${T}acc\"); __asm__(\"pop${T}0xB0\");"
expect_lines "  the byte write named" "build/pcb800869/gates/neverwrite.txt" "NW-SFR .*P3 written as a byte"
case_ "SPC_FNC written (CORE.WRS)" neverwrite chip/rl6492/gpio.c "${T}BOARD_PINS_LEVEL_FIRST();" "${T}SPC_FNC = 0x00u;"
case_ "DPS stepped outside crt0 (inc / dec)" neverwrite chip/rl6492/gpio.c "${T}BOARD_PINS_LEVEL_FIRST();" "${T}DPS++;"
caser "XDATA copy: DPS written after its EA window (NW-DPSWIN)" neverwrite kernel/xcopy.s "${T}mov${T}_EA,c${T}${T}${T}; end of the window: EA as before" "${T}mov${T}_EA,c${T}${T}${T}; end of the window: EA as before
${T}inc${T}_DPS
${T}dec${T}_DPS"
case_ "MOVX @R0 outside the core test page routine (RI)" neverwrite chip/rl6492/gpio.c "${T}BOARD_PINS_LEVEL_FIRST();" "${T}*(volatile __pdata uint8_t *)0x80u = 0u;"
expect_lines "  the constant page offset named" "build/pcb800869/gates/neverwrite.txt" "RI .*chip_rl6492_gpio.*a constant page offset"
case_ "MOVX @R0 in hand-written assembly (RI)" neverwrite kernel/crt0.s "${T}mov${T}0x92,#(s_PSEG >> 8)${T}; MPAGE: the paged XDATA page (PDATA), never changed after" "${T}movx${T}a,@r0"
expect_lines "  the hand-written module named" "build/pcb800869/gates/neverwrite.txt" "RI .*kernel_crt0.*hand-written assembly"
case_ "MPAGE written outside crt0 (NW-MPAGE)" neverwrite chip/rl6492/gpio.c "${T}BOARD_PINS_LEVEL_FIRST();" "${T}__asm__(\"mov${T}0x92,#0x00\");"
expect_lines "  the MPAGE writer named" "build/pcb800869/gates/neverwrite.txt" "NW-MPAGE .*chip_rl6492_gpio"
caser "crt0 without the MPAGE set (NW-MPAGE)" neverwrite kernel/crt0.s "${T}mov${T}0x92,#(s_PSEG >> 8)${T}; MPAGE: the paged XDATA page (PDATA), never changed after
" ""
expect_lines "  the missing MPAGE set named" "build/pcb800869/gates/neverwrite.txt" "NW-MPAGE .*crt0 must set MPAGE = 0xE8"
case_ "flash engine written"    neverwrite kernel/wdt.c "${T}reg_wr_byte(WDT_THR_H, WDT_THR_H_THR_H_MAX | WDT_THR_H_MASK_H_NONE);" "${T}reg_wr(0xFF6Fu, 0x80u);"
case_ "soft reset outside reset paths" neverwrite kernel/wdt.c "${T}reg_wr_byte(WDT_THR_L, WDT_THR_L_WATCHDOG_TIMER_THRESHOLD_MAX);" "${T}reg_wr(0xFFEEu, 0x46u);"
case_ "register not in the spec" speccov kernel/wdt.c "${T}reg_wr_byte(WDT_THR_L, WDT_THR_L_WATCHDOG_TIMER_THRESHOLD_MAX);" "${T}reg_wr(0xFFA0u, 0x01u);"
# the register model (spec/chip/README.md): a generated header that differs from a fresh generation; a register whose
# specified bits are all RO written; through the field helpers of hal/reg.h an RO field, a W1C field through the
# generic write and a constant outside its field do not compile
caser "generated header stale" gen spec/chip/rl6492/regs.tsv "AUX power-saving mode: bit 7" "AUX power-saving mode, bit 7"
expect_lines "  the stale file named" "build/pcb800869/gates/gen.txt" "GEN-STALE chip/rl6492/fields.h"
case_ "RO register written"     access kernel/wdt.c "${T}reg_wr_byte(WDT_THR_L, WDT_THR_L_WATCHDOG_TIMER_THRESHOLD_MAX);" "${T}reg_wr(0x9DA2u, 0x00u);"
expect_lines "  the register named" "build/pcb800869/gates/access.txt" "ACC-RO +0x9DA2"
caser "register access in a sequence note" seqlint spec/chip/rl6492/seq/link_training.tsv "then step 46a, then step 48" "then RMW P9C_0D mask 0x10 value 0x10, then step 48"
caser "timing bound in a sequence note" seqlint spec/chip/rl6492/seq/clock_run.tsv "(before S2.0 the bound was free text here)" "(the steps run back to back)"
# step tables (S2.1c): a table row is a write of the function that runs the table (tools/gates/seqsites.py). The
# generator refuses such rows in a sequence file, so the row is added to the table data after the C tables are rendered:
# seq_tables.c/.h stay fresh, seq_tables.json carries the row (and the hash of the edited generator) and the gate
# must refuse it. The row goes in after the set loop (2026-12-15: since the DP variant 615fd94 the loop renders each
# set itself; the old anchor "render(tables)" was gone, so every seqrow case tested an unedited tree).
seqrow() {   # name gate report pattern python-dict-items: one extra row in the first table, the gate must fail
  copy_tree
  edit tools/gen_seq.py insert "            linked += [stem + '.h', stem + '.c']" "    tables[0]['steps'].append(dict(tables[0]['steps'][0], step='99', $5))"
  expect_gate "$1" "$2" FAIL
  expect_lines "  the row named" "build/pcb800869/gates/$3" "$4"
}
seqrow "table row: never-write register"   neverwrite neverwrite.txt "NW-REFUSE +table .* 0x1040" "op='W', addr=0x1040, mask=255, value=0"
seqrow "table row: function-scoped rule"   neverwrite neverwrite.txt "NW-FUNCS +table .* 0x01E0" "op='W', addr=0x01E0, mask=255, value=0"
seqrow "table row: value rule (amplifier mute)" neverwrite neverwrite.txt "NW-VALUE +table .* 0x00 written to 0xFE24" "op='W', addr=0xFE24, mask=255, value=0"
seqrow "table row: read-modify-write rule" neverwrite neverwrite.txt "NW-RMW +table .* 0x8006" "op='W', addr=0x8006, mask=255, value=0"
seqrow "table row: read-modify-write of other bits" neverwrite neverwrite.txt "NW-RMW +table .* 0x1045" "op='RMW', addr=0x1045, mask=7, value=0"
seqrow "table row: write-order rule"      neverwrite neverwrite.txt "NW-ORDER +table .* 0xFE21" "op='W', addr=0xFE21, mask=255, value=0"
seqrow "table row: flash controller FF6x"  neverwrite neverwrite.txt "NW-REFUSE +table .* 0xFF6F" "op='W', addr=0xFF6F, mask=255, value=0"
seqrow "table row: unknown address"        speccov    speccov.txt    "SEQ.*0x6F55"                  "op='W', addr=0x6F55, mask=255, value=0"
seqrow "table row: RO register"            access     access.txt     "ACC-RO +0x9DA2 .*table"       "op='W', addr=0x9DA2, mask=255, value=0"
seqrow "table row: interrupt-written register" threads threads.txt   "ISR-SEQ .*0xFF2E"             "op='W', addr=0xFF2E, mask=255, value=0x18"
seqrow "table row: RAM"                    maskwin    maskwin.txt    "MASK-SEQ .*0xD800"            "op='W', addr=0xD800, mask=255, value=0"
seqrow "table step with max_gap_us"        neverwrite neverwrite.txt "SEQ-TIMING .*max_gap_us 20"   "max_gap_us='20'"
caser "seq_tables.json missing" neverwrite Makefile '--check --json $@' '--check --json $@ && rm -f $@'
expect_lines "  the file named" "build/pcb800869/gates/neverwrite.txt" "SEQ-MISSING"
FLD="#include \"chip/rl6492/fields.h\""
copy_tree; edit kernel/sched.c insert "static uint8_t PDATA mode;" "$FLD
void silma_selftest_ro(void) { reg_fwr(EDPTX_AUX_FSM_FSM, 1u); }"
expect_stop "RO field written through reg_fwr" "EDPTX_AUX_FSM_FSM_WR_OK" gates
copy_tree; edit kernel/sched.c insert "static uint8_t PDATA mode;" "$FLD
void silma_selftest_w1c(void) { reg_fwr(EDPTX_AUX_EVENT_DONE, 1u); }"
expect_stop "W1C field through the generic write" "EDPTX_AUX_EVENT_DONE_WR_OK" gates
copy_tree; edit kernel/sched.c insert "static uint8_t PDATA mode;" "$FLD
void silma_selftest_range(void) { reg_fwr(EDPTX_AUX_PHYINT_EN, 2u); }"
expect_stop "constant outside its field" "incomplete type" gates
# a failed STATIC_ASSERT (port/compiler.h): for SDCC alone it is only a warning; the bare keyword is refused
copy_tree; edit kernel/sched.c insert "static uint8_t PDATA mode;" "STATIC_ASSERT(sizeof(mode) == 2u, \"planted\");"
expect_stop "failed STATIC_ASSERT" "Size of array 'silma_static_assert' is negative" gates
copy_tree; edit kernel/sched.c insert "static uint8_t PDATA mode;" "_Static_assert(sizeof(mode) == 1u, \"bare\");"
expect_stop "_Static_assert without the macro" "poisoned \"_Static_assert\"" gates
case_ "main reaches handler code" threads kernel/init.c "${T}k_post(SVC_STATUS, EV_START);" "${T}if (k_cur_ev == 0xEEu) { extern void int2_crash(void); int2_crash(); }"
case_ "initialised RAM data"    image kernel/sched.c "static uint8_t PDATA mode;" "uint8_t XDATA silma_selftest_init = 5u;"
# the limit of the whole release image and the TEMPORARY waiver rows of budget.toml (DEC-083): the release
# image against a lowered limit fails; a waiver row for it passes under its cap (WARN) and fails above it;
# the WAIVER checks fail a duplicate row, a missing cap, a cap at the limit and a past expires_on.
# MB = the board's line of [image.limit_bytes] as budget.toml has it now (read, not repeated here: a raised number would
# leave these cases editing nothing)
MB=$(grep -m1 '^pcb800869 = [0-9]*$' "$ROOT/budget.toml")
caser "release image over the limit of its board" image budget.toml "$MB" "pcb800869 = 20000"
expect_lines "  the whole image named" "build/pcb800869/gates/image.txt" "FAIL CODE .* exceed the whole release image budget of 20000"
# memory budget (spec/build/memory_margin.tsv): an area past its limit fails the gate memory (the HICODE limit of
# budget.toml lowered to 0x8100, below the HICODE end of every build: the link itself takes its limit from the
# Makefile, so only this gate sees the lowered one), with the bytes over in its report
copy_tree; edit budget.toml replace "hicode_end = 0xFDFF" "hicode_end = 0x8100"
expect_gate "HICODE past its limit" memory FAIL
expect_lines "  the area named" "build/pcb800869/gates/memory.txt" "FAIL hicode .*limit 0x8100: -[0-9]* bytes free"
copy_tree; edit budget.toml replace "$MB" "pcb800869 = 20000"
edit budget.toml replace "[areas]" "[[waiver]]
variant = \"pcb800869\"
cap = 400000
reason = \"gate self-test\"
expires_on = \"2099-12-31\"

[areas]"
expect_gate "waived image under its cap" image PASS
expect_lines "  the waiver named" "build/pcb800869/gates/image.txt" "WARN CODE .* under the TEMPORARY waiver \\(cap 400000"
copy_tree; edit budget.toml replace "$MB" "pcb800869 = 20000"
edit budget.toml replace "[areas]" "[[waiver]]
variant = \"pcb800869\"
cap = 20001
expires_on = \"2099-12-31\"

[areas]"
expect_gate "waived image above its cap" image FAIL
# WAIVER (review of the beta-1 size budget): a second row for one variant, a missing cap, a cap at the budget, a past expires_on
copy_tree; edit budget.toml replace "$MB" "pcb800869 = 20000"
edit budget.toml replace "[areas]" "[[waiver]]
variant = \"pcb800869\"
cap = 400000
expires_on = \"2099-12-31\"
[[waiver]]
variant = \"pcb800869\"
cap = 400000
expires_on = \"2099-12-31\"

[areas]"
expect_gate "two waiver rows for one variant" image FAIL
expect_lines "  the WAIVER line" "build/pcb800869/gates/image.txt" "FAIL WAIVER .* one row per variant"
copy_tree; edit budget.toml replace "$MB" "pcb800869 = 20000"
edit budget.toml replace "[areas]" "[[waiver]]
variant = \"pcb800869\"
reason = \"gate self-test\"
expires_on = \"2099-12-31\"

[areas]"
expect_gate "waiver row without a cap" image FAIL
expect_lines "  the WAIVER line" "build/pcb800869/gates/image.txt" "FAIL WAIVER .* cap None must be an integer above"
copy_tree; edit budget.toml replace "$MB" "pcb800869 = 20000"
edit budget.toml replace "[areas]" "[[waiver]]
variant = \"pcb800869\"
cap = 20000
expires_on = \"2099-12-31\"

[areas]"
expect_gate "waiver cap at the budget" image FAIL
expect_lines "  the WAIVER line" "build/pcb800869/gates/image.txt" "FAIL WAIVER .* cap 20000 must be an integer above"
copy_tree; edit budget.toml replace "$MB" "pcb800869 = 20000"
edit budget.toml replace "[areas]" "[[waiver]]
variant = \"pcb800869\"
cap = 400000
expires_on = \"2099-12-31\"

[areas]"
expect_gate "waiver past its expires_on" image FAIL "SILMA_GATE_TODAY=2100-01-01"
expect_lines "  the WAIVER line" "build/pcb800869/gates/image.txt" "FAIL WAIVER .* waiver expired on 2099-12-31"
# WAIVER (code-form review of the beta-1 size budget): a malformed SILMA_GATE_TODAY and a row naming no build variant fail
copy_tree; edit budget.toml replace "$MB" "pcb800869 = 20000"
edit budget.toml replace "[areas]" "[[waiver]]
variant = \"pcb800869\"
cap = 400000
expires_on = \"2099-12-31\"

[areas]"
expect_gate "malformed SILMA_GATE_TODAY" image FAIL "SILMA_GATE_TODAY=tomorrow"
expect_lines "  the WAIVER line" "build/pcb800869/gates/image.txt" "FAIL WAIVER .* SILMA_GATE_TODAY 'tomorrow' must be an ISO date"
copy_tree
edit budget.toml replace "[areas]" "[[waiver]]
variant = \"pcb800869-debgu-lab\"
cap = 400000
expires_on = \"2099-12-31\"

[areas]"
expect_gate "waiver row naming no build variant" image FAIL
expect_lines "  the WAIVER line" "build/pcb800869/gates/image.txt" "FAIL WAIVER .* variant 'pcb800869-debgu-lab' is no build variant"
case_ "bit complement"          bitnot kernel/sched.c "
${T}for (;;) {
${T}${T}t0 = k_now16();" "${T}${T}if (~k_dbg_hold) { t0 = 0u; }"
case_ "plain char compared"     signedchar kernel/sched.c "void k_set_mode(uint8_t m)
{" "${T}{ char c = (char)m; if (c > 5) { m = 0u; } }"
PRIVPATH="/ho""me/someone/x"     # split so that this file itself stays clean
case_ "blocked private path"    cleanroom spec/seq/README.md "## Columns" "see $PRIVPATH"
case_ "vendor kit named in spec"  cleanroom spec/seq/README.md "## Columns" "read in the S""DK"
# ratchets (tools/gates/ratchet.counts): one more raw literal in a register call, a conditional inside a function
# body, a chip/ include in a service file
# (a whole-byte literal value is not counted here; rawreg counts the rest, here a literal reg_upd mask)
case_ "raw mask in a register call" rawreg kernel/wdt.c "${T}reg_wr_byte(WDT_THR_L, WDT_THR_L_WATCHDOG_TIMER_THRESHOLD_MAX);" "${T}reg_upd(0xFFAEu, 0x0Fu, REG_FIELDS_OFF);"
case_ "conditional in a function body" ifbody kernel/sched.c "void k_set_mode(uint8_t m)
{" "#ifdef SILMA_SELFTEST_NEVER
${T}m = 0u;
#endif"
case_ "chip include in a service" layer svc/svc_led.c '#include "kernel/kshared.h"' '#include "chip/rl6492/fields.h"'
case_ "declared function without kernel-doc" kdoc hal/delay.h "void hal_delay_cal(uint16_t period);" "void silma_selftest(uint8_t n);"
caser "step shorthand in a comment" stepref ip/hdmi_rx/clkdet.c "/* no watchdog action */" "/* #""4: no watchdog action */"
caser "sequence key in a comment" stepref ip/hdmi_rx/clkdet.c "/* no watchdog action */" "/* a0""9: no watchdog action */"
caser "spec path that does not exist" stepref ip/hdmi_rx/clkdet.c "see seq/" "see seq/no_such_"
caser "private design section number" stepref svc/svc_hdmi_learn.h "(design:cdr-learning," "(design 4.""6b,"
caser "design note without a heading" stepref svc/svc_hdmi_learn.h "(design:cdr-learning," "(design:no-such-note,"
caser "private trace step id" stepref svc/svc_hdmi_learn.h "(design:cdr-learning," "(seq H""13.29,"
caser "private review id" stepref svc/svc_hdmi_learn.h "(design:cdr-learning," "(R-M1B""-15,"
caser "private stage label" stepref svc/svc_hdmi_learn.h "(design:cdr-learning," "(G.""learn,"
caser "kernel-doc names another parameter" kdoc hal/delay.h " * @period: Timer2 counts" " * @counts: Timer2 counts"
# an address-named macro reaches a service through a block header without any chip/ include or register call
# (svc_led.c dropped its hal/gpio.h include in 8a3dea6d: the case brings it back itself). The case takes the name away
# from the second chip itself: its register table grows, and a name it has too would prove nothing
copy_tree; edit svc/svc_led.c replace '#include "hal/led_soft.h"' '#include "hal/led_soft.h"
#include "hal/gpio.h"
extern uint8_t XDATA silma_selftest[EDPTX_ML_PAT_PAT_MASK];'
edit chip/rl6432/fields.h replace "#define EDPTX_ML_PAT_PAT_MASK " "#define EDPTX_ML_PAT_PAT_GONE_MASK "
expect_gate "address name in a service" chipcompile FAIL
expect_lines "  service and name shown" "build/pcb800869/gates/chipcompile.txt" "svc/svc_led.c.*EDPTX_ML_PAT_PAT_MASK"
# never-write gate: DPTR arithmetic (SDCC writes 'dec dpl' for FF2E right after FF2F), unresolved writes beside
# never-write registers, the SCL-hold path rules, P3.7 from the carry
case_ "FF2E reached by dec dpl" neverwrite kernel/wdt.c "${T}reg_wr_byte(MCU_IRQ_ROUTE, MCU_IRQ_ROUTE_WDT_IRQ_PRI_INT2 | MCU_IRQ_ROUTE_DDC_IRQ_PRI_INT1);" "${T}reg_wr(0xFF2Fu, 0x00u);
${T}reg_wr(0xFF2Eu, 0x10u);"
case_ "unresolved write beside never-write registers" neverwrite kernel/wdt.c "${T}reg_wr_byte(WDT_THR_H, WDT_THR_H_THR_H_MAX | WDT_THR_H_MASK_H_NONE);" "${T}{ static volatile uint8_t XDATA * XDATA selftest_p; *selftest_p = 0x10u; }"
# a static object at a fixed address: its name is only an equate of its module. In a function without another never-write
# register, where an address the gate cannot follow is no finding. The link refuses such an object too (tools/fixed_map.py,
# tests/host/test_fixed_map.py): here it only reports it, so that the gate has an image to judge
map_reports() { copy_tree; edit tools/fixed_map.py replace "return 1 if bad else 0" "return 0"; }
map_reports
edit kernel/sched.c insert "${T}max_pass = 0u;" "${T}{ static volatile uint8_t XDATA __at(0xFF6Fu) selftest_reg; selftest_reg = 0x80u; }"
expect_gate "static object at a never-write register" neverwrite FAIL
expect_lines "  the register named" "build/pcb800869/gates/neverwrite.txt" "NW-REFUSE .*_k_init.*0xFF6F"
map_reports
edit kernel/sched.c insert "${T}max_pass = 0u;" "${T}{ static volatile uint8_t XDATA __at(0xFF60u) selftest_regs[16]; selftest_regs[TL0 & 15u] = 0u; }"
expect_gate "static array over never-write registers" neverwrite FAIL
expect_lines "  the range named" "build/pcb800869/gates/neverwrite.txt" "NW-RANGE .*_k_init.*R1.FLASH"
caser "crash path without the SCL release" neverwrite kernel/isr_int2_wdt.c "${T}reg_wr(DDC_CH1_CTRL2_REG, DDC_CH1_CTRL2_ISP_EN_ON | DDC_CH1_CTRL2_DDCCI_EN_ON);
${T}EXIF &= (uint8_t)(U8_MAX ^ SFR_EXIF_IE2_MASK); /* clear the INT2 request */" "${T}EXIF &= (uint8_t)(U8_MAX ^ SFR_EXIF_IE2_MASK);        /* clear the INT2 request */"
caser "crash path writes before the release" neverwrite kernel/isr_int2_wdt.c "${T}reg_wr(DDC_CH1_CTRL2_REG, DDC_CH1_CTRL2_ISP_EN_ON | DDC_CH1_CTRL2_DDCCI_EN_ON);
${T}EXIF &= (uint8_t)(U8_MAX ^ SFR_EXIF_IE2_MASK); /* clear the INT2 request */" "${T}reg_wr(0xFFEBu, 0x90u);
${T}reg_wr(0xFF2Eu, 0x18u);
${T}EXIF &= (uint8_t)(U8_MAX ^ SFR_EXIF_IE2_MASK);        /* clear the INT2 request */"
caser "deliberate reset parks before the release" neverwrite kernel/bootrec.c "${T}reg_wr(DDC_CH1_CTRL2_REG, DDC_CH1_CTRL2_ISP_EN_ON | DDC_CH1_CTRL2_DDCCI_EN_ON);
${T}/* debug slave interrupts off (rule R4) */" "${T}/* debug slave interrupts off (rule R4) */"
# the park address 0xFE (OF-PARK) only in the park paths; the crash path parks only after the SCL release
case_ "park address outside the park paths" neverwrite kernel/wdt.c "${T}reg_wr_byte(WDT_THR_L, WDT_THR_L_WATCHDOG_TIMER_THRESHOLD_MAX);" "${T}reg_wr(0xFF23u, 0xFEu);"
caser "crash path parks the address before the release" neverwrite kernel/isr_int2_wdt.c "${T}reg_wr(DDC_CH1_CTRL2_REG, DDC_CH1_CTRL2_ISP_EN_ON | DDC_CH1_CTRL2_DDCCI_EN_ON);
${T}EXIF &= (uint8_t)(U8_MAX ^ SFR_EXIF_IE2_MASK); /* clear the INT2 request */" "${T}reg_wr(0xFF23u, 0xFEu);
${T}reg_wr(0xFF2Eu, 0x18u);
${T}EXIF &= (uint8_t)(0xFFu ^ SFR_EXIF_IE2_MASK);        /* clear the INT2 request */"
caser "INT1 returns with SCL held" neverwrite kernel/isr_exint1.c "${T}reg_wr(MCU_SCA_IND_ADDR_REG, s_sca_ind_addr_save);
${T}CEC_ISR_SLIP();
}" "${T}if (d_cmd == 0x77u) {
${T}${T}reg_wr(0xFF2Eu, 0x19u);
${T}}
${T}reg_wr(MCU_SCA_IND_ADDR_REG, s_sca_ind_addr_save);
${T}CEC_ISR_SLIP();
}"
# coding rule 6 on the generated code: a 16-bit read of the handler's check-in age with nothing masked, a tick read
# by a function that is not an audited re-reader, the main loop masking Timer2 (an MCU halt there would count as a
# crash: verification 2026-12-06, round 3), the re-read order of kernel/tick.s broken in two ways, a stale allowlist
case_ "16-bit handler value read unmasked" maskwin kernel/sched.c "void k_set_mode(uint8_t m)
{" "${T}if (k_age == 0x1234u) { m = 0u; }"
case_ "tick read outside the re-readers" maskwin kernel/sched.c "void k_set_mode(uint8_t m)
{" "${T}if (k_tick[2] == k_tick[3]) { m = 0u; }"
case_ "main loop masks Timer2" maskwin kernel/sched.c "void k_set_mode(uint8_t m)
{" "${T}ET2 = 0;
${T}ET2 = 1;"
caser "tick re-read without the second carry-byte read" maskwin kernel/tick.s \
  "${T}mov${T}a,(_k_tick + 0x0002)${T}; carry byte, second read
${T}mov${T}dph,a" "${T}mov${T}a,r7
${T}mov${T}dph,a"
caser "tick byte 0 read before the carry byte" maskwin kernel/tick.s \
  "${T}mov${T}r7,(_k_tick + 0x0002)${T}; carry byte, first read
${T}mov${T}r3,(_k_tick + 0x0003)${T}; low byte
${T}mov${T}r4,_k_tick${T}${T}; byte 0" "${T}mov${T}r4,_k_tick${T}${T}; byte 0
${T}mov${T}r7,(_k_tick + 0x0002)${T}; carry byte, first read
${T}mov${T}r3,(_k_tick + 0x0003)${T}; low byte"
case_ "stale re-read allowlist entry" maskwin tools/gates/maskwin.allow "# generated code, tests/sim/ucsim_tick.py lands a tick at every instruction of each function." "REREAD kernel_tick:k_now99 _k_tick self-test"
# the debug slave's allowlists (review 2026-12-06): poke rows that open the review's registers (the gate must name
# each of them), a poke row on the linker XRAM, a peek row on a scaler page the spec does not specify, a generator
# whose table differs from the one in the image
TSVH="key${T}kind${T}target${T}values${T}reason"
row() { echo "ST.$1${T}allow${T}$2${T}$3${T}self-test"; }
case_ "poke allowlist opens the review registers" dbgallow spec/chip/rl6492/debug/debug_poke_allow.tsv "$TSVH" "$(row 1 MCU:0xFE86..0xFE87 any)
$(row 2 MCU:0xFFF3 any)
$(row 3 MCU:0xFF7C any)
$(row 4 MCU:0xFFEF any)
$(row 5 MCU:0xFFD0..0xFFD4 any)
$(row 6 MCU:0xFFE0 any)
$(row 7 MCU:0xFDA2 any)"
expect_lines "  each review register named" "build/pcb800869/gates/dbgallow.txt" "PO-NW .* 0xFE86," \
  "PO-NW .* 0xFE87," "PO-NW .* 0xFFF3," "PO-NW .* 0xFF7C," "PO-NW .* 0xFFEF," "PO-NW .* 0xFFD0-0xFFD4," \
  "PO-NW .* 0xFFE0," "PO-NW .* 0xFDA2,"
case_ "poke allowlist on the linker XRAM" dbgallow spec/chip/rl6492/debug/debug_poke_allow.tsv "$TSVH" "$(row 8 XDATA:0xE900..0xE9FF any)"
case_ "peek allowlist on page 39" dbgallow spec/chip/rl6492/debug/debug_peek_allow.tsv "$TSVH" "$(row 9 P39:0x3900..0x39FF -)"
# the release state trail (spec/release_state_trail.tsv, user decision 2026-12-11): a refuse row that splits the
# crash record over two peek entries, so one burst can no longer read it
case_ "peek refuse row splits the release state trail" dbgallow spec/chip/rl6492/debug/debug_peek_allow.tsv "$TSVH" \
  "ST.11${T}refuse${T}XDATA:0xD730${T}-${T}self-test"
expect_lines "  the trail row named" "build/pcb800869/gates/dbgallow.txt" "PK-TRAIL  RT.CRASH"
caser "image table differs from the generated one" dbgallow tools/gen_debug_tables.py \
  "json.dump({'peek': [[f, l, g] for f, l, _, g in pk]" "json.dump({'peek': [[f, l, g] for f, l, _, g in pk[1:]]"
# M1a (spec/edp/debug_panel.md): a row on a group-A page without its gate, and a gate the handler does not test
TSVG="key${T}kind${T}target${T}values${T}gate${T}reason"
case_ "M1a peek row without a gate" dbgallow spec/chip/rl6492/debug/edp/debug_peek_allow_panel.tsv "$TSVG" \
  "ST.10${T}allow${T}P9C:0x9C00..0x9CFF${T}-${T}-${T}self-test"
caser "image table without the gate bytes" dbgallow tools/gen_debug_tables.py \
  "            w('\\t0x%02Xu, 0x%02Xu, 0x%02Xu, 0x%02Xu, 0x%02Xu,   /* %04X-%04X %s */\\n' % (
                f >> 8, f & 0xFF, l >> 8, l & 0xFF, g, f, l, gname(g)))" \
  "            w('\\t0x%02Xu, 0x%02Xu, 0x%02Xu, 0x%02Xu, 0x%02Xu,   /* %04X-%04X %s */\\n' % (
                f >> 8, f & 0xFF, l >> 8, l & 0xFF, 0, f, l, gname(g)))"
# the boot marker (spec/image.md BM1-BM3): the reserve not linked, code or data linked over 0x7000, the packer
# leaving the bytes 0xFF
# (the module lists live in the module table: its row out, mk/modules.mk generated again)
copy_tree; edit spec/build/modules.tsv replace "kernel/bootmark.s${T}main${T}!rl6432${T}kernel assembler, main area; the RL6432 starts without a boot marker (spec/chip/rl6432/boot.tsv)
" ""
regen_modules; expect_gate "boot marker reserve not linked" image FAIL
case_ "constant linked over the boot marker" image kernel/sched.c "static uint8_t PDATA mode;" "const uint8_t CODE __at(0x7000) silma_selftest_over[2] = { 0x12u, 0x34u };"
# B1: the marker sector holds only the marker: a constant placed at 0x7100 (an absolute area the linker accepts)
# fails the image gate; a main area grown past 0x6FFF is a link error
case_ "constant in the marker sector" image kernel/sched.c "static uint8_t PDATA mode;" "const uint8_t CODE __at(0x7100) silma_selftest_sec[2] = { 0x12u, 0x34u };"
expect_lines "  the sector byte named" "build/pcb800869/gates/image.txt" "BOOTMARK the linked image holds 2 byte.* in the marker sector"
# the constant must end past 0x6FFF and should stay below HICODE (0x8000): the release main area ends near 0x5300
# since beta-2 (silma.map CONST end 0x51E7), where 0x1800 bytes still fitted and a later gate failed instead
# (nightly 2026-12-11); 0x2800 ends near 0x7B00. Resize when the main area moves by more than about 0x400
copy_tree; edit kernel/sched.c insert "static uint8_t PDATA mode;" "const uint8_t CODE silma_selftest_big[0x2800] = { 1u };"
expect_stop "main area past 0x6FFF" "main area limit" gates
copy_tree; edit tools/pack.py replace "a.code_limit, a.marker = bt['code_limit'], smark" "a.code_limit, a.marker = bt['code_limit'], None"
expect_build "packer writes no boot marker" bootmark
# B10: the protected ranges of hw/boards/pcb800869.conf (HDCP key, settings): a packer that leaves the HDCP row
# out of the manifest, and a packer without its own range check given a map that protects a bank-0 sector
# (the anchors name the layout L0 packer of main(): pack_l1b() above it holds the same lines; since 87ca188b a bare
# anchor edited the L1b copy only, and both cases tested an unedited L0 packer, nightly 2026-12-19)
copy_tree; edit tools/pack.py replace "fmap['size'],
            'protect': [{'start': '0x%05X' % s, 'size': '0x%X' % n, 'reason': r, 'writer': w}
                        for s, n, r, w in fmap['protect']]}," "fmap['size'],
            'protect': [{'start': '0x%05X' % s, 'size': '0x%X' % n, 'reason': r, 'writer': w}
                        for s, n, r, w in fmap['protect'] if r != 'hdcp_key']},"
expect_build "manifest without the HDCP range" bootmark
copy_tree; edit tools/pack.py replace "    if hit:
        sys.exit('pack: the sector list would write the protected range(s) %s of board %s (%s);" "    if hit and False:
        sys.exit('pack: the sector list would write the protected range(s) %s of board %s (%s);"
edit tools/board_spec.py replace "'protect': sorted(protect)," "'protect': sorted(protect + [(0x3000, 0x1000, 'settings', 'allow')]),"
expect_build "sector list over a protected range" bootmark
case_ "pin 79 (BL_EN) push-pull" neverwrite chip/rl6492/gpio.c "${T}BOARD_PINS_FUNCTIONS();" "${T}reg_wr(0x1033u, 0x01u);"
# a wrong line in the file of the board would get into the code and into the rules: the never-write table stops the build
copy_tree; edit hw/boards/pcb800869.conf replace "pin 78, push-pull, on high" "pin 78, push-pull, on low"
expect_stop "board file turns the panel supply round" "PANEL: 0xFE21: by the file of the board" gates
# a write behind a label in hand-written assembly: the Timer1 handler's level of the backlight enable
caser "backlight handler writes another level" neverwrite kernel/isr_timer1.s "${T}mov${T}a,#BOARD_BL_ON
${T}jc${T}00014\$" "${T}mov${T}a,#0x02
${T}jc${T}00014\$"
expect_lines "  the handler's write named" "build/pcb800869/gates/neverwrite.txt" "NW-VALUE .*_bl_edge_at .*0x02 written to 0xFE23"
# the pin function page (design:pin-park): a pin without a row of its own, a pin with a role in another form
case_ "pin without a never-write row written" neverwrite chip/rl6492/gpio.c "${T}BOARD_PINS_LEVEL_FIRST();" "${T}reg_wr(0x1006u, 0x01u);"
expect_lines "  the range rule named" "build/pcb800869/gates/neverwrite.txt" "NW-REFUSE .*0x1006 .*PIN.UNUSED"
case_ "pin 38 push-pull" neverwrite chip/rl6492/gpio.c "${T}BOARD_PINS_FUNCTIONS();" "${T}reg_wr(0x1017u, 0x01u);"
expect_lines "  the pin's own rule named" "build/pcb800869/gates/neverwrite.txt" "NW-VALUE .*0x1017 .*PIN38"
case_ "pin 38 driven low" neverwrite chip/rl6492/gpio.c "${T}BOARD_PINS_FUNCTIONS();" "${T}reg_wr(0xFE07u, 0x00u);"
expect_lines "  the rule of its level named" "build/pcb800869/gates/neverwrite.txt" "NW-VALUE .*0xFE07 .*HOLD1"
case_ "level of a port pin without a row written" neverwrite chip/rl6492/gpio.c "${T}BOARD_PINS_FUNCTIONS();" "${T}reg_wr(0xFE22u, 0x00u);"
expect_lines "  the rule of the port registers named" "build/pcb800869/gates/neverwrite.txt" "NW-REFUSE .*0xFE22 .*PORT.UNUSED"
copy_tree; edit hw/boards/pcb800869.conf replace "push-pull, show low" "push-pull, show high"
expect_stop "board file shows the display with the other level of the hot plug" "M1B.HPD.SHOWN: 0xFE04: by the file of the board" gates
# M1a panel rules (rows M1A.* of the never-write tables): the backlight or panel VCC switched on outside their one writer,
# FE21 = 0 without FE23 = 1 before it (an off path and M0 phase 02), a handler writing an eDP register, the efuse lock,
# the internal clock select outside the clock set-up, the eDP pin functions with another code
case_ "backlight on outside pnl_bl_on" neverwrite kernel/wdt.c "${T}reg_wr_byte(WDT_THR_L, WDT_THR_L_WATCHDOG_TIMER_THRESHOLD_MAX);" "${T}reg_wr(0xFE23u, 0x00u);"
case_ "panel VCC on outside pnl_vcc_on" neverwrite kernel/wdt.c "${T}reg_wr_byte(WDT_THR_L, WDT_THR_L_WATCHDOG_TIMER_THRESHOLD_MAX);" "${T}reg_wr(0xFE21u, 0x01u);"
caser "power-off without the backlight off first" neverwrite svc/svc_panel.c "${T}/* rule M1A.BL.FIRST: the backlight off before VCC, on this path too */
${T}pnl_bl_pwm_stop();
${T}gpio_backlight_off();
${T}gpio_panel_vcc_off(); /* panel VCC off */" "${T}gpio_panel_vcc_off(); /* panel VCC off */"
expect_lines "  the order rule named" "build/pcb800869/gates/neverwrite.txt" "NW-ORDER .*M1A.BL.FIRST"
caser "phase 02 cuts VCC before the backlight" neverwrite chip/rl6492/gpio.c "${T}BOARD_PINS_LEVELS();" "${T}reg_wr(0xFE21u, 0x00u);
${T}BOARD_PINS_LEVELS();"
# (a register no step table writes: for R_ML_PAT, written by table a06_video_c, the generator refuses first, SEQ-ISR)
caser "INT1 writes a DisplayPort TX register" neverwrite kernel/isr_exint1.c "${T}reg_wr(MCU_SCA_IND_ADDR_REG, s_sca_ind_addr_save);
${T}CEC_ISR_SLIP();
}" "${T}if (d_cmd == 0x77u) {
${T}${T}reg_wr(0x9CB5u, 0x02u);
${T}}
${T}reg_wr(MCU_SCA_IND_ADDR_REG, s_sca_ind_addr_save);
${T}CEC_ISR_SLIP();
}"
expect_lines "  the handler rule named" "build/pcb800869/gates/neverwrite.txt" "NW-ISR .*M1A.ISR"
# backlight PWM (spec/backlight.md): FE23 is open to the Timer1 handler only, nothing else is open to it; the PWM stops
# before every backlight-off write; its code is linked into no LAB or crystal-clock image
caser "backlight PWM not stopped before the backlight goes off" neverwrite svc/svc_panel.c "${T}pnl_bl_pwm_stop(); /* no PWM edge after the write (rule BLD.ORDER) */
" "" DEBUG=1
expect_lines "  the PWM stop rule named" "build/pcb800869-debug/gates/neverwrite.txt" "NW-BLPWM .*pnl_bl_off.*BLD.ORDER"
case_ "backlight PWM started again before the backlight goes off" neverwrite svc/svc_panel.c "${T}pnl_bl_pwm_stop(); /* no PWM edge after the write (rule BLD.ORDER) */" "${T}pnl_bl_pwm_start();" DEBUG=1
expect_lines "  the PWM stop rule named again" "build/pcb800869-debug/gates/neverwrite.txt" "NW-BLPWM .*pnl_bl_off.*BLD.ORDER"
case_ "Timer2 handler writes the backlight enable" neverwrite kernel/isr_timer2.c "${T}EXF2 = 0;" "${T}reg_wr(0xFE23u, 0x00u);" DEBUG=1
expect_lines "  the handler rule and the pin rule named" "build/pcb800869-debug/gates/neverwrite.txt" "NW-ISR .*_isr_timer2.*M1A.ISR" "NW-VALUE .*_isr_timer2.*0xFE23"
case_ "backlight PWM handler writes panel VCC" neverwrite kernel/bl_pwm_run.c "${T}k_bl_in_pulse = 0;" "${T}reg_wr(0xFE21u, 0x00u);" DEBUG=1
expect_lines "  the handler rule named for Timer1" "build/pcb800869-debug/gates/neverwrite.txt" "NW-ISR .*_pulse_count.*0xFE21"
# (a LAB image with the PWM does not link at all: IRAM overlay space, so the crystal-clock image carries the case)
# (the word blpwm of the module table, from which the Makefile takes SILMA_BL_PWM too)
copy_tree; edit tools/gen_modules.py replace "('blpwm', ('!lab !xtal',)," "('blpwm', ('!lab',),"
regen_modules; expect_gate "backlight PWM linked into a crystal-clock image" image FAIL "DEBUG=1 SILMA_CLK_RUN=0"
expect_lines "  the image rule named" "build/pcb800869-debug-xtal/gates/image.txt" "BLPWM .*LAB or crystal-clock"
# OF-VCCGLITCH (hardware review 2026-12-06): the reset paths never write panel VCC (M1A.RST.VCC); crt0 writes the panel
# pins right after its snapshot, backlight first (M1A.CRT0.PINS, M1A.BL.FIRST)
case_ "crash path writes panel VCC" neverwrite kernel/isr_int2_wdt.c "${T}gpio_backlight_off();" "${T}reg_wr(0xFE21u, 0x00u);"
expect_lines "  the handler and reset-path rules named" "build/pcb800869/gates/neverwrite.txt" "NW-ISR .*M1A.ISR" \
  "NW-RSTVCC .*M1A.RST.VCC"
case_ "deliberate reset writes panel VCC" neverwrite kernel/bootrec.c "${T}gpio_backlight_off();" "${T}reg_wr(0xFE21u, 0x00u);"
expect_lines "  the reset-path rule named" "build/pcb800869/gates/neverwrite.txt" "NW-RSTVCC .*_k_reset_deliberate"
caser "crt0 without the pin 78 function" neverwrite kernel/crt0.s "${T}board_pins_safe" "${T}; left out: board_pins_safe
${T}mov${T}dptr,#0xFE23
${T}mov${T}a,#0x01
${T}movx${T}@dptr,a
${T}mov${T}dptr,#0xFE21
${T}mov${T}a,#0x00
${T}movx${T}@dptr,a
${T}mov${T}dptr,#0x1033
${T}mov${T}a,#0x02
${T}movx${T}@dptr,a"
expect_lines "  the crt0 rule named" "build/pcb800869/gates/neverwrite.txt" "NW-CRT0 .*0x1031 = 0x01 missing"
caser "crt0 cuts VCC before the backlight" neverwrite kernel/crt0.s "${T}board_pins_safe" "${T}; left out: board_pins_safe
${T}mov${T}dptr,#0xFE21
${T}mov${T}a,#0x00
${T}movx${T}@dptr,a
${T}mov${T}dptr,#0xFE23
${T}mov${T}a,#0x01
${T}movx${T}@dptr,a
${T}mov${T}dptr,#0x1033
${T}mov${T}a,#0x02
${T}movx${T}@dptr,a
${T}mov${T}dptr,#0x1031
${T}mov${T}a,#0x01
${T}movx${T}@dptr,a"
expect_lines "  crt0 order rules named" "build/pcb800869/gates/neverwrite.txt" "NW-ORDER .*__crt0.*M1A.BL.FIRST" \
  "NW-CRT0 "
case_ "efuse unlock code written" neverwrite kernel/wdt.c "${T}reg_wr_byte(WDT_THR_L, WDT_THR_L_WATCHDOG_TIMER_THRESHOLD_MAX);" "${T}reg_wr(0x24A0u, 0x06u);"
# BL-159: the efuse read itself is proven by value (program enable never 1), and no other function writes its control
caser "efuse read with the program enable" neverwrite ip/edp/edp_phy.c "SYS_EFUSE_CTRL_PGM_OFF | SYS_EFUSE_CTRL_RD_START" "SYS_EFUSE_CTRL_PGM_MASK | SYS_EFUSE_CTRL_RD_START"
expect_lines "  the value proof named" "build/pcb800869/gates/neverwrite.txt" "NW-RMW .*_edptx_efuse_read.*0x24A3.*M1A.EFUSE.PROG"
case_ "efuse control written outside the read" neverwrite kernel/wdt.c "${T}reg_wr_byte(WDT_THR_L, WDT_THR_L_WATCHDOG_TIMER_THRESHOLD_MAX);" "${T}reg_upd(0x24A3u, 0x01u, 0x00u);"
case_ "efuse address other than the drive byte" neverwrite ip/edp/edp_phy.c "${T}reg_wr(SYS_EFUSE_ADDR_REG, SYS_EFUSE_ADDR_ADDR_DRIVE_BYTE);" "${T}reg_wr(SYS_EFUSE_ADDR_REG, 0x00u);"
# BL-159b: the DEBUG eFuse dump (C5 4C) runs the same read: its program enable is proven 0 by value as well, and the
# efuse lock code stays refused in it
caser "efuse dump with the program enable" neverwrite ip/edp/edp_efuse_dbg.c "SYS_EFUSE_CTRL_PGM_OFF | SYS_EFUSE_CTRL_RD_START" "SYS_EFUSE_CTRL_PGM_MASK | SYS_EFUSE_CTRL_RD_START" DEBUG=1
expect_lines "  the dump's value proof named" "build/pcb800869-debug/gates/neverwrite.txt" "NW-RMW .*_edptx_efuse_dump.*0x24A3.*M1A.EFUSE.PROG"
case_ "efuse dump writes the unlock code" neverwrite ip/edp/edp_efuse_dbg.c "${T}reg_wr(SYS_EFUSE_ADDR_REG, addr);" "${T}reg_wr(0x24A0u, 0x06u);" DEBUG=1
case_ "internal clock select outside the clock set-up" neverwrite kernel/wdt.c "${T}reg_wr_byte(WDT_THR_L, WDT_THR_L_WATCHDOG_TIMER_THRESHOLD_MAX);" "${T}reg_upd(0x0022u, 0x04u, 0x00u);"
caser "eDP lane pin with another function" neverwrite ip/edp/edp_clk.c "${T}reg_wr(SYS_PIN67_FN_REG, SYS_PIN67_FN_FN_EDP_LANE);" "${T}reg_wr(0x1029u, 0x01u);"
case_ "VBUS from a computed bit" neverwrite chip/rl6492/gpio.c "${T}BOARD_PINS_LEVEL_FIRST();" "${T}P3_7 = (reg_rd(0xFE05u) & 0x01u) != 0u;"
# round 3 (spec/edp/aux_cmu_findings.md): the GDI clock and the ADC bandgap only in their writers and only as the proven
# read-modify-write with the rule's mask and value (rule kind rmw: M1A.GDICLK, M1A.ADCBG)
case_ "GDI clock outside its two writers" neverwrite kernel/wdt.c "${T}reg_wr_byte(WDT_THR_L, WDT_THR_L_WATCHDOG_TIMER_THRESHOLD_MAX);" "${T}reg_upd(0x8006u, 0x10u, 0x10u);"
expect_lines "  the writer rule named" "build/pcb800869/gates/neverwrite.txt" "NW-FUNCS .*0x8006.*M1A.GDICLK"
caser "GDI clock set-up with the crystal" neverwrite ip/edp/edp_clk.c "${T}reg_upd(CLK_GDI_REG, CLK_GDI_SEL_MASK | CLK_GDI_DIV_MASK,
${T}${T}CLK_GDI_SEL_M2PLL | CLK_GDI_DIV_DIV_13);" "${T}reg_upd(0x8006u, 0x1Fu, 0x0Du);"
expect_lines "  the value proof named" "build/pcb800869/gates/neverwrite.txt" "NW-RMW .*_edp_gdiclk_select.*0x8006"
caser "GDI clock written whole" neverwrite ip/edp/edp_clk.c "${T}reg_upd(CLK_GDI_REG, CLK_GDI_SEL_MASK | CLK_GDI_DIV_MASK,
${T}${T}CLK_GDI_SEL_M2PLL | CLK_GDI_DIV_DIV_13);" "${T}reg_wr(0x8006u, 0x1Du);"
caser "end of the group A power-up clears the divider too" neverwrite ip/edp/edp_clk.c "${T}/* GDI clock from the crystal */
${T}reg_upd(CLK_GDI_REG, CLK_GDI_SEL_MASK, CLK_GDI_SEL_XTAL);" "${T}/* GDI clock from the crystal */
${T}reg_upd(0x8006u, 0x1Fu, 0x00u);"
caser "ADC bandgap mask widened" neverwrite ip/edp/edp_clk.c "${T}reg_upd(VGA_ADC_POWER_REG, VGA_ADC_POWER_BG_MASK | VGA_ADC_POWER_LDO_PULL_MASK,
${T}${T}VGA_ADC_POWER_BG_ON | VGA_ADC_POWER_LDO_PULL_OFF);" "${T}reg_upd(0x00C6u, 0x1Fu, 0x08u);"
# the analog input (spec/vga/README.md "Never-write rules that a VGA image changes"): its converter bits stay closed in every
# image without the driver, in an image with it (PARTS=+vga) they are the driver's only, and the bandgap is not the driver's
case_ "ADC converter bits written without the analog input's driver" neverwrite kernel/wdt.c "${T}reg_wr_byte(WDT_THR_L, WDT_THR_L_WATCHDOG_TIMER_THRESHOLD_MAX);" "${T}reg_upd(0x00C6u, 0xE7u, 0xC7u);"
expect_lines "  the writer rule named" "build/pcb800869/gates/neverwrite.txt" "NW-FUNCS .*0x00C6.*M1A.ADCBG"
case_ "ADC converter bits written outside the analog input's driver" neverwrite kernel/wdt.c "${T}reg_wr_byte(WDT_THR_L, WDT_THR_L_WATCHDOG_TIMER_THRESHOLD_MAX);" "${T}reg_upd(0x00C6u, 0xE7u, 0xC7u);" PARTS=-usb-c,+vga
expect_lines "  the writer rule named" "build/pcb800869-vga/gates/neverwrite.txt" "NW-FUNCS .*0x00C6.*M1A.ADCBG"
caser "the analog input's driver takes the bandgap off" neverwrite ip/vga/vga_adc.c "${T}${T}REG_FIELDS_OFF);" "${T}${T}REG_FIELDS_OFF); reg_upd(VGA_ADC_POWER_REG, 0xFFu, REG_FIELDS_OFF);" PARTS=-usb-c,+vga
expect_lines "  the value proof named" "build/pcb800869-vga/gates/neverwrite.txt" "NW-RMW .*_vga_adc_off.*0x00C6"
caser "another function writes the EDID of the analog input" neverwrite ip/vga/vga_sync.c "vga_seq(VGA_SEQ_SYNC_OFF);" "vga_seq(VGA_SEQ_SYNC_OFF); REG8(DDC_RAM_VGA_REG + 3u) = 0u;" PARTS=-usb-c,+vga
expect_lines "  the window rule named" "build/pcb800869-vga/gates/neverwrite.txt" "NW-WINDOW .*0xE003.*EDID.RAM"
# LAB builds (spec/edp/lab.md): the option registers only from the option step with the vendor values; the LAB write
# table only on the allowed eDP registers and bits; the LAB block never poke scratch; the table in the image the
# generated one; no LAB code in other images; LAB=1 only with DEBUG=1
LABENV="DEBUG=1 LAB=1"
LBG="build/pcb800869-debug-lab/gates"
caser "LAB option step with another clock value" neverwrite ip/lab/lab_hw.c "${T}reg_upd(CLK_SYNCPROC_DIV_REG, CLK_SYNCPROC_DIV_DIV_MASK, CLK_SYNCPROC_DIV_DIV_M2PLL_DIV13);" "${T}reg_upd(0x4006u, 0x1Fu, 0x0Du);" "$LABENV"
case_ "LAB option register outside the option step" neverwrite svc/svc_lab.c "void lab_cmd_end(uint8_t st)
{" "${T}reg_wr(0x1000u, 0x00u);" "$LABENV"
caser "LAB row with the CMU power bit" dbgallow spec/chip/rl6492/debug/edp/debug_lab_write_allow.tsv "LW.55.00${T}P55:0x5500${T}0x80" "LW.55.00${T}P55:0x5500${T}0x88" "$LABENV"
expect_lines "  the bit rule named" "$LBG/dbgallow.txt" "LW-BITS .*0x5500"
case_ "LAB row on the watchdog enable" dbgallow spec/chip/rl6492/debug/edp/debug_lab_write_allow.tsv "key${T}target${T}mask${T}mode${T}gate${T}reason" "LW.38.D5${T}P38:0x38D5${T}0x80${T}rmw${T}GA${T}self-test" "$LABENV"
expect_lines "  the register rule named" "$LBG/dbgallow.txt" "LW-ONLY .*0x38D5"
case_ "LAB row on a DDC pin function" dbgallow spec/chip/rl6492/debug/edp/debug_lab_write_allow.tsv "key${T}target${T}mask${T}mode${T}gate${T}reason" "LW.10.40${T}P10:0x1040${T}0x0F${T}rmw${T}GA${T}self-test" "$LABENV"
expect_lines "  page and never-write rules named" "$LBG/dbgallow.txt" "LW-PAGE .*0x1040" "LW-NW .*0x1040.*R1.PIN.DDC1_SCL"
caser "LAB block left as poke scratch" dbgallow spec/chip/rl6492/debug/edp/debug_poke_allow_lab.tsv "PO.NO.LABBLK${T}refuse${T}XDATA:0xD8C0..0xD8FF" "PO.NO.LABBLK${T}refuse${T}XDATA:0xD8C0..0xD8C0" "$LABENV"
expect_lines "  the poke rule named" "$LBG/dbgallow.txt" "LW-POKE .*0xD8C1-0xD8FF"
case_ "LAB poke row on the KSV port" dbgallow spec/chip/rl6492/debug/edp/debug_poke_allow_lab.tsv "$TSVG" "$(row 20 P02:0x02C4 "any${T}GA")" "$LABENV"
expect_lines "  the port rule named" "$LBG/dbgallow.txt" "PO-NW .*0x02C4.*M1B.HDCP.PORT"
caser "LAB poke row over the other HDCP event flags" dbgallow spec/chip/rl6492/debug/edp/debug_poke_allow_lab.tsv "P02:0x02A9${T}0x00, 0x10, 0x80, 0x90" "P02:0x02A9${T}any" "$LABENV"
expect_lines "  the flags rule named" "$LBG/dbgallow.txt" "PO-NW .*0x02A9.*M1B.HDCP.FLAGS"
case_ "key port poke row in a DEBUG build" dbgallow spec/chip/rl6492/debug/debug_poke_allow.tsv "$TSVH" "$(row 21 P02:0x02C1 any)" "DEBUG=1"
expect_lines "  the key rule named" "build/pcb800869-debug/gates/dbgallow.txt" "PO-NW .*0x02C1.*M1B.HDCP.KEY"
caser "LAB image table differs from the generated one" dbgallow tools/gen_debug_tables.py "r['addr'] >> 8, r['addr'] & 0xFF, r['mask'], r['mode'], r['gate'], r['key']" "r['addr'] >> 8, r['addr'] & 0xFF, 0xFF, r['mode'], r['gate'], r['key']" "$LABENV"
caser "LAB CDR row over the termination lane enables" dbgallow spec/chip/rl6492/debug/video/lab_write_cdr.tsv "LW.1D.17${T}P1D:0x1D17${T}RXPHY_TERM_P0${T}0xF0" "LW.1D.17${T}P1D:0x1D17${T}RXPHY_TERM_P0${T}0xFF" "$LABENV"
expect_lines "  the bit rule named" "$LBG/dbgallow.txt" "LC-BITS .*0x1D17"
caser "LAB CDR row over the bandgap and bias bits" dbgallow spec/chip/rl6492/debug/video/lab_write_cdr.tsv "LW.1D.14${T}P1D:0x1D14${T}RXPHY_BANDGAP${T}0x03" "LW.1D.14${T}P1D:0x1D14${T}RXPHY_BANDGAP${T}0x0F" "$LABENV"
expect_lines "  the bit rule named" "$LBG/dbgallow.txt" "LC-BITS .*0x1D14"
caser "LAB CDR row over the error-correction debug select" dbgallow spec/chip/rl6492/debug/video/lab_write_cdr.tsv "LW.02.B7${T}P02:0x02B7${T}HDMIRX_ERR_CORR${T}0xE0" "LW.02.B7${T}P02:0x02B7${T}HDMIRX_ERR_CORR${T}0xFF" "$LABENV"
expect_lines "  the bit rule named" "$LBG/dbgallow.txt" "LC-BITS .*0x02B7"
caser "LAB CDR row on another page-02 register" dbgallow spec/chip/rl6492/debug/video/lab_write_cdr.tsv "LW.02.B7${T}P02:0x02B7${T}HDMIRX_ERR_CORR" "LW.02.B7${T}P02:0x02B8${T}HDMIRX_ERR_CORR" "$LABENV"
expect_lines "  the register rule named" "$LBG/dbgallow.txt" "LC-ONLY .*0x02B8"
case_ "LAB code in a DEBUG image" image svc/svc_dbg.c "#include \"svc/svc.h\"" "void lab_selftest(void);
void lab_selftest(void)
{
}" "DEBUG=1"
copy_tree; expect_stop "LAB=1 without DEBUG=1" "needs DEBUG=1" LAB=1 gates
# typed AST gates (coding rules 2 to 10): a shift past the width of its operand, a caller with another view of a
# function, two registers read in the other order than the line says (this SDCC reads from left to right, so an
# assembler read in front, on the same line, stands in for the swap), a wait for a flag a handler writes without
# volatile, a call-free polling loop (gate pollloops only reports)
HA="static uint8_t PDATA mode;"
case_ "shift past the width of its operand" narrow kernel/sched.c "$HA" "uint8_t silma_selftest_nw(uint8_t a);
uint8_t silma_selftest_nw(uint8_t a)
{
${T}return (uint8_t)((a && mode) >> 1);
}"
expect_lines "  shift named" "build/pcb800869/gates/narrow.txt" "kernel/sched.c.*silma_selftest_nw.*RIGHT_SHIFT offset 1 of bit"
copy_tree; edit kernel/sched.c insert "$HA" "extern void silma_selftest_proto(uint8_t v);
void silma_selftest_caller(void) { silma_selftest_proto(1u); }"
edit kernel/wdt.c insert '#include "kernel/wdt.h"' "uint16_t XDATA silma_selftest_v;
void silma_selftest_proto(uint16_t v) { silma_selftest_v = v; }"
expect_gate "caller sees another parameter type" proto FAIL
expect_lines "  both views named" "build/pcb800869/gates/proto.txt" "silma_selftest_proto: def .*unsigned-int.*silma_selftest_caller sees .*unsigned-char"
case_ "registers read in another order than the source" rdorder kernel/sched.c "$HA" "uint8_t silma_selftest_rd(void);
uint8_t silma_selftest_rd(void)
{
${T}__asm__(\"mov dptr,#0xff2b\\nmovx a,@dptr\"); return (uint8_t)(reg_rd(0xFF2Au) + reg_rd(0xFF2Bu));
}"
expect_lines "  both orders named" "build/pcb800869/gates/rdorder.txt" "silma_selftest_rd .*source FF2A FF2B .*sdcc FF2B FF2A"
copy_tree; edit kernel/sched.c insert "$HA" "uint8_t XDATA silma_selftest_flag;"
edit kernel/sched.c insert "void k_set_mode(uint8_t m)
{" "${T}while (!silma_selftest_flag)
${T}${T};"
edit kernel/isr_timer2.c insert '#include "kernel/wdt.h"' "extern uint8_t XDATA silma_selftest_flag;"
edit kernel/isr_timer2.c insert "${T}EXF2 = 0;" "${T}silma_selftest_flag = 1u;"
expect_gate "wait for a handler's flag that is not volatile" isrshared FAIL
expect_lines "  flag and reader named" "build/pcb800869/gates/isrshared.txt" "LOOP-NOCALL +silma_selftest_flag .*k_set_mode.*isr writes: .*isr_timer2"
copy_tree; edit kernel/sched.c insert "void k_set_mode(uint8_t m)
{" "${T}while (!(reg_rd(0xFF2Bu) & 1u))
${T}${T};"
expect_gate "polling loop without a call" pollloops INFO
expect_lines "  loop named" "build/pcb800869/gates/pollloops.txt" "^k_set_mode +regs FF2B +counter=False"
# preprocessor arithmetic past 32 bits (gate ppwidth): true for SDCC, false for a C90 preprocessor
case_ "condition that needs more than 32 bits" ppwidth kernel/sched.c "$HA" "#if (0x7FFFFFFF + 1) > 0
#define SILMA_SELFTEST_WIDE 1
#endif"
expect_lines "  condition named" "build/pcb800869/gates/ppwidth.txt" "DIFF +kernel/sched.c:.*0x7FFFFFFF"
# code banks (gates codebank and xbank, docs/banking.md): lib/disp_plan.c is in bank 1, chip.c in HICODE (bank 0),
# kernel/sched.c in the common area
B1A='#include "lib/xcopy.h"'; HIA='#include "lib/seq.h"'
CBT="extern uint8_t silma_selftest_b1(const uint8_t CODE *t) BANKED;
static const uint8_t CODE silma_selftest_tab[2] = { 1u, 2u };
uint8_t silma_selftest_hi(void);
uint8_t silma_selftest_hi(void) { return silma_selftest_b1(silma_selftest_tab); }"
copy_tree; edit chip/rl6492/chip.c insert "$HIA" "$CBT"
edit lib/disp_plan.c insert "$B1A" "uint8_t silma_selftest_b1(const uint8_t CODE *t) BANKED { return t[1]; }"
expect_gate "bank 0 table read in bank 1" codebank FAIL
expect_lines "  table and reader named" "build/pcb800869/gates/codebank.txt" "CHECK +silma_selftest_tab.b0. -> silma_selftest_b1.b1."
copy_tree; edit chip/rl6492/chip.c insert "$HIA" "$CBT"
edit lib/disp_plan.c insert "$B1A" "static const uint8_t CODE *volatile XDATA silma_selftest_ptr;
uint8_t silma_selftest_b1(const uint8_t CODE *t) BANKED
{
${T}silma_selftest_ptr = t;
${T}return *silma_selftest_ptr;
}"
expect_gate "bank 0 table read in bank 1 through a copy" codebank FAIL
XG="build/pcb800869/gates/xbank.txt"
copy_tree; edit chip/rl6492/chip.c insert "$HIA" "extern void silma_selftest_b1(void);
void silma_selftest_hi(void) { silma_selftest_b1(); }"
edit lib/disp_plan.c insert "$B1A" "void silma_selftest_b1(void) BANKED { }"
expect_gate "banked function called directly" xbank FAIL
expect_lines "  entry named" "$XG" "X1 ENTRY .*chip_rl6492_chip:_silma_selftest_hi .*_silma_selftest_b1 directly"
copy_tree; edit kernel/sched.c insert "$HA" "extern void silma_selftest_plain(void) BANKED;
void silma_selftest_caller(void) { silma_selftest_plain(); mode = 0u; }"
edit kernel/wdt.c insert '#include "kernel/wdt.h"' "void silma_selftest_plain(void) { }"
expect_gate "plain function called through the trampoline" xbank FAIL
expect_lines "  function named" "$XG" "X2 LOAD .*_silma_selftest_plain, which is not banked"
copy_tree; edit chip/rl6492/chip.c insert "$HIA" "extern const uint8_t CODE silma_selftest_t1[2];
uint8_t silma_selftest_hi(void);
uint8_t silma_selftest_hi(void) { return silma_selftest_t1[reg_rd(0xFF2Bu) & 1u]; }"
edit lib/disp_plan.c insert "$B1A" "const uint8_t CODE silma_selftest_t1[2] = { 1u, 2u };"
expect_gate "bank 1 table read by bank 0 code" xbank FAIL
expect_lines "  table named" "$XG" "X3 BANK0 .*_silma_selftest_hi .*names the bank 1 label _silma_selftest_t1"
copy_tree; edit lib/disp_plan.c insert "$B1A" "extern void silma_selftest_hi(void);
void silma_selftest_b1(void) BANKED { silma_selftest_hi(); }"
edit chip/rl6492/chip.c insert "$HIA" "void silma_selftest_hi(void) { }"
expect_gate "bank 1 code calls bank 0 code directly" xbank FAIL
expect_lines "  label named" "$XG" "X4 BANK1 .*_silma_selftest_b1 .*names the HICODE label _silma_selftest_hi"
# (in the assembler handler: SDCC ends a C handler with a call in a library routine Silma does not link)
copy_tree; edit kernel/isr_timer1.s insert "_bl_edge_at:" "${T}.globl${T}_silma_selftest_hi
${T}lcall${T}_silma_selftest_hi"
edit chip/rl6492/chip.c insert "$HIA" "void silma_selftest_hi(void) { }"
expect_gate "handler calls code outside the common area" xbank FAIL
expect_lines "  function named" "$XG" "X5 ISR .*_silma_selftest_hi .*outside the common area"
copy_tree; edit spec/build/modules.tsv replace "kernel/wdt.c${T}main${T}" "kernel/wdt.c${T}bank1${T}"
regen_modules; expect_gate "kernel module in a code bank" xbank FAIL
expect_lines "  module named" "$XG" "X6 PLACE .*kernel_wdt:.* is linked in a code bank"
case_ "bank register read" xbank kernel/sched.c "$HA" "uint8_t silma_selftest_bank(void);
uint8_t silma_selftest_bank(void) { return reg_rd(0xFFFFu); }"
expect_lines "  reader named" "$XG" "X7 BANKRD .*_silma_selftest_bank .*reads the bank register 0xFFFF"
# the hardware stack (gate sp_gate) and the linked image (gate imgcheck): SP set outside crt0, a routine that reads
# its caller's stack, a changed trampoline behind its allowlist line; an unused vector that does not return, crt0
# without its first instruction (VBUS off), a call path deeper than the stack
SPG="build/pcb800869/gates/sp_gate.txt"
case_ "stack pointer set outside crt0" sp_gate chip/rl6492/gpio.c "${T}BOARD_PINS_LEVEL_FIRST();" "${T}__asm__(\"mov sp,#0x90\");"
expect_lines "  routine named" "$SPG" "FAIL UNCLASSIFIED: .*chip_rl6492_gpio.*mov sp,#0x90.*outside the startup code"
case_ "routine reads its caller's stack" sp_gate chip/rl6492/gpio.c "${T}BOARD_PINS_LEVEL_FIRST();" "${T}__asm__(\"mov r0,sp\\ndec r0\\ndec r0\\nmov a,@r0\");"
expect_lines "  frame named" "$SPG" "FAIL FRAME-MISMATCH: .*passes 0 stack bytes, but chip_rl6492_gpio"
caser "bank trampoline changed, allowlist line kept" sp_gate kernel/bankcall.s "${T}pop${T}acc${T}${T}${T}; the caller's bank" "${T}pop${T}acc${T}${T}${T}; the caller's bank
${T}nop"
expect_lines "  stale line named" "$SPG" "FAIL ALLOW-STALE: .*sdcc_banked_ret"
IG="build/pcb800869/gates/imgcheck.txt"
caser "unused vector does not return" imgcheck kernel/vectors.s "${T}reti${T}${T}${T}${T}; INT4" "${T}nop${T}${T}${T}${T}; INT4"
expect_lines "  vector named" "$IG" "unused vector 10 at 0x0053 is not reti"
caser "crt0 leaves the VBUS switch on" imgcheck kernel/crt0.s "${T}board_pins_first" "${T}; left out: board_pins_first"
expect_lines "  startup bytes named" "$IG" "startup at 0x[0-9A-F]*: .*expected c2 b7 90 ff ff"
case_ "call path deeper than the stack" imgcheck kernel/sched.c "void k_set_mode(uint8_t m)
{" "${T}__asm__(\"$(printf 'push acc\\n%.0s' {1..100})$(printf 'pop acc\\n%.0s' {1..100})\");"
expect_lines "  stack bound named" "$IG" "worst-case stack [0-9]* B .*exceeds"
# HDCP key guard (gate hdcpguard): a byte linked in the board's key range, a published facsimile KSV in the image, a
# byte of the flash read port kept in XDATA by the key loader, a second reader of that port
KG="build/pcb800869/gates/hdcpguard.txt"
case_ "constant in the HDCP key range" hdcpguard kernel/sched.c "$HA" "const uint8_t CODE __at(0x5F000) silma_selftest_key[2] = { 0x12u, 0x34u };"
expect_lines "  range named" "$KG" "K1 SECTOR .*2 bytes linked in the key range 0x5F000"
case_ "facsimile KSV in the image" hdcpguard kernel/sched.c "$HA" "const uint8_t CODE silma_selftest_ksv[5] = { 0xB7u, 0x03u, 0x61u, 0xF7u, 0x14u };"
expect_lines "  value named" "$KG" "K2 FACSIMILE .*silma.ihx: facsimile value"
copy_tree; edit ip/hdcp/hdcp_rx.c replace "${T}uint8_t x = reg_rd(MCU_FLASH_PORT_DATA_REG);
" "${T}static volatile uint8_t XDATA silma_selftest_kept;
${T}uint8_t x = reg_rd(MCU_FLASH_PORT_DATA_REG);

${T}silma_selftest_kept = x;"
expect_gate "key loader keeps a byte of the read port" hdcpguard FAIL
expect_lines "  function named" "$KG" "K4 STREAM .*_hdcp_next_ones: a read port byte written"
case_ "second reader of the flash read port" hdcpguard kernel/sched.c "$HA" "uint8_t silma_selftest_port(void);
uint8_t silma_selftest_port(void) { return reg_rd(0xFF7Bu); }"
expect_lines "  module named" "$KG" "K5 READERS .*kernel_sched"
# documentation (gate docs): a path, a link and a make target that do not exist
caser "line of a panel file without a source" hwfiles hw/panels/097l1jy12a.conf "[reports]" "[limits experimental]
refresh = from 20 Hz

[reports]"
expect_lines "  line and page named" "build/pcb800869/gates/hwfiles.txt" "HW-SOURCE .*097l1jy12a.conf line [0-9]*: spec/panel/097l1jy12a.md has no row .*refresh"
# code beside the file of a board (gate hwdata; a file by hand in its folder: tests/host/test_gate_hwdata.py)
case_ "condition on a board name no tool makes" hwdata kernel/sched.c "$HA" "#if defined(BOARD_SELFTEST_FAN)
#endif"
expect_lines "  name named" "build/pcb800869/gates/hwdata.txt" "HD-COND .*kernel/sched.c:.*BOARD_SELFTEST_FAN"
case_ "shared source that names a board" hwdata kernel/sched.c "$HA" "#ifdef SILMA_BOARD_pcb800869
#endif"
expect_lines "  place named" "build/pcb800869/gates/hwdata.txt" "HD-NAME .*kernel/sched.c:[0-9]*:"
copy_tree; edit hw/boards/pcb800869.conf replace "= pin 78," "= pin 77,"
expect_stop "board file names a pin the chip does not have" "panel supply: the chip has no pin 77" gates
case_ "documentation names what is not there" docs README.md "## Targets" "See \`svc/svc_selftest_gone.c\`, [there](docs/selftest_gone.md) and \`make selftest-gone\`."
expect_lines "  path, link and target named" "build/pcb800869/gates/docs.txt" "DOC-PATH .*svc_selftest_gone" "DOC-LINK .*selftest_gone.md" "DOC-MAKE .*selftest-gone"
# the pins of the board (gate board, hw/README.md): a level and an order the board's file does not give in the safe
# set-up, a pin function of the reset entry that differs from it
BG="build/pcb800869/gates/board.txt"
caser "hot plug shown by the safe set-up" board chip/rl6492/gpio.c "${T}BOARD_PINS_LEVELS();" "${T}reg_wr(BOARD_PIN_HDMI_HPD_REG, BOARD_PIN_HDMI_HPD_ON);"
expect_lines "  pin named" "$BG" "BD-SAFE .*hdmi_hpd.*0xFE04 = 0x01 by the board's file"
case_ "pin function before the levels" board chip/rl6492/gpio.c "${T}BOARD_PINS_LEVEL_FIRST();" "${T}reg_wr(BOARD_PIN_LED1_FN_REG, BOARD_PIN_LED1_FN);"
expect_lines "  first wrong step named" "$BG" "BD-SAFE .*the code writes 0x101E = 0x01"
caser "reset entry drives the backlight pin push-pull" board kernel/crt0.s "${T}board_pins_safe" "${T}; left out: board_pins_safe
${T}mov${T}dptr,#0xFE23
${T}mov${T}a,#0x01
${T}movx${T}@dptr,a
${T}mov${T}dptr,#0xFE21
${T}mov${T}a,#0x00
${T}movx${T}@dptr,a
${T}mov${T}dptr,#0x1033
${T}mov${T}a,#0x01
${T}movx${T}@dptr,a
${T}mov${T}dptr,#0x1031
${T}mov${T}a,#0x01
${T}movx${T}@dptr,a"
expect_lines "  pin named" "$BG" "BD-CRT0 .*bl_en: 0x02 by the board's file"
# the coding style (gate style, CONTRIBUTING.md): a line indented with spaces (clang-format), a checkpatch error that
# clang-format accepts, a cppcheck finding, the inline assembler of the INT2 entry without its clang-format fence
STY="SILMA_STYLE_GATE=1"
SG="build/pcb800869/gates/style.txt"
caser "line indented with spaces" style kernel/wdt.c "${T}reg_wr_byte(WDT_THR_L, WDT_THR_L_WATCHDOG_TIMER_THRESHOLD_MAX);" "    reg_wr_byte(WDT_THR_L, WDT_THR_L_WATCHDOG_TIMER_THRESHOLD_MAX);" "$STY"
expect_lines "  clang-format named" "$SG" "CLANG-FORMAT .*kernel/wdt.c"
caser "return value in parentheses" style chip/rl6492/gpio.c "${T}return v;" "${T}return (v);" "$STY"
expect_lines "  checkpatch named" "$SG" "CHECKPATCH .*RETURN_PARENTHESES"
case_ "array written past its end" style kernel/sched.c "static uint8_t PDATA mode;" "static uint8_t XDATA silma_selftest_arr[2];

void silma_selftest_oob(void)
{
${T}silma_selftest_arr[2] = 0u;
}" "$STY"
expect_lines "  cppcheck named" "$SG" "CPPCHECK .*arrayIndexOutOfBounds"
caser "inline assembler without its fence" style kernel/isr_int2_wdt.c "${T}/* clang-format off */
${T}__asm" "${T}__asm" "$STY"
expect_lines "  clang-format named" "$SG" "CLANG-FORMAT .*kernel/isr_int2_wdt.c"
# clean-room index mechanics with a made-up index (no protected source involved). The made-up name and words are
# split in this file, so that the unchanged tree never matches its own test index.
PROT="silma_selftest_""protected_name"
WORDS="alpha bravo charlie del""ta echo foxtrot"
mkdir -p "$WORK/idx" "$WORK/idxw"
echo "$PROT" > "$WORK/idx/identifiers.txt"
python3 -c "import sys; sys.path.insert(0, '$ROOT/tools/gates'); import cleanroom_tok as T; print(T.ngram_hash(sys.argv[1].split()))" "$WORDS" > "$WORK/idx/ngrams6.txt"
copy_tree; expect_gate "made-up index, unchanged tree" cleanroom PASS "SILMA_CLEANROOM_INDEX=$WORK/idx"
case_ "protected identifier"    cleanroom kernel/sched.c "static uint8_t PDATA mode;" "/* $PROT */" "SILMA_CLEANROOM_INDEX=$WORK/idx"
case_ "protected 6-gram"        cleanroom kernel/sched.c "static uint8_t PDATA mode;" "/* $WORDS */" "SILMA_CLEANROOM_INDEX=$WORK/idx"
# an index full of plain words (as one built from commented sources is) must not fail the unchanged tree
printf '%s\n' register between address handler interrupt watchdog Timer EDID HDMI Realtek "$PROT" > "$WORK/idxw/identifiers.txt"
: > "$WORK/idxw/ngrams6.txt"
copy_tree; expect_gate "plain words in the index" cleanroom PASS "SILMA_CLEANROOM_INDEX=$WORK/idxw"
if [ $MODE != run ]; then
  no_build
  for g in $WANT_GATES; do
    case $SEEN in *" $g "*) ;; *) echo "selftest: no case for a gate '$g'" >&2; exit 2 ;; esac
  done
  [ ${#CHECKS[@]} -gt 0 ] || { echo "selftest: no case chosen" >&2; exit 2; }
  [ $MODE = list ] || every_gate
  [ $MODE = list ] || echo "gate self-test, edits only: $pass cases apply, $fail do not"
  [ $fail -eq 0 ]; exit
fi
wait
flush
[ -z "$LASTC" ] || finish_case "$LASTC"
every_gate
echo "gate self-test: $pass passed, $fail failed$([ $left_out = 0 ] || echo " ($left_out cases left out)")"
[ $fail -eq 0 ]
