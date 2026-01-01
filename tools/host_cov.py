#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""host_cov.py HTDIR ROOT OUT_TSV UNCOVERED_TSV

Line and function coverage of the host tests (`make host-cov`): reads every .gcda of HTDIR with
`gcov --json-format`, joins the counts of one source file over all test binaries that link it (a line or function
counts as covered when any test ran it) and writes:
  OUT_TSV         file, lines, lines_hit, line_pct, funcs, funcs_hit; last row TOTAL
  UNCOVERED_TSV   file, function, start, end, length of every function no host test ran
Test sources (tests/) and files outside ROOT are left out. A firmware file that no host test links is not in the
table at all: the host tests cover lib/ and the services of `make host-core`; the rest runs only in emu2 and on the
bench.
"""
import glob
import json
import os
import subprocess
import sys


def main(argv):
    if len(argv) != 4:
        raise SystemExit(__doc__)
    ht, root, out, unc = argv[0], os.path.abspath(argv[1]), argv[2], argv[3]
    lines = {}  # file -> {line: count}
    funcs = {}  # file -> {name: [count, start, end]}
    gcdas = sorted(glob.glob(os.path.join(ht, '*.gcda')))
    if not gcdas:
        raise SystemExit('host_cov: no .gcda in %s (run the tests first)' % ht)
    for gcda in gcdas:
        r = subprocess.run(['gcov', '--json-format', '--stdout', gcda], cwd=root, capture_output=True, text=True,
                           check=True)
        for chunk in r.stdout.splitlines():
            chunk = chunk.strip()
            if not chunk.startswith('{'):
                continue
            for f in json.loads(chunk).get('files', []):
                name = os.path.relpath(os.path.join(root, f['file']), root)
                if name.startswith('..') or name.startswith('tests/'):
                    continue
                fl = lines.setdefault(name, {})
                for ln in f['lines']:
                    fl[ln['line_number']] = fl.get(ln['line_number'], 0) + ln['count']
                ff = funcs.setdefault(name, {})
                for fn in f.get('functions', []):
                    v = ff.setdefault(fn['demangled_name'], [0, fn['start_line'], fn['end_line']])
                    v[0] += fn['execution_count']
    tot = [0, 0, 0, 0]
    with open(out, 'w') as fp:
        fp.write('file\tlines\tlines_hit\tline_pct\tfuncs\tfuncs_hit\n')
        for name in sorted(lines):
            n = len(lines[name])
            hit = sum(1 for c in lines[name].values() if c > 0)
            nf = len(funcs.get(name, {}))
            fh = sum(1 for v in funcs.get(name, {}).values() if v[0] > 0)
            fp.write('%s\t%d\t%d\t%.1f\t%d\t%d\n' % (name, n, hit, 100.0 * hit / max(n, 1), nf, fh))
            tot = [tot[0] + n, tot[1] + hit, tot[2] + nf, tot[3] + fh]
        fp.write('TOTAL\t%d\t%d\t%.1f\t%d\t%d\n' % (tot[0], tot[1], 100.0 * tot[1] / max(tot[0], 1), tot[2], tot[3]))
    with open(unc, 'w') as fp:
        fp.write('file\tfunction\tstart\tend\tlength\n')
        for name in sorted(funcs):
            for fname, (c, s, e) in sorted(funcs[name].items(), key=lambda kv: kv[1][1]):
                if c == 0:
                    fp.write('%s\t%s\t%d\t%d\t%d\n' % (name, fname, s, e, e - s + 1))
    print('host_cov: %d files, lines %d / %d (%.1f %%), functions %d / %d; %s' % (
        len(lines), tot[1], tot[0], 100.0 * tot[1] / max(tot[0], 1), tot[3], tot[2], out))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
