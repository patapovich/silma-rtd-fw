#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_stepref.py ROOT

Comments of the firmware are plain words; a reader needs no key to the sequence tables (docs/code_style_examples.md,
"Step shorthand in a comment"). A function or block that runs a sequence names its file once at its head;
the steps inside say what they do and why.
  STEPREF   a shorthand for a step: a short sequence key ('a' or 'b' and two digits, 'm1a_' and two
            digits), a bare '#12', a bare 'step 12'.
            Step numbers are allowed directly after the path of the file they belong to ('spec/chip/rl6492/seq/NAME.tsv
            steps 7-11') and as the line numbers of an evidence tag (''). In the hand-written.c and
            .s files also a comment that is or starts with a step number ('/* 22 */', '13-20: AUX on'), except
            the value of a variable at its declaration
  SPECPATH  a path under spec/ that does not exist
  DESIGNREF a citation of a design part a reader cannot open: a section number ('design 4.6b', 'DESIGN 3.4',
            a section sign and a number), a decision number ('design D20') or a plan part ('design P25'); cite the note
            'design:<slug>' of docs/design_notes.md instead
  DESIGNSLUG 'design:<slug>' without a heading '## <slug>:' in docs/design_notes.md
  SEQSTEP   a step id of the private receiver bring-up trace ('seq H11.56g', 'H13.22-H13.25b', 'HZ.21', 'seq H11');
            say the phase in words ('reference build M-domain set-up step') next to the spec row or evidence tag
  REVIEWID  an id of a private review or stage decision ('R-M1B-7', 'AUTO-GS3', 'check 3 r2', 'check 3:',
            'review round 3', 'review H2', 'seq E6'); say what was checked or decided, cite a receiver rule as
            'design:rx-rules <name>' (docs/milestones.md: M1a rounds and milestone names stay); also 'AUTO-44',
            'decisions E5'
  STAGEID   a stage label of the private work plan ('B.budget', 'C.space', 'D.hw', 'G.learn', 'B.code-ip'); say
            what the work did and its milestone phase ('the beta-1 size budget', 'M1b gamma code-form review')
Read: the C files, headers and assembler files, generated ones too (fix the generator or its spec table); for
DESIGNREF, DESIGNSLUG, SEQSTEP, REVIEWID and STAGEID also every text file under spec/.
Exit 1 on any finding.
"""
import glob
import os
import re
import sys

MSG = 'STEPREF   %s:%d "%s": say in words what the step does; the sequence file is named once, at the head of the ' \
      'function'
DIRS = ('board', 'chip', 'hal', 'ip', 'kernel', 'lib', 'panel', 'port', 'svc', 'ui')
COMMENT = {'.c': re.compile(r'/\*.*?\*/|//[^\n]*', re.S), '.h': re.compile(r'/\*.*?\*/|//[^\n]*', re.S),
           '.s': re.compile(r';[^\n]*')}
LEADER = re.compile(r'\n[ \t]*(?:\*(?!/)|;)')          # the start of a comment's continuation line
NUMS = r'\d+[a-z]?(?:\s*(?:-|\.\.|,|and)\s*\d+[a-z]?\b)*'
PATH = re.compile(r'(?<![\w/.])((?:spec|seq)/[\w/.-]*\w)(?:[,:]?\s*\(?(?:steps?|rows?)\s+' + NUMS + ')?')
SHORT = re.compile(r'(?<![\w.:/#-])(?:[ab]\d\db?(?![\w.])|m\d[ab]?_\d\d\w*|#\d+[a-z]?\b|[Ss]teps?\s+\d+[a-z]?\b)')
DESIGNREF = re.compile(r'\b(?:[Dd]esign|DESIGN) (?:[DP]?\d+(?:\.\d+)?[a-z]?\b)|§ ?\d')
DESIGNSLUG = re.compile(r'\bdesign:([a-z][a-z0-9-]*[a-z0-9])')
SEQSTEP = re.compile(r'(?<![\w.])H(?:\d{1,2}|Z|P)\.\d+[a-z]?\d*[a-z]?(?!\w)|\b[Ss]eq (?:m1b )?H(?:\d{1,2}|Z|P)\b')
REVIEWID = re.compile(r'R-M1B-\d|\bAUTO[- ](?:[A-Z]+-?\d|J\d+R\d)|\bAUTO-\d+\b|\bcheck \d+ r\d+\b|\bcheck \d+:|'
                      r'\b[Rr]eview round \d+\b(?!-)|\bround \d+ review\b|\b[Rr]eview H\d+\b|\bG\.judge\d|\bseq E\d+\b|'
                      r'\bdecisions? E\d+\b')
# the stage labels of the private work plan: a phase letter (A alpha, B beta-1, C beta-2, D debt session,
# G gamma), a dot and the stage word ('B.budget', 'C.space', 'D.hw', 'G.learn', 'B.code-ip')
STAGEID = re.compile(r'\b[A-G]\.(?:debt|hw|bench|budget|learn|code|space|split|shrink|bankbench|bank|layer|panel|'
                     r'sweep|edp|spec|read|close|seqgen|carry|judge|tree|svcnames|panelgen|access)(?:-[a-z]+)?\b')
NOTES = 'docs/design_notes.md'
PREFIX = re.compile(r'^(?![ \t]*(?:static|extern)\b)[^\n]*?(?:/\*|;)[ \t]*(?:\n[ \t]*\*[ \t]*)?'
                    r'(\d+[a-z]?(?:[-/,] ?\d+[a-z]?)*(?::(?= )|(?=[ \t]*\*/)))', re.M)


def blank(m):
    return re.sub(r'[^\n]', ' ', m.group(0))


def design_refs(rel, text, slugs, line=1):
    """DESIGNREF, DESIGNSLUG, SEQSTEP, REVIEWID and STAGEID findings of text; line = the line number of its first
    character."""
    for m in DESIGNREF.finditer(text):
        yield 'DESIGNREF %s:%d "%s": cite design:<slug> of %s' % (
            rel, line + text.count('\n', 0, m.start()), m.group(0), NOTES)
    for m in SEQSTEP.finditer(text):
        yield 'SEQSTEP   %s:%d "%s": a step id of a private trace; say the phase in words' % (
            rel, line + text.count('\n', 0, m.start()), m.group(0))
    for m in REVIEWID.finditer(text):
        yield 'REVIEWID  %s:%d "%s": a private review or decision id; say what was checked or decided ' \
              '(rules: design:rx-rules <name>)' % (rel, line + text.count('\n', 0, m.start()), m.group(0))
    for m in STAGEID.finditer(text):
        yield 'STAGEID   %s:%d "%s": a stage label of the private work plan; say what the work did and the ' \
              'milestone phase (docs/milestones.md)' % (rel, line + text.count('\n', 0, m.start()), m.group(0))
    for m in DESIGNSLUG.finditer(text):
        if m.group(1) not in slugs:
            yield 'DESIGNSLUG %s:%d design:%s has no heading "## %s:" in %s' % (
                rel, line + text.count('\n', 0, m.start()), m.group(1), m.group(1), NOTES)


def there(root, path):
    """seq/NAME.tsv is a sequence of a chip, spec/chip/<chip>/seq/: the code is not one chip's"""
    return bool(glob.glob(os.path.join(root, 'spec/chip/*' if path.startswith('seq/') else '', path)))


def findings(root):
    try:
        notes = open(os.path.join(root, NOTES), encoding='utf-8').read()
    except OSError:
        notes = ''
    slugs = set(re.findall(r'^## ([a-z][a-z0-9-]*[a-z0-9]):', notes, re.M))
    for dp, dn, fn in os.walk(os.path.join(root, 'spec')):
        dn.sort()
        for f in sorted(fn):
            path = os.path.join(dp, f)
            try:
                text = open(path, encoding='utf-8').read()
            except ValueError:                         # not UTF-8 text
                continue
            yield from design_refs(os.path.relpath(path, root), text, slugs)
    for d in DIRS:
        for dp, dn, fn in os.walk(os.path.join(root, d)):
            dn.sort()
            for f in sorted(fn):
                rx = COMMENT.get(os.path.splitext(f)[1])
                if not rx:
                    continue
                path = os.path.join(dp, f)
                rel = os.path.relpath(path, root)
                text = open(path, encoding='utf-8').read()
                for m in PREFIX.finditer(text) if not f.endswith('.h') and 'Generated by' not in text[:900] else ():
                    yield MSG % (rel, text.count('\n', 0, m.start(1)) + 1, m.group(1))
                if f.endswith('.s'):                   # each line is its own comment: join the runs
                    text = re.sub(r'^[^;\n]+', blank, text, flags=re.M)
                    parts = [(0, text)]
                else:
                    parts = [(m.start(), m.group(0)) for m in rx.finditer(text)]
                for start, c in parts:
                    c = LEADER.sub(lambda m: '\n' + ' ' * (len(m.group(0)) - 1), c)
                    line = text.count('\n', 0, start) + 1
                    yield from design_refs(rel, c, slugs, line)
                    for m in PATH.finditer(c):
                        if not there(root, m.group(1)):
                            yield 'SPECPATH  %s:%d no such file: %s' % (
                                rel, line + c.count('\n', 0, m.start()), m.group(1))
                    c = PATH.sub(blank, c)
                    for m in SHORT.finditer(c):
                        yield MSG % (rel, line + c.count('\n', 0, m.start()), ' '.join(m.group(0).split()))


def main():
    bad = list(findings(sys.argv[1]))
    for b in bad:
        print(b)
    print('# gate_stepref: comments without step shorthand, %d findings' % len(bad))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
