#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
#
# job.sh: the steps of one CI job of this tree (the workflow .github/workflows/build.yml runs them; a local
# harness runs the same file). The request is the JSON block of the HEAD commit message, after the line
# "silma ci request v1":
#   {"req": "<id>", "session": "<name>", "variants": [{"variant": "release", "build_id": "0x...u"}, ...],
#    "today": "YYYY-MM-DD", "images": false}
#
#   job.sh run        toolchain check + build (make with every gate) of each requested variant; writes RES
#   job.sh publish    commits RES as a parentless commit to results/<first 10 hex of HEAD> and pushes it (force)
#   job.sh verdict    prints the verdict; exit 0 for PASS and for FAIL (who asked reads verdict.json from the results
#                     branch, the colour of the run says only whether the runner did its work), 1 when there is no verdict
# Workflow v2 (one job per variant, the host tests in a job of their own, a final job that joins them):
#   job.sh plan             the matrix for the workflow: lines variants=<JSON list> and host=true|false
#   job.sh part build V     toolchain check + build of variant V only, into RES (a part)
#   job.sh part host        toolchain check + make host-test, into RES (a part; RES/host.json)
#   job.sh push-part NAME [STATUS]   commits RES (also an empty or failed one) to results-part/<10 hex>/NAME
#   job.sh warm V           a plain build of variant V (warm.yml: fills the object cache on the default branch); a build
#                           that fails is a line in the log, not a red run: what was compiled is cached all the same
#   job.sh assemble         fetches every part of this commit, joins them into RES with the verdict (as `run` writes
#                           it, plus host and parts), deletes the part branches; then `publish` and `verdict` as v1
# Request field "host": true asks for the host tests (v1 requests without it: variants only); "variants": [] with
# "host": true = the host tests only (no build job runs; the join job still assembles the verdict).
#
# RES = $CI_RES (default $RUNNER_TEMP/ci-result or /tmp/ci-result). Nothing here fails on a build
# failure: the verdict holds it, and the run ends green with the verdict in its log and on the results branch.
set -u
RES=${CI_RES:-${RUNNER_TEMP:-/tmp}/ci-result}
SDCC_DIR=${SILMA_SDCC_DIR:-/opt/sdcc/snap17339/sdcc}
JOBS=${CI_JOBS:-$(nproc 2>/dev/null || echo 2)}
ROOT=$(git rev-parse --show-toplevel 2>/dev/null || pwd)
cd "$ROOT" || exit 2
HEAD_SHA=$(git rev-parse HEAD)
SHORT=${HEAD_SHA:0:10}

vargs() {
    case "$1" in
    release) echo "DP=0 LAYOUT=l0" ;; debug) echo "DEBUG=1 DP=0 LAYOUT=l0" ;; lab) echo "DEBUG=1 LAB=1 DP=0 LAYOUT=l0" ;; dp) echo "DEBUG=1 DP=1 LAYOUT=l0" ;;
    xtal) echo "SILMA_CLK_RUN=0 DP=0 LAYOUT=l0" ;; debug-xtal) echo "DEBUG=1 SILMA_CLK_RUN=0 DP=0 LAYOUT=l0" ;;
    lab-xtal) echo "DEBUG=1 LAB=1 SILMA_CLK_RUN=0 DP=0 LAYOUT=l0" ;; release-dp) echo "DP=1 LAYOUT=l0" ;;
    release-dp-l1b) echo "DP=1 LAYOUT=l1b" ;; dp-l1b) echo "DEBUG=1 DP=1 LAYOUT=l1b" ;; *) return 1 ;;
    esac
}
# the same for the tree in $ROOT: one whose Makefile has PARTS= (BL-678, 2027-01-02) takes no DP=, VGA= against the file of its board
margs() {
    local a; a=$(vargs "$1") || return 1
    grep -q '^PARTS *?=' "$ROOT/Makefile" 2> /dev/null && case $a in
    *LAB=1*|*CLK_RUN=0*) a="${a/DP=0 /}" ;; *VGA=1*) a="${a/DP=1 VGA=1/PARTS=+vga}" ;; *) a="${a/DP=0/PARTS=-usb-c}"; a="${a/DP=1 /}" ;;
    esac
    echo "$a"
}
vdir() {
    case "$1" in
    release) echo pcb800869 ;; debug) echo pcb800869-debug ;; lab) echo pcb800869-debug-lab ;;
    dp) echo pcb800869-debug-dp ;; xtal) echo pcb800869-xtal ;; debug-xtal) echo pcb800869-debug-xtal ;;
    lab-xtal) echo pcb800869-debug-lab-xtal ;; release-dp) echo pcb800869-dp ;;
    release-dp-l1b) echo pcb800869-dp-l1b ;; dp-l1b) echo pcb800869-debug-dp-l1b ;; *) return 1 ;;
    esac
}

