#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""fixed_map.py --asm DIR --records DIR --window FIRST:LAST --allow FILE [--jobs N] [--out FILE] MODULE ...

The XDATA objects of an image that lie at a fixed address (docs/banking.md, "Objects at fixed places"). The linker places
nothing there and reports nothing: an object with __at is a number in the compiler's assembly, without a size, so two of
them on the same bytes link without a word. This step of the link finds every such object of the modules the image links
(MODULE ...: names as in --asm, the compiler's assembly), asks the compiler for its size (the module compiled once more with
--debug, to assembly only; the command is the one of --records, which tools/build_cache/sdcc_cache.py wrote), and refuses
the image (exit 1) when
  OVERLAP     two objects have a byte in common and --allow does not name the pair
  WINDOW      an object lies in the linker's window (--window, hexadecimal), whose bytes the linker gives away
  PLACE       an object lies outside D700-DFFF and outside the window: the DDC RAM, the registers, or no memory
  UNKNOWN     an object at a fixed address whose size the compiler did not tell, or a module without a record
Hand-written modules count too: what stands behind .org in an area (ABS,XDATA).

--allow: lines "NAME NAME reason": two names for the same bytes on purpose. --out: the map, every object and every gap.
"""
import argparse
import collections
import concurrent.futures
import json
import os
import re
import subprocess
import sys
import tempfile

FIRST, LAST = 0xD700, 0xDFFF            # the fixed XDATA (kernel/kshared.h), below the DDC RAM at E000
EQUATE = re.compile(r'^(_\w+)\s*=\s*0x([0-9a-fA-F]+)\s*$', re.M)
# a symbol of the module in the compiler's debug records: scope, name, bytes, address space (F = external RAM)
RECORD = re.compile(r'^S:(?:G|F[^$]*|L[^$]*)\$(\w+)\$[^(]*\(\{(\d+)\}.*\),([A-Z]),\d+,\d+', re.M)
AREA = re.compile(r'^\s*\.area\s+\w+\s*(?:\(([^)]*)\))?')
ORG = re.compile(r'^\s*\.org\s+(0x[0-9A-Fa-f]+|\d+)\s*(?:;.*)?$')
LABEL = re.compile(r'^([A-Za-z_]\w*)::?\s*(?:;.*)?$')
SPACE = re.compile(r'^\s*\.ds\s+(0x[0-9A-Fa-f]+|\d+)\s*(?:;.*)?$')
Obj = collections.namedtuple('Obj', 'addr size name mod')


def compiled(mod, text, records):
    """the objects of a compiled module at a fixed XDATA address -> (objects, reasons)"""
    at = {n: int(a, 16) for n, a in EQUATE.findall(text)}
    if not any(a > 0xFF for a in at.values()):
        return [], []                   # special function registers only
    path = os.path.join(records, mod + '.json')
    if not os.path.exists(path):
        return [], ['UNKNOWN  %s: no record of its compile command (%s)' % (mod, path)]
    cmd = json.load(open(path))['command']
    with tempfile.TemporaryDirectory(prefix='fixed-map-') as tmp:
        out = os.path.join(tmp, 'm.asm')
        args = [x for i, x in enumerate(cmd) if x not in ('-c', '-o', '--dump-ast') and cmd[i - 1] != '-o']
        r = subprocess.run(args[:1] + ['-S', '--debug', '-o', out] + args[1:], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if r.returncode or not os.path.exists(out[:-4] + '.adb'):
            return [], ['UNKNOWN  %s: the compiler gave no debug records\n%s' % (mod, r.stdout)]
        known = debug_sizes(open(out[:-4] + '.adb', errors='replace').read())
    return sized(mod, at, known)


def debug_sizes(text):
    """name -> (bytes, address space letter) of the compiler's debug records"""
    return {'_' + n: (int(s), sp) for n, s, sp in RECORD.findall(text)}


def sized(mod, at, known):
    objs, bad = [], []
    for n, a in sorted(at.items(), key=lambda x: (x[1], x[0])):
        size, space = known.get(n, (0, '?'))
        if space == 'F' and size:
            objs.append(Obj(a, size, n[1:], mod))
        elif space in 'F?' and a > 0xFF:
            bad.append('UNKNOWN  %s of %s at %04X: the compiler told no size' % (n[1:], mod, a))
    return objs, bad


