#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""asm_flatten.py - a hand-written .s file with the board's macros written out, for the assembler and the gates.

usage: asm_flatten.py IN.s OUT.asm [MACROS.s ...]

A file that IN.s includes by its plain name and that is given as MACROS.s is not left to the assembler: its .include
line goes, and every line of IN.s that names one of its macros becomes the lines of that macro. The gates read the
.asm text (tools/gates/asmscan.py), so a register write inside a macro would be invisible to them otherwise. Macros
have no parameters and do not use each other. Any other line, and any other .include, is copied as it is.
"""
import os
import re
import sys

MACRO = re.compile(r'^\s*\.macro\s+(\w+)\s*(;.*)?$')
ENDM = re.compile(r'^\s*\.endm\b')
INCLUDE = re.compile(r'^\s*\.include\s+"([^"]+)"')
WORD = re.compile(r'^\s+(\w+)\s*(;.*)?$')


def die(msg):
    sys.exit('asm_flatten: ' + msg)


def macros(path):
    """{name: [lines]} of a macro file; code outside a macro is an error"""
    out, name = {}, None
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
            elif ln.split(';', 1)[0].strip():
                die('%s:%d: code outside a macro' % (path, no))
    if name:
        die('%s: macro %s has no .endm' % (path, name))
    for n, body in out.items():
        for ln in body:
            m = WORD.match(ln)
            if m and m.group(1) in out:
                die('%s: macro %s uses macro %s' % (path, n, m.group(1)))
    return out


def flatten(src, files):
    """the text of SRC with the macros of FILES written out"""
    names = {os.path.basename(p): p for p in files}
    known, used, out = {}, set(), []
    with open(src) as fh:
        text = fh.read()
    for no, ln in enumerate(text.split('\n'), 1):
        m = INCLUDE.match(ln)
        if m and m.group(1) in names:
            for n, body in macros(names[m.group(1)]).items():
                if n in known:
                    die('%s:%d: macro %s is defined twice' % (src, no, n))
                known[n] = body
            continue
        m = WORD.match(ln)
        if m and m.group(1) in known:
            used.add(m.group(1))
            out += known[m.group(1)]
            continue
        out.append(ln)
    if set(known) - used:
        die('%s: macro not used: %s' % (src, ' '.join(sorted(set(known) - used))))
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