request() {
    git log -1 --format=%B HEAD | python3 -c '
import json, sys
t = sys.stdin.read()
k = "silma ci request v1"
if k not in t:
    sys.exit("no request block in the HEAD commit message")
print(json.dumps(json.loads(t.split(k, 1)[1].strip())))'
}

toolchain() {
    local ok=1 f
    : > "$RES/toolchain.txt"
    if [ -x "$SDCC_DIR/bin/sdcc" ]; then
        (cd "$SDCC_DIR" && grep -E '^sha256 [0-9a-f]{64} (bin|share)/' "$ROOT/toolchain.lock" | awk '{print $2"  "$3}' |
            sha256sum -c -) >> "$RES/toolchain.txt" 2>&1 || ok=0
        "$SDCC_DIR/bin/sdcc" --version 2>&1 | head -1 >> "$RES/toolchain.txt"
    else
        echo "no SDCC at $SDCC_DIR" >> "$RES/toolchain.txt"
        ok=0
    fi
    grep -E '^sha256 [0-9a-f]{64} tools/' toolchain.lock | awk '{print $2"  "$3}' | sha256sum -c - >> "$RES/toolchain.txt" 2>&1 || ok=0
    f=$(sed -n 's/^clang-format \([0-9.]*\) .*/\1/p' toolchain.lock)
    clang-format --version 2>&1 | tee -a "$RES/toolchain.txt" | grep -q "version $f" || ok=0
    f=$(sed -n 's/^cppcheck \([0-9.]*\) .*/\1/p' toolchain.lock)
    cppcheck --version 2>&1 | tee -a "$RES/toolchain.txt" | grep -q "Cppcheck $f" || ok=0
    # the box-only half (.github/ci/box-only.txt: sha256 of a gate name of tools/gates/run_gates.sh or of a file
    # path): none may be in this tree. A check only, never a skip: the tree itself decides which gates run
    local h k n bad
    if [ ! -f "$ROOT/.github/ci/box-only.txt" ]; then
        echo "box-only list .github/ci/box-only.txt missing" >> "$RES/toolchain.txt"; ok=0
    fi
    bad=$( {
        grep -E '^[[:space:]]*s?run[[:space:]]+[A-Za-z0-9_]+' tools/gates/run_gates.sh | awk '{print "gate", $2}'
        { git ls-files 2>/dev/null || find . -path ./.git -prune -o -type f -print | sed 's|^\./||'; } | sed 's/^/file /'
        grep -ohE '[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)+' Makefile tools/gates/run_gates.sh | sed 's/^/file /'
    } | sort -u | while read -r k n; do
        h=$(printf '%s' "$n" | sha256sum | cut -c1-64)
        grep -qE "^$h $k\$" "$ROOT/.github/ci/box-only.txt" 2>/dev/null && echo "box-only $k present: $n"
    done )
    if [ -n "$bad" ]; then
        echo "$bad" >> "$RES/toolchain.txt"; ok=0
    fi
    echo "$ok"
}

