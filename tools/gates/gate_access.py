#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_access.py FIELDS_JSON ASM_DIR NOI [--report OUT]

Register access of the generated code against the access column of spec/chip/<chip>/regs.tsv (fields.json made by
tools/gen_regs.py). Every constant-address MOVX write in register space (scaler pages 0x0000-0xD6FF, MCU registers
0xFD00-0xFFFF) is checked against the fields that the M0 and M1a tables (use m0 / m1a) give for its register (the
M1b rows only where those tables have none; per bit the narrowest field row decides):
  ACC-RO    FAIL  a write to a register whose specified bits are all RO or reserved (no writable field)
  ACC-ROVAL FAIL  a known written value with a 1 in an RO or reserved bit whose write value is 0
  ACC-W1C   INFO  a write to a register with W1C bits outside reg_clear() / the byte composer (the generated code
                  does not show which helper wrote it: every such write is listed; a failure from step S3 on, when the
                  code uses the field helpers, spec/chip/README.md)
  ACC-RW4   INFO  a write of a double-buffered (RW4) field; its apply strobe (or 'unknown') is named
Exit 1 on any FAIL.
"""
import json, os, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import asmscan
import seqsites

CODE_USES = ('m0', 'm1a')


def registers(fj):
    regs = {}
    for r in fj['rows']:
        if not r['is_field'] or r['page'] in ('SFR', 'XDATA') or r['port']:
            continue
        regs.setdefault(r['xaddr'], []).append(r)
    out = {}
    for a, rows in regs.items():
        used = [r for r in rows if set(r['use'].split(',')) & set(CODE_USES)]
        rows = used or rows
        acc, wv, apply_ = {}, {}, {}
        for bit in range(8):
            cov = [r for r in rows if r['mask'] >> bit & 1]
            if not cov:
                continue
            w = min(bin(r['mask']).count('1') for r in cov)
            n = [r for r in cov if bin(r['mask']).count('1') == w][0]
            acc[bit] = n['access']
            sh = (n['mask'] & -n['mask']).bit_length() - 1
            v = int((n['write_value'] or '0').split()[0], 0)
            wv[bit] = ((v << sh) >> bit) & 1
            if n['access'] == 'RW4':
                apply_[n['key']] = n['apply'] or 'unknown'
        out[a] = {'acc': acc, 'wv': wv, 'apply': apply_, 'keys': sorted({r['key'] for r in rows})}
    return out


def main():
    rows, seq_errs, seq_on = seqsites.check(sys.argv)
    args = sys.argv[1:]
    report = args[args.index('--report') + 1] if '--report' in args else None
    pos = [x for i, x in enumerate(args) if not x.startswith('--') and (i == 0 or not args[i - 1].startswith('--'))]
    fj, asm_dir, noi = json.load(open(pos[0])), pos[1], pos[2]
    regs = registers(fj)
    syms = asmscan.load_noi(noi)
    rst = asmscan.load_rst_syms(asm_dir)
    errs, info = [], []
    n_wr = 0
    for f in asmscan.load(asm_dir):
        for ev, i, d, v in asmscan.track(f, dict(syms, **rst.get(f.module, {}))):
            if ev != 'wr' or d is None or 0xD700 <= d < 0xFD00:
                continue
            n_wr += 1
            g = regs.get(d)
            if not g:
                continue
            where = '%s:%s %s' % (f.module, f.name, i.src or '')
            acc = g['acc']
            wr = [b for b, a in acc.items() if a in ('RW', 'WO', 'RW4', 'W1C')]
            ro = [b for b, a in acc.items() if a in ('RO', 'RSV')]
            if acc and not wr:
                errs.append('ACC-RO    0x%04X written by %s: every specified bit is RO or reserved (%s)' % (
                    d, where, ', '.join(g['keys'])))
                continue
            if v is not None:
                bad = [b for b in ro if (v >> b & 1) and not g['wv'][b]]
                if bad:
                    errs.append('ACC-ROVAL 0x%04X written 0x%02X by %s: RO/reserved bit(s) %s set (write value 0)' % (
                        d, v, where, ','.join(map(str, sorted(bad, reverse=True)))))
            w1c = [b for b, a in acc.items() if a == 'W1C']
            if w1c:
                info.append('ACC-W1C   0x%04X (W1C bits %s) written %s by %s' % (
                    d, ','.join(map(str, sorted(w1c, reverse=True))), 'unknown value' if v is None else '0x%02X' % v,
                    where))
            for k, ap in sorted(g['apply'].items()):
                info.append('ACC-RW4   0x%04X %s written by %s; apply %s' % (d, k, where, ap))
    for r in rows:     # step-table rows (seqsites.py): only the bits under the mask are written
        w = seqsites.written(r)
        g = regs.get(w[0]) if w else None
        if not g or not g['acc']:
            continue
        d, v, mask = w
        n_wr += 1
        acc = g['acc']
        if not [b for b, a in acc.items() if a in ('RW', 'WO', 'RW4', 'W1C') and mask >> b & 1]:
            errs.append('ACC-RO    0x%04X written by %s: every written bit is RO or reserved (%s)' % (
                d, r['where'], ', '.join(g['keys'])))
            continue
        w1c = [b for b, a in acc.items() if a == 'W1C' and mask >> b & 1]
        if w1c:
            errs.append('ACC-W1C   0x%04X bit(s) %s written by %s: W1C only through the clear helper' % (
                d, ','.join(map(str, sorted(w1c, reverse=True))), r['where']))
        bad = [b for b, a in acc.items() if a in ('RO', 'RSV') and mask >> b & 1 and (v is None or v >> b & 1)
               and not g['wv'][b]]
        if bad:
            errs.append('ACC-ROVAL 0x%04X written by %s: RO/reserved bit(s) %s set or unknown' % (
                d, r['where'], ','.join(map(str, sorted(bad, reverse=True)))))
    errs = seq_errs + errs
    lines = errs + ['INFO ' + x for x in info]
    for e in errs:
        print(e)
    summary = '# gate_access: %d register writes, %d failures, %d W1C writes and %d RW4 writes listed (INFO)' % (
        n_wr, len(errs), sum(1 for x in info if x.startswith('ACC-W1C')), sum(1 for x in info if x.startswith('ACC-RW4')))
    if report:
        open(report, 'w').write('\n'.join(lines + [summary]) + '\n')
    print(summary)
    sys.exit(1 if errs else 0)


if __name__ == '__main__':
    main()
