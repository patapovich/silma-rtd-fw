#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_docs.py ROOT

The documentation matches the tree it describes. Read: README.md, CONTRIBUTING.md and every .md file under docs/,
spec/, tests/, third_party/ and tools/ (not tools/third_party/). Links inside code fences are not read.
  DOC-LINK   a relative link [text](path#heading) whose file, directory or heading does not exist
  DOC-PATH   a path in backticks (`svc/svc_led.c`) that is not in the tree: read from the repository root, in spec/
             also from spec/, and from the file's own folder; `name` without an extension may mean name.c, name.h, ...,
             `tools/name.function` the function of a tool. Placeholders (<chip>, *, {a,b}) and build/ are not checked
  DOC-MAKE   `make target` in backticks, or a line of a code fence, with a target the Makefile does not have
  DOC-FUNC   in the guides (GUIDES): a function or macro `name()` that no source file names
  DOC-DIR    a top-level directory docs/architecture.md does not name (`dir/`)
  DOC-BOOK   docs/regbook/ differs from a fresh generation of tools/gen_regbook.py (make regs)
RECORDS are dated records of what was true then: links, paths and targets in them are not checked.
A tree without docs/architecture.md (an extract that leaves the documentation out) has nothing to check: pass.
Exit 1 on any finding.
"""
import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import gen_regbook  # noqa: E402

TOP = ('README.md', 'CONTRIBUTING.md')
DIRS = ('docs', 'spec', 'tests', 'third_party', 'tools')
SKIP = ('tools/third_party',)
RECORDS = ('docs/DECISIONS.md', 'docs/M0.md', 'docs/M1a.md', 'docs/proofs/', 'spec/QUESTIONS.md')
GUIDES = ('docs/developer-guide.md', 'docs/porting-guide.md')
ARCH = 'docs/architecture.md'
CODE = ('board', 'chip', 'hal', 'ip', 'kernel', 'lib', 'loader', 'panel', 'port', 'svc', 'tests', 'ui')
NOT_CODE = ('docs', 'private')   # top-level folders DOC-DIR does not ask for
SUFFIXES = ('', '.c', '.h', '.s', '.py', '.sh', '.md', '.tsv')
LINK = re.compile(r'\[[^\]\n]*\]\(([^)\s]+)\)')
PATH = re.compile(r'`([A-Za-z_.][\w./-]*/[\w./-]*)`')
MAKE = re.compile(r'`make (?:[A-Z_]+=[^\s`]+ )*([a-z][\w-]*)')
MAKE_FENCE = re.compile(r'^\s*(?:\$ )?make (?:[A-Z_]+=[^\s`]+ )*([a-z][\w-]*)', re.M)
FUNC = re.compile(r'`(\w+)\(\)`')
FENCE = re.compile(r'^```.*?^```[^\n]*$', re.M | re.S)


def read(root, rel):
    with open(os.path.join(root, rel), encoding='utf-8') as f:
        return f.read()


def documents(root):
    out = [f for f in TOP if os.path.isfile(os.path.join(root, f))]
    for d in DIRS:
        for dp, dn, fn in os.walk(os.path.join(root, d)):
            rel = os.path.relpath(dp, root)
            dn[:] = sorted(x for x in dn if '%s/%s' % (rel, x) not in SKIP)
            out += ['%s/%s' % (rel, f) for f in sorted(fn) if f.endswith('.md')]
    return out


def slug(heading):
    """the anchor a Markdown viewer gives a heading"""
    h = re.sub(r'\[([^\]]*)\]\([^)]*\)', r'\1', heading).replace('`', '').strip().lower()
    return re.sub(r'[^\w\- ]', '', h).replace(' ', '-')


def anchors(text):
    out, seen = set(), {}
    for m in re.finditer(r'^#{1,6} +(.+?) *#*$', FENCE.sub('', text), re.M):
        s = slug(m.group(1))
        n = seen.get(s, 0)
        seen[s] = n + 1
        out.add('%s-%d' % (s, n) if n else s)
    return out


def make_targets(root):
    text = read(root, 'Makefile')
    out = set()
    for m in re.finditer(r'^([a-z][\w -]*?) *:(?!=)', text, re.M):
        out.update(m.group(1).split())
    for m in re.finditer(r'^\.PHONY:((?:.*\\\n)*.*)', text, re.M):
        out.update(m.group(1).replace('\\\n', ' ').split())
    return out


def code_words(root):
    out = set()
    for d in CODE:
        for dp, _dn, fn in os.walk(os.path.join(root, d)):
            for f in fn:
                if f.endswith(('.c', '.h', '.s')):
                    out.update(re.findall(r'\w+', read(root, os.path.relpath(os.path.join(dp, f), root))))
    return out


def line(text, pos):
    return text.count('\n', 0, pos) + 1


def blank(m):
    return re.sub(r'[^\n]', ' ', m.group(0))


def check_links(root, rel, text, bad):
    for m in LINK.finditer(FENCE.sub(blank, text)):
        t = m.group(1)
        if re.match(r'[a-z]+:', t):
            continue
        path, _, frag = t.partition('#')
        target = os.path.normpath(os.path.join(os.path.dirname(rel), path)) if path else rel
        if not os.path.exists(os.path.join(root, target)):
            bad.append('DOC-LINK  %s:%d (%s): no such file' % (rel, line(text, m.start()), t))
        elif frag and target.endswith('.md') and frag not in anchors(read(root, target)):
            bad.append('DOC-LINK  %s:%d (%s): no such heading in %s' % (rel, line(text, m.start()), t, target))


def check_paths(root, rel, text, tops, bad):
    bases = ['', os.path.dirname(rel)] + (['spec'] if rel.startswith('spec/') else [])
    for m in PATH.finditer(text):
        p = m.group(1).rstrip('/')
        if p.split('/')[0] not in tops:
            continue
        stem, ext = os.path.splitext(p)
        names = [p + s for s in SUFFIXES] + ([stem + '.py'] if ext and ext not in SUFFIXES else [])
        if not any(os.path.exists(os.path.join(root, b, n)) for b in bases for n in names):
            bad.append('DOC-PATH  %s:%d `%s` is not in the tree' % (rel, line(text, m.start()), m.group(1)))


def check_make(rel, text, targets, bad):
    hits = [(m.start(), m.group(1)) for m in MAKE.finditer(text)]
    for f in FENCE.finditer(text):
        hits += [(f.start() + m.start(1), m.group(1)) for m in MAKE_FENCE.finditer(f.group(0))]
    for pos, t in sorted(hits):
        if t not in targets:
            bad.append('DOC-MAKE  %s:%d make %s: no such target' % (rel, line(text, pos), t))


def main():
    root = sys.argv[1]
    if not os.path.isfile(os.path.join(root, ARCH)):
        print('# gate_docs: %s is not in this tree: nothing to check' % ARCH)
        return 0
    tops = {d for d in os.listdir(root) if d != 'build' and not d.startswith('.') and os.path.isdir(os.path.join(root, d))}
    targets, words, bad, docs = make_targets(root), None, [], documents(root)
    for rel in docs:
        text = read(root, rel)
        if not rel.startswith(RECORDS):
            check_links(root, rel, text, bad)
            check_paths(root, rel, text, tops, bad)
            check_make(rel, text, targets, bad)
        if rel in GUIDES:
            words = code_words(root) if words is None else words
            for m in FUNC.finditer(text):
                if m.group(1) not in words:
                    bad.append('DOC-FUNC  %s:%d %s() is in no source file' % (rel, line(text, m.start()), m.group(1)))
    arch = read(root, ARCH)
    bad += ['DOC-DIR   %s does not name the top-level directory `%s/`' % (ARCH, d)
            for d in sorted(tops - set(NOT_CODE)) if '`%s/' % d not in arch]
    try:
        bad += ['DOC-BOOK  ' + b for b in gen_regbook.check(root)]
    except gen_regbook.BookError as e:
        bad.append('DOC-BOOK  %s' % e)
    for b in bad:
        print(b)
    print('# gate_docs: %d documents, %d findings' % (len(docs), len(bad)))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
