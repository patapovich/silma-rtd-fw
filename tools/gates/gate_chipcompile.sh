#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
#
# gate_chipcompile.sh FROM TO OUT_DIR "C_SOURCES"   (run_gates.sh and 'make compile-rl6432'; env: SDCC_BIN, CFLAGS,
#                                                   PYTHON, SILMA_JOBS, SILMA_CACHE_MODE, SILMA_CACHE_DIR)
# Compile check against a second chip (spec/chip/README.md, "Second chip"): every svc/ and lib/ module of the build,
# compiled with the flags of the build but the generated headers of chip/TO instead of chip/FROM. No link, no image.
# A service or library module that names a register, an address or a constant only chip/FROM has, directly or through
# a header, does not compile. Exit 1 with the compiler's lines on any error.
# A trial image (TRIAL set by the Makefile) is itself built for the second chip: nothing to check, "# SKIP: ...".
set -u
if [ -n "${TRIAL:-}" ]; then echo "# SKIP: this build is itself the compile for a second chip; on a board: nothing is left unseen"; exit 0; fi
FROM=$1; TO=$2; OUT=$3; SRCS=$4
ROOT=$(cd "$(dirname "$(readlink -f "$0")")/../.." && pwd)
PY=${PYTHON:-python3}
CC=${SDCC_BIN:?}/sdcc
# the pins of a board are names of its chip: the two headers with them come from a board with chip/TO, all others from the build's board
BOARD2=$(cd "$ROOT/tools" && "$PY" -c 'import sys, target as t; print(next((b for b in t.boards(t.ROOT) if t.chip_of(t.ROOT, b) == sys.argv[1]), ""))' "$TO")
[ -n "$BOARD2" ] || { echo "CHIPCC no board with $TO"; exit 1; }
rm -rf "$OUT"; mkdir -p "$OUT/pins"
cp "$ROOT/build/board/$BOARD2"/board_gen.h "$ROOT/build/board/$BOARD2"/bl_pwm_cfg.h "$OUT/pins/" || exit 1
FLAGS=()
for f in ${CFLAGS:?}; do
  case $f in
    -DSILMA_BUILD_ID=*) ;;
    -Ichip/"$FROM") FLAGS+=("-Ichip/$TO") ;;
    -Ibuild/board/*) FLAGS+=("-I$OUT/pins" "$f") ;;
    *) FLAGS+=("$f") ;;
  esac
done
case " ${FLAGS[*]} " in
  *" -Ichip/$TO "*) ;;
  *) echo "CHIPCC no -Ichip/$FROM in CFLAGS"; exit 1 ;;
esac
FLAGS+=(-DSILMA_COMPILE_CHECK=1)
one() {   # source: compile it; the output is kept only when it fails
  local s=$1 m
  m=$(echo "${s%.c}" | tr / _)
  "$PY" "$ROOT/tools/build_cache/sdcc_cache.py" --store "${SILMA_CACHE_DIR:-$HOME/.cache/silma-build}" \
    --mode "${SILMA_CACHE_MODE:-on}" -- "$CC" -c "${FLAGS[@]}" -o "$OUT/$m.rel" "$s" > "$OUT/$m.log" 2>&1 &&
    rm -f "$OUT/$m.log"
}
n=0
for s in $SRCS; do
  case $s in svc/* | lib/*) ;; *) continue ;; esac
  while [ "$(jobs -rp | wc -l)" -ge "${SILMA_JOBS:-1}" ]; do wait -n; done
  one "$s" &
  n=$((n + 1))
done
wait
bad=0
for l in "$OUT"/*.log; do
  [ -e "$l" ] || continue
  bad=$((bad + 1))
  { grep -E 'error|Error' "$l" || tail -3 "$l"; } | head -5 | sed "s/^/CHIPCC $TO /"
done
echo "# gate_chipcompile: $n svc/ and lib/ modules against chip/$TO, $bad do not compile"
[ "$n" -gt 0 ] && [ "$bad" -eq 0 ]
