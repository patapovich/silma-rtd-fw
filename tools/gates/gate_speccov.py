#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_speccov.py SPEC_DIR ASM_DIR NOI --chip CHIP [--sfr chip/<chip>/sfr.h]

Clean-room rule: code is written from spec/ only. Every register the firmware names or touches must be a row of
the spec's register table (spec/chip/<chip>/regs.tsv, every row whatever its use column says):
  SFR    every '__sfr __at(0xNN)' / '__sbit __at(0xNN)' of the SFR header but the core test dump names
         CT_SFR_<NN> is a page SFR row (the 8051 core
         registers ACC and B need no row)
  ASM    every constant-address MOVX in register space (scaler pages 0x0000-0xD6FF, MCU registers
         0xFD00-0xFFFF) of the generated code is a spec address
Exit 1 on any address outside the spec.
"""
import csv, os, re, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import asmscan
import seqsites

CORE_SFR = {0xE0, 0xF0, 0x82, 0x83}     # ACC, B, DPL, DPH
CORE_DUMP_PREFIX = 'CT_SFR_'            # sfr.h names of the core test dump (tools/gen_regs.py)


def spec_addrs(spec, chip):
    xd, sfr = set(), set()
    for r in csv.DictReader(open(os.path.join(spec, 'chip', chip, 'regs.tsv'), newline=''), delimiter='\t'):
        try:
            v = int(r['addr'], 16)
        except (KeyError, ValueError, TypeError):
            continue
        (sfr if r['page'] == 'SFR' else xd).add(v)
    return xd, sfr


def main():
    rows, errs0, seq_on = seqsites.check(sys.argv)
    args = sys.argv[1:]
    if '--chip' not in args:
        sys.exit('gate_speccov: --chip CHIP names the register table spec/chip/<chip>/regs.tsv')
    chip = args[args.index('--chip') + 1]
    regs = 'spec/chip/%s/regs.tsv' % chip
    sfrh = args[args.index('--sfr') + 1] if '--sfr' in args else 'chip/%s/sfr.h' % chip
    pos = [x for i, x in enumerate(args) if not x.startswith('--') and (i == 0 or not args[i - 1].startswith('--'))]
    spec, asm_dir, noi = pos[0], pos[1], pos[2]
    xd, sfr = spec_addrs(spec, chip)
    errs = []
    n_sfr = 0
    for no, ln in enumerate(open(sfrh), 1):
        m = re.match(r'^__(sfr|sbit)\s+__at\((0x[0-9A-Fa-f]+)\)\s+(\w+);', ln)
        if m:
            n_sfr += 1
            v = int(m.group(2), 16)
            byte = v if m.group(1) == 'sfr' else (v & 0xF8)
            # CT_SFR_<NN>: the DEBUG core test dump reads every direct address once (spec/core_test.md test 1,
            # generated, read only): those names need no row
            if byte not in sfr and byte not in CORE_SFR and not m.group(3).startswith(CORE_DUMP_PREFIX):
                errs.append('SFR   %s:%d %s 0x%02X is not an SFR row of %s' % (sfrh, no, m.group(3), byte, regs))
    syms = asmscan.load_noi(noi)
    rst = asmscan.load_rst_syms(asm_dir)
    seen = {}
    for f in asmscan.load(asm_dir):
        for ev, i, d, v in asmscan.track(f, dict(syms, **rst.get(f.module, {}))):
            if ev not in ('rd', 'wr') or d is None:
                continue
            if d < 0xD700 or d >= 0xFD00:
                seen.setdefault(d, '%s:%s %s' % (f.module, f.name, i.src or ''))
    for d, where in sorted(seen.items()):
        if d not in xd:
            errs.append('ASM   0x%04X accessed by %s is not in %s' % (d, where, regs))
    for r in rows:     # step-table rows (seqsites.py): writes and polls of their callers
        if r.get('addr') is not None and r['addr'] not in xd:
            errs.append('SEQ   0x%04X in %s is not in %s' % (r['addr'], r['where'], regs))
    errs = errs0 + errs
    for e in errs:
        print(e)
    print('# gate_speccov: %d SFR names, %d register addresses in the code, %d outside the spec' % (
        n_sfr, len(seen), len(errs)))
    sys.exit(1 if errs else 0)


if __name__ == '__main__':
    main()