def written(mod, text):
    """the objects of a hand-written module: labels and .ds behind .org in an area (ABS,XDATA)"""
    objs, here, pos, name, start = [], False, None, None, None

    def end():
        if name and pos > start:
            objs.append(Obj(start, pos - start, name.lstrip('_'), mod))
    for ln in text.split('\n'):
        m = AREA.match(ln)
        if m:
            if here:
                end()
            attr = (m.group(1) or '').replace(' ', '').split(',')
            here, pos, name = 'ABS' in attr and 'XDATA' in attr, None, None
            continue
        if not here:
            continue
        o, l, s = ORG.match(ln), LABEL.match(ln), SPACE.match(ln)
        if o:
            end()
            pos, name, start = int(o.group(1), 0), None, None
        elif l and pos is not None:
            end()
            name, start = l.group(1), pos
        elif s and pos is not None:
            if name is None:
                name, start = 'unnamed', pos
            pos += int(s.group(1), 0)
    if here:
        end()
    return objs, []


def look(asm, records, mod):
    text = open(os.path.join(asm, mod + '.asm'), errors='replace').read()
    objs, bad = written(mod, text)
    if not os.path.exists(os.path.join(records, mod + '.json')) and not re.search(r'^; File Created by SDCC', text, re.M):
        return objs, bad
    more, worse = compiled(mod, text, records)
    return objs + more, bad + worse


def allow_list(path):
    """the pairs of names that may share bytes"""
    out = set()
    for k, ln in enumerate(open(path), 1):
        w = ln.split(None, 2)
        if not w or w[0].startswith('#'):
            continue
        if len(w) < 3:
            raise SystemExit('fixed_map: %s:%d: NAME NAME REASON' % (path, k))
        out.add(frozenset(w[:2]))
    return out


def span(o):
    return '%04X-%04X %s (%s)' % (o.addr, o.addr + o.size - 1, o.name, o.mod)


def judge(objs, window, allowed):
    """the reasons to refuse the image"""
    bad = []
    lo, hi = window
    objs = sorted(set(objs))
    for i, o in enumerate(objs):
        end = o.addr + o.size - 1
        if o.addr <= hi and end >= lo:
            bad.append("WINDOW   %s lies in the linker's window %04X-%04X" % (span(o), lo, hi))
        elif o.addr < FIRST or end > LAST:
            bad.append('PLACE    %s lies outside %04X-%04X' % (span(o), FIRST, LAST))
        for p in objs[i + 1:]:
            if p.addr > end:
                break
            if frozenset((o.name, p.name)) not in allowed:
                bad.append('OVERLAP  %s and %s' % (span(o), span(p)))
    return bad


def table(objs):
    """the map: every object and every gap of the fixed XDATA"""
    out, at = [], FIRST
    for o in sorted(set(objs)):
        if FIRST <= at < o.addr:
            out.append('%04X-%04X %5d  -' % (at, o.addr - 1, o.addr - at))
        out.append('%04X-%04X %5d  %s (%s)' % (o.addr, o.addr + o.size - 1, o.size, o.name, o.mod))
        at = max(at, o.addr + o.size)
    if at <= LAST:
        out.append('%04X-%04X %5d  -' % (at, LAST, LAST + 1 - at))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for n in ('--asm', '--records', '--window', '--allow'):
        ap.add_argument(n, required=True)
    ap.add_argument('--jobs', type=int, default=1)
    ap.add_argument('--out')
    ap.add_argument('modules', nargs='+')
    a = ap.parse_args()
    window = tuple(int(x, 16) for x in a.window.split(':'))
    objs, bad = [], []
    with concurrent.futures.ThreadPoolExecutor(max(1, a.jobs)) as ex:
        for o, b in ex.map(lambda m: look(a.asm, a.records, m), sorted(set(a.modules))):
            objs += o
            bad += b
    bad += judge(objs, window, allow_list(a.allow))
    text = table(objs)
    if a.out:
        with open(a.out, 'w') as f:
            f.write('\n'.join(text) + '\n')
    for b in bad:
        print('fixed_map: ' + b)
    if not bad:
        print('fixed_map: %d XDATA objects at fixed addresses, no byte twice' % len(set(objs)))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
