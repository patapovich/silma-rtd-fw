#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_kdoc.py ROOT

Every function a header declares or defines (inline) has a kernel-doc block ('/**', ' * name() - ...'), at the prototype or at the
definition in a .c file (the place the kernel uses), and each block that documents parameters names exactly the
parameters of the prototype (docs/DECISIONS.md 2026-12-07, Idiom). Generated headers of chip/<chip>/ are not read.
  KDOC-NONE   no block for a declared function
  KDOC-PARAM  '@name:' lines of the block and the parameters of the prototype differ
Exit 1 on any finding.
"""
import os, re, sys

DIRS = ('chip', 'hal', 'ip', 'kernel', 'lib', 'port', 'svc', 'ui', 'variant')
BLOCK = re.compile(r'/\*\*\n \* (\w+)\(\)(.*?)\*/', re.S)
PROTO = re.compile(r'^(?!typedef\b|return\b|else\b|#)([A-Za-z_][\w \*]*?[\s\*])(\w+)\(((?:[^;{}()]|\([^;{}()]*\))*)\)([\w\s]*)[;{]', re.M)
COMMENT = re.compile(r'/\*.*?\*/|//[^\n]*', re.S)
GENERATED = re.compile(r'^chip/[^/]+/')


def main():
    root = sys.argv[1]
    docs, protos = {}, []
    for d in DIRS:
        for dp, _dn, fn in os.walk(os.path.join(root, d)):
            for f in sorted(fn):
                rel = os.path.relpath(os.path.join(dp, f), root)
                if not f.endswith(('.c', '.h')):
                    continue
                text = open(os.path.join(root, rel), encoding='utf-8').read()
                for m in BLOCK.finditer(text):
                    docs.setdefault(m.group(1), []).append((rel, m.group(2)))
                if f.endswith('.h') and not GENERATED.match(rel):
                    code = COMMENT.sub(lambda m: re.sub(r'[^\n]', ' ', m.group(0)), text)
                    for m in PROTO.finditer(code):
                        if not m.group(2).startswith('__') and m.group(2) != 'PLACED_AT':       # an object, not a function
                            protos.append((rel, code.count('\n', 0, m.start(2)) + 1, m.group(2), m.group(3)))
    bad = 0
    for rel, no, name, args in protos:
        if name not in docs:
            print('KDOC-NONE  %s:%d %s() has no kernel-doc block' % (rel, no, name))
            bad += 1
            continue
        flat = re.sub(r'\(\s*\*\s*(\w+)\s*\)\s*\([^()]*\)', r' \1', args)  # pointer to function: its name
        want = [re.search(r'(\w+)\s*(?:\[[^\]]*\])?$', a.strip()).group(1) for a in flat.split(',')
                if a.strip() not in ('', 'void')]
        for where, body in docs[name]:
            have = re.findall(r'^ \* @(\w+):', body, re.M)
            if have != want:
                print('KDOC-PARAM %s: block of %s() names (%s), the prototype has (%s)' % (
                    where, name, ', '.join(have), ', '.join(want)))
                bad += 1
    print('# gate_kdoc: %d declared functions, %d findings' % (len(protos), bad))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