build() {   # build VARIANT BUILD_ID: make + gates, logs and reports into RES; prints the variant's JSON line
    local v=$1 bid=$2 d a t0 rc
    d=$(vdir "$v") && a=$(margs "$v") || { printf '{"variant": "%s", "rc": 2, "error": "unknown variant"}\n' "$v"; return; }
    mkdir -p "$RES/logs" "$RES/gates/$v" "$RES/images/$v"
    t0=$(date +%s)
    # shellcheck disable=SC2086
    make -j"$JOBS" SILMA_JOBS="$JOBS" $a ${bid:+BUILD_ID=$bid} > "$RES/logs/build-$v.log" 2>&1
    rc=$?
    python3 - "$v" "$d" "$a" "$bid" "$rc" "$(($(date +%s) - t0))" "$RES" "$IMAGES" "$t0" <<'EOF'
import hashlib, json, os, re, shutil, sys
v, d, a, bid, rc, secs, res, images, t0 = sys.argv[1:]
t0 = int(t0)        # epoch when make started on the runner: the box reads the start delay of the hosted run from it
log = open(os.path.join(res, 'logs', 'build-%s.log' % v), errors='replace').read()
gates = {}
for ln in log.splitlines():
    m = re.match(r'^  ([a-z_]+)\s+(PASS|FAIL|INFO)\s*(.*)$', ln)
    if m:
        gates[m.group(1)] = m.group(2)
r = {'variant': v, 'dir': d, 'make_args': a, 'build_id': bid or None, 'rc': int(rc), 'secs': int(secs), 't_start': t0,
     'gates': gates, 'gates_failed': sorted(g for g, s in gates.items() if s == 'FAIL'),
     'gates_all_passed': 'gates: all passed' in log, 'images': {}, 'gate_files_omitted': {}}
m = re.search(r'^  memory\s+\S+\s+(.*)$', log, re.M)
r['memory'] = m.group(1) if m else None
gd, od = os.path.join('build', d, 'gates'), os.path.join('build', d, 'out')
for n in sorted(os.listdir(gd)) if os.path.isdir(gd) else []:
    p = os.path.join(gd, n)
    if not os.path.isfile(p):
        continue
    if os.path.getsize(p) > 200000:
        r['gate_files_omitted'][n] = hashlib.sha256(open(p, 'rb').read()).hexdigest()
    else:
        shutil.copy(p, os.path.join(res, 'gates', v, n))
for n in sorted(os.listdir(od)) if os.path.isdir(od) else []:
    p = os.path.join(od, n)
    if n.endswith('.bin') and os.path.isfile(p):
        r['images'][n] = hashlib.sha256(open(p, 'rb').read()).hexdigest()
        if images == '1' and '-1mb' not in n:
            shutil.copy(p, os.path.join(res, 'images', v, n))
if os.path.isfile(os.path.join(od, 'manifest.json')):
    shutil.copy(os.path.join(od, 'manifest.json'), os.path.join(res, 'images', v, 'manifest.json'))
if images == '1' and os.path.isfile(os.path.join(od, 'silma.map')):
    shutil.copy(os.path.join(od, 'silma.map'), os.path.join(res, 'images', v, 'silma.map'))     # box memory table
r['ok'] = r['rc'] == 0 and r['gates_all_passed'] and not r['gates_failed'] and any(
    k.endswith(('-bank0.bin', '-l1b-bank1.bin')) for k in r['images'])     # the home bank: bank 1 behind a loader
print(json.dumps(r, sort_keys=True))
EOF
}

