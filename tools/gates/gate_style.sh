#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
#
# gate_style.sh ROOT GEN_DIR "C_SOURCES"   (run_gates.sh; 'make style' runs it alone; env CFLAGS = the build's flags)
# The coding style (CONTRIBUTING.md, coding style) on every hand-written C and assembler file of the firmware and the
# host tests, and on the generated headers of GEN_DIR:
#   clang-format  the layout of .clang-format (clang-format --dry-run -Werror; the version of toolchain.lock)
#   asmfmt        the layout of the .s files (tools/style/asmfmt.py --check)
#   checkpatch    the kernel's checkpatch.pl (tools/third_party/checkpatch, options .checkpatch.conf) through
#                 tools/style/run_checkpatch.py (SDCC false positives: tools/style/checkpatch.filter)
#   cppcheck      the firmware modules of this variant with its -D flags (SDCC keywords: tools/style/sdcc.cfg) and the
#                 host tests with the host configuration; inline suppressions carry their reason. Each of the two
#                 runs goes through the check result cache (tools/build_cache/check_cache.py --cppcheck: a pass is
#                 kept by the files it can read, so the host-test run of the 2nd..nth variant and an unchanged tree
#                 take no new run; SILMA_CACHE_MODE / SILMA_CACHE_DIR as for checkpatch)
# tools/third_party/ is not style-checked (vendored as released). Exit 1 on any finding.
# SILMA_STYLE_GATE=0 skips it: ./silma build sets it (the layout of the source changes no image, and the exact tools
# above are not on everybody's computer), and the gate self-test for the cases of the other gates.
set -u
ROOT=$(cd "$1" && pwd); GEN=$2; CSRCS=$3
if [ "${SILMA_STYLE_GATE:-1}" = 0 ]; then
  echo "# gate_style: skipped (SILMA_STYLE_GATE=0: ./silma build, or a gate self-test case of another gate)"
  exit 0
fi
cd "$ROOT" || exit 2
DIRS="board chip hal ip kernel lib loader panel port svc tests/host"
if [ -e "$ROOT/.git" ]; then
  LIST=$(git ls-files -co --exclude-standard -- $DIRS)
else
  LIST=$(find $DIRS -type f | sort)
fi
CF=$(echo "$LIST" | grep -E '\.(c|h)$' | sort)
AF=$(echo "$LIST" | grep -E '\.s$' | sort)
GH=$(ls "$GEN"/*.h 2>/dev/null)
rc=0; out=""
note() { out="$out$1"$'\n'; }
need() {   # tool version-pattern
  if ! command -v "$1" > /dev/null 2>&1; then echo "STYLE-TOOL   $1 not installed (toolchain.lock)"; rc=1; return 1; fi
  if ! "$1" --version 2>&1 | grep -q "$2"; then
    echo "STYLE-TOOL   $1: $("$1" --version 2>&1 | head -1), toolchain.lock wants $2"; rc=1; return 1
  fi
}
# 1. clang-format
n1=0
if need clang-format 'version 19\.1\.7'; then
  r=$(clang-format --dry-run -Werror --style=file:"$ROOT/.clang-format" $CF $GH 2>&1)
  if [ -n "$r" ]; then
    n1=$(echo "$r" | grep -c ': error: ')
    echo "$r" | grep ': error: ' | sed 's/^/CLANG-FORMAT /' | head -40; rc=1
  fi
fi
# 2. assembler layout
r=$(python3 tools/style/asmfmt.py --check $AF 2>&1); n2=0
[ -n "$r" ] && { n2=$(echo "$r" | wc -l); echo "$r" | sed 's/^/ASMFMT       /' | head -40; rc=1; }
# 3. checkpatch
r=$(python3 tools/style/run_checkpatch.py "$ROOT" $CF $GH 2>&1); r3=$?
n3=$(echo "$r" | grep -c -v '^# ')
[ $r3 -ne 0 ] && { echo "$r" | grep -v '^# ' | sed 's/^/CHECKPATCH   /' | head -40; rc=1; }
cpsum=$(echo "$r" | grep '^# ' | tail -1 | sed 's/^# checkpatch: //')
# 4. cppcheck: this variant's firmware modules, then the host tests
n4=0; cc_st=$(mktemp); cc_hits=0
cppc() {   # name cppcheck-arguments...: cppcheck through the result cache (hit / run / off into $cc_st)
  python3 tools/build_cache/check_cache.py --cppcheck --status "$cc_st" --name "$1" -- cppcheck "${@:2}"
}
if need cppcheck 'Cppcheck 2\.17\.1'; then
  DEFS=$(for f in $CFLAGS; do case $f in -D*) echo "$f";; esac; done | grep -v '^-DSILMA_BUILD_ID=')
  CPPOPT=(--std=c11 --enable=warning,style,portability --check-level=exhaustive --inline-suppr
          --suppress=variableScope --error-exitcode=1 --quiet --template='{file}:{line}: {severity}:{id}: {message}')
  r=$(cppc cppcheck-fw "${CPPOPT[@]}" --library=tools/style/sdcc.cfg -D__SDCC=1 -DSILMA_CPPCHECK=1 \
      -DSILMA_BUILD_ID=0x00000000u $DEFS -I. -I"$GEN" -I"$PAIR_DIR" -I"board/$BOARD" $CSRCS 2>&1)
  [ $? -ne 0 ] || [ -n "$r" ] && { n4=$(echo "$r" | grep -c .); echo "$r" | sed 's/^/CPPCHECK     /' | head -40; rc=1; }
  grep -qx hit "$cc_st" && cc_hits=$((cc_hits + 1))
  HT=$(echo "$CF" | grep '^tests/host/.*\.c$')
  r=$(cppc cppcheck-host "${CPPOPT[@]}" -DSILMA_CPPCHECK=1 -I. -I"$PAIR_DIR" $HT lib/edid_gen.c lib/bootrec_calc.c "$PAIR_DIR/panel_profile.c" \
      "$PAIR_DIR/edid_cfg.c" 2>&1)
  [ $? -ne 0 ] || [ -n "$r" ] && { n4=$((n4 + $(echo "$r" | grep -c .))); echo "$r" | sed 's/^/CPPCHECK     /' | head -40; rc=1; }
  grep -qx hit "$cc_st" && cc_hits=$((cc_hits + 1))
fi
rm -f "$cc_st"
echo "# gate_style: $(echo "$CF" | wc -w) C files + $(echo "$GH" | wc -w) generated, $(echo "$AF" | wc -w) asm files: clang-format $n1, asmfmt $n2, checkpatch $n3 ($cpsum), cppcheck $n4 ($cc_hits of 2 runs from the cache)"
exit $rc
