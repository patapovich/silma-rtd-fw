#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""asm_flatten.py - a hand-written .s file with the board's macros written out, for the assembler and the gates.

usage: asm_flatten.py IN.s OUT.asm [MACROS.s ...]

A file that IN.s includes by its plain name and that is given as MACROS.s is not left to the assembler: its .include
line goes, and every line of IN.s that names one of its macros becomes the lines of that macro. The gates read the
.asm text (tools/gates/asmscan.py), so a register write inside a macro would be invisible to them otherwise. Macros
have no parameters and do not use each other. A line 'NAME = 0x1234' of MACROS.s is a constant: IN.s gets the number in
the place of the name. Any other line, and any other .include, is copied as it is. Every macro and constant has to be used, or
left out by name: a comment line '; left out: NAME ...' of IN.s.
"""
import os
import re
import sys

MACRO = re.compile(r'^\s*\.macro\s+(\w+)\s*(;.*)?$')
ENDM = re.compile(r'^\s*\.endm\b')
INCLUDE = re.compile(r'^\s*\.include\s+"([^"]+)"')
CONST = re.compile(r'^\s*(\w+)\s*=\s*(0x[0-9A-F]{2,4})\s*(;.*)?$')
LEFT = re.compile(r'^\s*; left out: ((?:\w+ ?)+)$')
WORD = re.compile(r'^\s+(\w+)\s*(;.*)?$')


def die(msg):
    sys.exit('asm_flatten: ' + msg)


def macros(path):
    """({macro: [lines]}, {constant: number as written}) of a macro file; code outside a macro is an error"""
    out, consts, name = {}, {}, None
    with open(path) as fh:
        for no, ln in enumerate(fh.read().split('\n'), 1):
            m = MACRO.match(ln)
            if m:
                if name or m.group(1) in out:
                    die('%s:%d: macro %s inside a macro or defined twice' % (path, no, m.group(1)))
                name = m.group(1)
                out[name] = []
            elif ENDM.match(ln):
                if not name:
                    die('%s:%d: .endm without a macro' % (path, no))
                name = None
            elif name:
                out[name].append(ln)
            elif CONST.match(ln):
                n, v = CONST.match(ln).group(1, 2)
                if n in consts:
                    die('%s:%d: constant %s defined twice' % (path, no, n))
                consts[n] = v
            elif ln.split(';', 1)[0].strip():
                die('%s:%d: code outside a macro' % (path, no))
    if name:
        die('%s: macro %s has no .endm' % (path, name))
    for n, body in out.items():
        for ln in body:
            m = WORD.match(ln)
            if m and m.group(1) in out:
                die('%s: macro %s uses macro %s' % (path, n, m.group(1)))
    return out, consts


def flatten(src, files):
    """the text of SRC with the macros of FILES written out"""
    names = {os.path.basename(p): p for p in files}
    known, consts, used, left, out = {}, {}, set(), set(), []

    def number(m):
        """the constant's number; any other word as it is"""
        if m.group(0) not in consts:
            return m.group(0)
        used.add(m.group(0))
        return consts[m.group(0)]

    with open(src) as fh:
        text = fh.read()
    for no, ln in enumerate(text.split('\n'), 1):
        m = INCLUDE.match(ln)
        if m and m.group(1) in names:
            bodies, numbers = macros(names[m.group(1)])
            for n in list(bodies) + list(numbers):
                if n in known or n in consts:
                    die('%s:%d: macro %s is defined twice' % (src, no, n))
            known.update(bodies)
            consts.update(numbers)
            continue
        m = LEFT.match(ln)
        if m:
            left |= set(m.group(1).split())
        m = WORD.match(ln)
        if m and m.group(1) in known:
            used.add(m.group(1))
            out += known[m.group(1)]
            continue
        code, semi, note = ln.partition(';')
        out.append(re.sub(r'\b[A-Za-z_]\w*\b', number, code) + semi + note)
    names = set(known) | set(consts)
    if left - names or left & used:
        die('%s: left out, but used or not there: %s' % (src, ' '.join(sorted(left - names | left & used))))
    rest = names - used - left
    if rest:
        die('%s: macro or constant not used: %s' % (src, ' '.join(sorted(rest))))
    return '\n'.join(out)


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    text = flatten(argv[1], argv[3:])
    with open(argv[2], 'w') as fh:
        fh.write(text)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