cmd_run() {
    local req t0 tc v bid
    rm -rf "$RES"
    mkdir -p "$RES"
    t0=$(date +%s)
    req=$(request) || { echo '{"verdict": "ERROR", "error": "no request block"}' > "$RES/verdict.json"; return 0; }
    echo "$req" > "$RES/request.json"
    IMAGES=$(echo "$req" | python3 -c 'import json,sys; print(1 if json.load(sys.stdin).get("images") else 0)')
    export SILMA_GATE_TODAY
    SILMA_GATE_TODAY=$(echo "$req" | python3 -c 'import json,sys; print(json.load(sys.stdin).get("today") or "")')
    [ -n "$SILMA_GATE_TODAY" ] || unset SILMA_GATE_TODAY
    tc=$(toolchain)
    : > "$RES/variants.jsonl"
    while read -r v bid; do
        echo "== $v ${bid:-}"
        build "$v" "$bid" >> "$RES/variants.jsonl"
        tail -3 "$RES/logs/build-$v.log"
    done < <(echo "$req" | python3 -c '
import json, sys
for x in json.load(sys.stdin).get("variants", []):
    print(x["variant"], x.get("build_id") or "")')
    python3 - "$RES" "$tc" "$(($(date +%s) - t0))" "$HEAD_SHA" <<'EOF'
import json, os, sys
res, tc, secs, sha = sys.argv[1:]
req = json.load(open(os.path.join(res, 'request.json')))
vs = [json.loads(ln) for ln in open(os.path.join(res, 'variants.jsonl')) if ln.strip()]
env = os.environ.get
ok = tc == '1' and bool(vs) and len(vs) == len(req.get('variants', [])) and all(v.get('ok') for v in vs)
out = {'schema': 'silma ci result v1', 'commit': sha, 'req': req.get('req'), 'session': req.get('session'),
       'verdict': 'PASS' if ok else 'FAIL', 'toolchain_ok': tc == '1', 'secs': int(secs), 'variants': vs,
       'run': {'id': env('GITHUB_RUN_ID'), 'attempt': env('GITHUB_RUN_ATTEMPT'),
               'url': '%s/%s/actions/runs/%s' % (env('GITHUB_SERVER_URL'), env('GITHUB_REPOSITORY'), env('GITHUB_RUN_ID'))
               if env('GITHUB_RUN_ID') else None, 'runner': env('RUNNER_NAME'), 'jobs': env('CI_JOBS')}}
json.dump(out, open(os.path.join(res, 'verdict.json'), 'w'), indent=1, sort_keys=True)
print('verdict %s: %s' % (out['verdict'], ', '.join('%s %s (%d s)' % (v['variant'], 'ok' if v.get('ok') else 'FAIL',
                                                                      v.get('secs', 0)) for v in vs) or 'no variant'))
EOF
}

cmd_publish() {   # publish [JOB_STATUS]: also after a failed or cancelled step (the workflow runs it always)
    local tree commit idx
    mkdir -p "$RES"
    if [ ! -f "$RES/verdict.json" ]; then
        printf '{"schema": "silma ci result v1", "commit": "%s", "verdict": "ERROR", "error": "job ended before a verdict (job status %s)"}\n' \
            "$HEAD_SHA" "${1:-unknown}" > "$RES/verdict.json"
    fi
    idx=$(mktemp)
    rm -f "$idx"
    tree=$(GIT_INDEX_FILE=$idx git --work-tree="$RES" add -A -f . && GIT_INDEX_FILE=$idx git write-tree) || return 2
    rm -f "$idx"
    commit=$(GIT_AUTHOR_NAME=ci-bot GIT_AUTHOR_EMAIL=ci-bot@users.noreply.github.com \
        GIT_COMMITTER_NAME=ci-bot GIT_COMMITTER_EMAIL=ci-bot@users.noreply.github.com \
        git commit-tree "$tree" -m "silma ci result $SHORT") || return 2
    git push -f origin "$commit:refs/heads/results/$SHORT"
}

cmd_plan() {
    local req
    req=$(request) || { echo 'variants=[]'; echo 'host=false'; return 0; }
    echo "$req" | python3 -c '
import json, sys
r = json.load(sys.stdin)
print("variants=" + json.dumps([v["variant"] for v in r.get("variants", [])]))
print("host=" + ("true" if r.get("host") else "false"))'
}

cmd_part() {   # part build V | part host
    local req tc v bid t0 rc
    rm -rf "$RES"
    mkdir -p "$RES/logs"
    req=$(request) || { echo '{"error": "no request block"}' > "$RES/part.json"; return 0; }
    echo "$req" > "$RES/request.json"
    IMAGES=$(echo "$req" | python3 -c 'import json,sys; print(1 if json.load(sys.stdin).get("images") else 0)')
    export SILMA_GATE_TODAY
    SILMA_GATE_TODAY=$(echo "$req" | python3 -c 'import json,sys; print(json.load(sys.stdin).get("today") or "")')
    [ -n "$SILMA_GATE_TODAY" ] || unset SILMA_GATE_TODAY
    tc=$(toolchain)
    case "$1" in
    build)
        v=$2
        bid=$(echo "$req" | python3 -c '
import json, sys
print(next((x.get("build_id") or "" for x in json.load(sys.stdin).get("variants", []) if x["variant"] == sys.argv[1]), ""))' "$v")
        build "$v" "$bid" > "$RES/variants.jsonl"
        tail -3 "$RES/logs/build-$v.log"
        printf '{"part": "build-%s", "toolchain_ok": %s}\n' "$v" "$([ "$tc" = 1 ] && echo true || echo false)" > "$RES/part.json"
        ;;
    host)
        t0=$(date +%s)
        make -j"$JOBS" SILMA_JOBS="$JOBS" host-test > "$RES/logs/host.log" 2>&1
        rc=$?
        python3 - "$rc" "$(($(date +%s) - t0))" "$RES" "$t0" <<'EOF'
import json, os, re, sys
arg = sys.argv[1:]
rc, secs, res, t0 = int(arg[0]), int(arg[1]), arg[2], int(arg[3])
log = open(os.path.join(res, 'logs', 'host.log'), errors='replace').read().splitlines()
fails = [ln for ln in log if re.search(r'\bFAIL\b', ln)][:40]
json.dump({'ok': rc == 0, 'rc': rc, 'secs': secs, 't_start': t0, 'fail_lines': fails, 'tail': log[-15:]},
          open(os.path.join(res, 'host.json'), 'w'), indent=1, sort_keys=True)
print('host-test rc %d (%d s)' % (rc, secs))
EOF
        printf '{"part": "host", "toolchain_ok": %s}\n' "$([ "$tc" = 1 ] && echo true || echo false)" > "$RES/part.json"
        ;;
    *) echo "usage: job.sh part build VARIANT | part host" >&2; return 2 ;;
    esac
}

