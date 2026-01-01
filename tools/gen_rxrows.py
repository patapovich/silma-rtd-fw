#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_rxrows.py [--check] - the rows of the receiver PHY lock of a chip whose lock is a step table with slots.

Reads spec/chip/<chip>/rxphy_rows.tsv (one line per parameter slot: its key, one value per row of the TMDS clock) and
writes chip/<chip>/rxphy_rows.h and .c: rxphy_rows[row][slot], each value in its place in the byte, so a row is the
params argument of seq_run(). Checked here, against files the build uses:
  - the columns are the rows of CHIP_TMDS_BAND_LO_100KHZ (chip/<chip>/chip_cfg.h);
  - the lines are the slots of the step table rx_lock in their order (chip/<chip>/seq_tables.h), then 'adapt', the
    slot of rx_adapt;
  - a value fits the writable field or register of its key (spec/chip/<chip>/regs.tsv);
  - the dividers of a row belong together (ratios()).
With a column key_port3 the same values also go to chip/<chip>/rxphy_port3_rows.h and .c, each in its place at that receiver port.
The other chip form (whole band rows with a read-back) is tools/gen_rxphy.py: a chip without the table has nothing here. --check compares the committed files
with a fresh generation, whitespace ignored.
"""
import argparse
import csv
import os
import re
import sys
import textwrap

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
from style import cfmt  # noqa: E402
import target  # noqa: E402

CHIP = target.load(ROOT).chip
SPEC = 'spec/chip/%s/rxphy_rows.tsv' % CHIP
ADAPT = 'adapt'               # the slot of the step table rx_adapt, last byte of a row
SEEN = 'seen'                 # the line with the evidence of a whole row
BYTE = 0xFF
KEY2 = 'key_port3'            # a chip with a second receiver port whose PHY has another layout: where the value goes there


def die(msg):
    sys.exit('gen_rxrows: ' + msg)


def text(path):
    with open(os.path.join(ROOT, path)) as f:
        return f.read()


def table(path):
    lines = [ln for ln in text(path).splitlines() if ln.strip() and not ln.startswith('#')]
    return list(csv.DictReader(lines, delimiter='\t'))


def clocks():
    """lowest clock of every row, 0.1 MHz"""
    m = re.search(r'#define CHIP_TMDS_BAND_LO_100KHZ((?:.*\\\n)*.*)\n', text('chip/%s/chip_cfg.h' % CHIP))
    if not m:
        die('no CHIP_TMDS_BAND_LO_100KHZ in chip/%s/chip_cfg.h' % CHIP)
    return [int(v) for v in re.findall(r'(\d+)u', m.group(1))]


def slots():
    """slot names of the step table rx_lock in their order"""
    found = re.findall(r'#define SEQ_RX_LOCK_P_(\w+)\s+(\d+)u', text('chip/%s/seq_tables.h' % CHIP))
    return [n.lower() for n, i in sorted(found, key=lambda f: int(f[1]))]


def place(regs, key):
    """(shift, top value) of a key: a field, or a whole register"""
    r = regs.get(key)
    if r is None:
        die('%s: no key %s in the register table of %s' % (SPEC, key, CHIP))
    if not r['field']:
        return 0, BYTE
    if r['access'] != 'RW':
        die('%s: %s is not writable (%s)' % (SPEC, key, r['access']))
    hi, _, lo = r['bits'].partition(':')
    lo = int(lo or hi)
    return lo, (1 << (int(hi) - lo + 1)) - 1


def ratios(rows, cols):
    """The oscillator runs at 5 clocks a symbol, times the output divider: 10 x 2^(rate_div - 1) times the TMDS clock.
    The PLL makes that of the clock, (divn + 4) / 2^prediv, and the frequency lock detector expects it: in ref_div + 1
    clocks it counts oscillator / 5, cdr_div + 1, whose bit 8 stays at its reset value 1. With rate_div 0 the oscillator
    runs at half the bit rate; the factory firmware leaves the two dividers of the PLL as they are there, so nothing is
    asked of them (each lane has its own oscillator above 200 MHz)."""
    for c in cols:
        v = {p: int(r[c], 0) for p, r in rows.items()}
        times = 10 << v['rate_div'] >> 1
        ref = v['ref_div'] | v['ref_div_hi'] << 8
        if v['rate_div'] and v['divn'] + 4 != times << v['prediv'] or (ref + 1) * times != 5 * (v['cdr_div'] + 0x100 + 1) or \
                v['cdr_rate'] != v['rate_div']:
            die('%s: %s: divn, prediv, ref_div, cdr_div, rate_div and cdr_rate do not belong together' % (SPEC, c))


def load():
    """(clocks, [(param, key, meaning, source, [byte per row], [the same at port D3])], [evidence per row],
    [(param, [value of the field per row])])"""
    lows = clocks()
    cols = ['from_%d' % c for c in lows]
    ratios({r['param']: r for r in table(SPEC) if r['param'] != SEEN}, cols)
    regs = {r['key']: r for r in table('spec/chip/%s/regs.tsv' % CHIP)}
    out, seen, plain = [], [], []
    for r in table(SPEC):
        if [c for c in r if c.startswith('from_')] != cols:
            die('%s: the columns are not the rows of CHIP_TMDS_BAND_LO_100KHZ (%s)' % (SPEC, ' '.join(cols)))
        if r['param'] == SEEN:
            seen = [r[c] for c in cols]
            continue
        shift, top = place(regs, r['key'])
        vals = [int(r[c], 0) for c in cols]
        if any(not 0 <= v <= top for v in vals):
            die('%s: %s: a value does not fit %s' % (SPEC, r['param'], r['key']))
        two = []
        if r.get(KEY2):
            shift2, top2 = place(regs, r[KEY2])
            if top2 != top:
                die('%s: %s: %s is not as wide as %s' % (SPEC, r['param'], r[KEY2], r['key']))
            two = [v << shift2 for v in vals]
        plain.append((r['param'], vals))
        out.append((r['param'], r['key'], r['meaning'], r.get('source') or '', [v << shift for v in vals], two))
    if [p[0] for p in out] != slots() + [ADAPT]:
        die('%s: the params are not the slots of the step table rx_lock (%s), then %s' % (SPEC, ' '.join(slots()), ADAPT))
    if not seen:
        die('%s: no line "%s"' % (SPEC, SEEN))
    if len({bool(p[5]) for p in out}) != 1:
        die('%s: a line without its %s' % (SPEC, KEY2))
    return lows, out, seen, plain


def comment(words):
    """a comment on one line, or the block form when it is longer than that"""
    if len(words) <= 92:
        return '/* %s */' % words
    return '/*\n * ' + '\n * '.join(textwrap.wrap(words, 96)) + '\n */'


def gen_h(lows, rows, seen, plain):
    guard = 'SILMA_CHIP_%s_RXPHY_ROWS_H' % CHIP.upper()
    defs = ''.join('%s\n#define RXPHY_ROW_%s %du\n' % (comment('%s (%s)' % (m, k)), p.upper(), i)
                   for i, (p, k, m, _, _, _) in enumerate(rows))
    names = ''.join('/* from %d.%d MHz: %s */\n%s' % (low // 10, low % 10, seen[i], ''.join(
        '#define RXPHY_FROM%d_%s 0x%02Xu\n' % (low, p.upper(), vals[i]) for p, vals in plain)) for i, low in enumerate(lows))
    return ('/* SPDX-License-Identifier: GPL-2.0-or-later */\n/* Copyright (C) 2026 The Silma authors */\n'
            '/*\n * Generated by tools/gen_rxrows.py from %s; do not edit (make rxphy).\n'
            ' * Rows of the receiver PHY lock: the slots of the step table rx_lock, then the slot of rx_adapt.\n */\n'
            '#ifndef %s\n#define %s\n\n#include <stdint.h>\n\n#include "chip/chip.h"\n#include "port/compiler.h"\n\n'
            '%s\n/* bytes of a row */\n#define RXPHY_ROW_BYTES %du\n\n'
            '/*\n * the same values by name, each as its field has it, for code with rows of its own (loader/first_rxphy.c);\n'
            ' * FROM<lowest clock in 0.1 MHz>\n */\n%s\n'
            'extern const uint8_t CODE rxphy_rows[CHIP_TMDS_BANDS][RXPHY_ROW_BYTES];\n\n#endif /* %s */\n'
            % (SPEC, guard, guard, defs, len(rows), names, guard))


def gen_c(lows, rows, seen):
    body = ''
    for i, low in enumerate(lows):
        body += '\t/* from %d.%d MHz: %s */\n\t{ %s },\n' % (low // 10, low % 10, seen[i], ', '.join('0x%02Xu' % r[4][i] for r in rows))
    src = sorted({s for r in rows for s in r[3].split(';') if s})
    return ('// SPDX-License-Identifier: GPL-2.0-or-later\n/* Copyright (C) 2026 The Silma authors */\n'
            '/*\n * Generated by tools/gen_rxrows.py from %s; do not edit (make rxphy).\n */\n'
            '#include "chip/%s/rxphy_rows.h"\n\n'
            '%s/* order of the bytes: RXPHY_ROW_* */\nconst uint8_t CODE rxphy_rows[CHIP_TMDS_BANDS][RXPHY_ROW_BYTES] = {\n%s};\n'
            % (SPEC, CHIP, '/* %s */\n' % ', '.join(src) if src else '', body))


def gen2_h():
    guard = 'SILMA_CHIP_%s_RXPHY_PORT3_ROWS_H' % CHIP.upper()
    return ('/* SPDX-License-Identifier: GPL-2.0-or-later */\n/* Copyright (C) 2026 The Silma authors */\n'
            '/*\n * Generated by tools/gen_rxrows.py from %s; do not edit (make rxphy).\n'
            ' * The rows of rxphy_rows.h with every value in its place at port D3 (column %s).\n */\n'
            '#ifndef %s\n#define %s\n\n#include "chip/%s/rxphy_rows.h"\n\n'
            'extern const uint8_t CODE rxphy_port3_rows[CHIP_TMDS_BANDS][RXPHY_ROW_BYTES];\n\n#endif /* %s */\n'
            % (SPEC, KEY2, guard, guard, CHIP, guard))


def gen2_c(lows, rows):
    body = ''
    for i, low in enumerate(lows):
        body += '\t/* from %d.%d MHz */\n\t{ %s },\n' % (low // 10, low % 10, ', '.join('0x%02Xu' % r[5][i] for r in rows))
    return ('// SPDX-License-Identifier: GPL-2.0-or-later\n/* Copyright (C) 2026 The Silma authors */\n'
            '/*\n * Generated by tools/gen_rxrows.py from %s; do not edit (make rxphy).\n'
            ' * The evidence of the values is that of rxphy_rows.c (port D2); for port D3 the table of\n * spec tells what was measured.\n */\n'
            '#include "chip/%s/rxphy_port3_rows.h"\n\n'
            '/* order of the bytes: RXPHY_ROW_* */\nconst uint8_t CODE rxphy_port3_rows[CHIP_TMDS_BANDS][RXPHY_ROW_BYTES] = {\n%s};\n'
            % (SPEC, CHIP, body))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--check', action='store_true', help='fail if a committed file is stale')
    a = ap.parse_args()
    if not os.path.exists(os.path.join(ROOT, SPEC)):
        print('gen_rxrows: %s has no %s' % (CHIP, SPEC))
        return
    lows, rows, seen, plain = load()
    files = {'chip/%s/rxphy_rows.h' % CHIP: gen_h(lows, rows, seen, plain), 'chip/%s/rxphy_rows.c' % CHIP: gen_c(lows, rows, seen)}
    if rows[0][5]:
        files.update({'chip/%s/rxphy_port3_rows.h' % CHIP: gen2_h(), 'chip/%s/rxphy_port3_rows.c' % CHIP: gen2_c(lows, rows)})
    if a.check:
        stale = [n for n, t in files.items()
                 if not os.path.exists(os.path.join(ROOT, n)) or cfmt.squash(text(n)) != cfmt.squash(t)]
        if stale:
            die('stale: %s (run: make rxphy)' % ' '.join(stale))
        print('gen_rxrows: %d rows of %d bytes: fresh' % (len(lows), len(rows)))
        return
    for n, t in cfmt.format_generated(files, 'gen_rxrows').items():
        with open(os.path.join(ROOT, n), 'w') as f:
            f.write(t)
        print('gen_rxrows: wrote %s' % n)


if __name__ == '__main__':
    main()