commit_dir() {   # commit_dir DIR MESSAGE: a parentless commit of DIR's files; prints its id
    local idx tree
    idx=$(mktemp)
    rm -f "$idx"
    tree=$(GIT_INDEX_FILE=$idx git --work-tree="$1" add -A -f . && GIT_INDEX_FILE=$idx git write-tree) || return 2
    rm -f "$idx"
    GIT_AUTHOR_NAME=ci-bot GIT_AUTHOR_EMAIL=ci-bot@users.noreply.github.com \
        GIT_COMMITTER_NAME=ci-bot GIT_COMMITTER_EMAIL=ci-bot@users.noreply.github.com \
        git commit-tree "$tree" -m "$2"
}

cmd_push_part() {   # push-part NAME [JOB_STATUS]: also after a failed or cancelled step
    local name=$1 commit
    case "$name" in build-*|host) ;; *) echo "push-part: bad part name $name" >&2; return 2 ;; esac
    mkdir -p "$RES"
    [ -f "$RES/part.json" ] || printf '{"part": "%s", "error": "job ended before the part was written (job status %s)"}\n' \
        "$name" "${2:-unknown}" > "$RES/part.json"
    commit=$(commit_dir "$RES" "silma ci part $SHORT $name") || return 2
    git push -f origin "$commit:refs/heads/results-part/$SHORT/$name"
}

cmd_assemble() {
    local req p d
    rm -rf "$RES"
    mkdir -p "$RES"
    req=$(request) || { echo '{"verdict": "ERROR", "error": "no request block"}' > "$RES/verdict.json"; return 0; }
    echo "$req" > "$RES/request.json"
    git fetch -q origin "+refs/heads/results-part/$SHORT/*:refs/silma-parts/*" 2>> "$RES/assemble.log" || true
    d=$(mktemp -d)
    for p in $(git for-each-ref --format='%(refname:lstrip=2)' refs/silma-parts/); do
        mkdir -p "$d/$p"
        git archive "refs/silma-parts/$p" | tar -x -C "$d/$p"
    done
    python3 - "$RES" "$d" "$HEAD_SHA" <<'EOF'
import json, os, shutil, sys
res, d, sha = sys.argv[1:]
req = json.load(open(os.path.join(res, 'request.json')))
env = os.environ.get
want = ['build-' + v['variant'] for v in req.get('variants', [])] + (['host'] if req.get('host') else [])
parts, vs, tcs, host = {}, [], [], None
for name in want:
    pd = os.path.join(d, name)
    pj = os.path.join(pd, 'part.json')
    if not os.path.isfile(pj):
        parts[name] = 'missing'
        tcs.append(False)
        if name.startswith('build-'):
            vs.append({'variant': name[6:], 'ok': False, 'error': 'no part (job did not run or did not push)'})
        else:
            host = {'ok': False, 'error': 'no part (job did not run or did not push)'}
        continue
    pi = json.load(open(pj))
    parts[name] = pi.get('error') or 'ok'
    tcs.append(bool(pi.get('toolchain_ok')))
    for sub in ('logs', 'gates', 'images'):
        if os.path.isdir(os.path.join(pd, sub)):
            shutil.copytree(os.path.join(pd, sub), os.path.join(res, sub), dirs_exist_ok=True)
    if os.path.isfile(os.path.join(pd, 'toolchain.txt')):
        shutil.copy(os.path.join(pd, 'toolchain.txt'), os.path.join(res, 'toolchain-%s.txt' % name))
    if name.startswith('build-'):
        lines = [json.loads(ln) for ln in open(os.path.join(pd, 'variants.jsonl')) if ln.strip()] \
            if os.path.isfile(os.path.join(pd, 'variants.jsonl')) else []
        vs += lines or [{'variant': name[6:], 'ok': False, 'error': pi.get('error') or 'no variant line'}]
    else:
        host = json.load(open(os.path.join(pd, 'host.json'))) if os.path.isfile(os.path.join(pd, 'host.json')) \
            else {'ok': False, 'error': pi.get('error') or 'no host.json'}
tc = bool(tcs) and all(tcs)
# a request with no variant asks for the host tests only (hybrid quick of one variant): then the host part decides
ok = tc and bool(vs or host) and len(vs) == len(req.get('variants', [])) and all(v.get('ok') for v in vs) and \
    (host is None or bool(host.get('ok')))
out = {'schema': 'silma ci result v1', 'commit': sha, 'req': req.get('req'), 'session': req.get('session'),
       'verdict': 'PASS' if ok else 'FAIL', 'toolchain_ok': tc, 'secs': max([v.get('secs', 0) for v in vs] +
       [(host or {}).get('secs', 0)]), 'variants': vs, 'host': host, 'parts': parts, 'workflow': 2,
       'run': {'id': env('GITHUB_RUN_ID'), 'attempt': env('GITHUB_RUN_ATTEMPT'),
               'url': '%s/%s/actions/runs/%s' % (env('GITHUB_SERVER_URL'), env('GITHUB_REPOSITORY'), env('GITHUB_RUN_ID'))
               if env('GITHUB_RUN_ID') else None, 'runner': env('RUNNER_NAME'), 'jobs': env('CI_JOBS')}}
json.dump(out, open(os.path.join(res, 'verdict.json'), 'w'), indent=1, sort_keys=True)
print('verdict %s: %s%s' % (out['verdict'], ', '.join('%s %s (%d s)' % (v['variant'], 'ok' if v.get('ok') else 'FAIL',
      v.get('secs', 0)) for v in vs) or 'no variant', '; host %s' % ('ok' if host.get('ok') else 'FAIL') if host else ''))
EOF
    rm -rf "$d"
    for p in $(git for-each-ref --format='%(refname:lstrip=2)' refs/silma-parts/); do
        git push -q origin --delete "refs/heads/results-part/$SHORT/$p" 2>> "$RES/assemble.log" || true
        git update-ref -d "refs/silma-parts/$p"
    done
}

cmd_warm() {   # warm VARIANT: a plain build (warm.yml on the default branch: it fills the object cache)
    local a
    a=$(margs "$1") || { echo "warm: unknown variant $1" >&2; return 2; }
    # shellcheck disable=SC2086
    make -j"$JOBS" SILMA_JOBS="$JOBS" $a || echo "warm: the build of $1 failed (rc $?), its cache holds what was compiled"
}

cmd_verdict() {
    python3 -c 'import json,sys; v=json.load(open(sys.argv[1])).get("verdict"); print("verdict", v); sys.exit(v not in ("PASS", "FAIL"))' \
        "$RES/verdict.json"
}

IMAGES=0
case "${1:-}" in
run) cmd_run ;;
publish) cmd_publish "${2:-}" ;;
verdict) cmd_verdict ;;
plan) cmd_plan ;;
part) cmd_part "${2:-}" "${3:-}" ;;
push-part) cmd_push_part "${2:-}" "${3:-}" ;;
assemble) cmd_assemble ;;
warm) cmd_warm "${2:-}" ;;
*) echo "usage: job.sh run|publish [STATUS]|verdict|plan|part build V|part host|push-part NAME [STATUS]|assemble" >&2; exit 2 ;;
esac
