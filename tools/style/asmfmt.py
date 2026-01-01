#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""asmfmt.py [--check] [--width N] FILE...

Layout of the assembler sources (.s), the assembler side of the coding style (CONTRIBUTING.md):
  - labels in column 0, every instruction and directive indented by one tab, operands after one tab;
  - comment lines start in column 0 or after tabs (the continuation of a trailing comment stays aligned with it);
  - no trailing whitespace, no space in the indentation, a newline at the end of the file;
  - at most WIDTH columns (default 100, tabs at 8).
Without --check it rewraps over-long comments: a comment paragraph whose lines do not fit is reflowed (a paragraph
ends at an empty comment line, or before a line that starts with a capital letter after a line that ends with '.',
':' or ';'), and the part of a trailing comment that does not fit goes on comment lines below it, aligned with it.
It never changes the code part of a line, so the assembler sees the same lines. With --check it changes nothing and
exits 1 with one 'file:line: reason' per finding.
"""
import re
import sys

TAB = 8


def width(s):
    c = 0
    for ch in s:
        c = (c // TAB + 1) * TAB if ch == '\t' else c + 1
    return c


def split_comment(line):
    """(code, comment) where comment starts at ';' outside quotes, or None."""
    q = None
    i = 0
    while i < len(line):
        ch = line[i]
        if q:
            if ch == '\\':
                i += 2
                continue
            if ch == q:
                q = None
        elif ch == '"':
            q = '"'
        elif ch == "'":
            i += 2
            continue
        elif ch == ';':
            return line[:i], line[i:]
        i += 1
    return line, None


def wrap_words(words, first_prefix, prefix, limit):
    out, cur = [], first_prefix
    has = False
    for w in words:
        cand = cur + (' ' if has else '') + w
        if has and width(cand) > limit:
            out.append(cur)
            cur = prefix + w
        else:
            cur = cand
        has = True
    out.append(cur)
    return out


CPREF = re.compile(r'^(\t*;+ ?)(.*)$')


def para_start(prev_text, text):
    if not text or not prev_text:
        return True
    if text[0] in '-*':
        return True
    return prev_text.rstrip()[-1:] in '.:;' and text[0].isupper()


def fix_lines(lines, limit):
    out = []
    i = 0
    n = len(lines)
    while i < n:
        line = lines[i].rstrip()
        m = CPREF.match(line)
        if m:
            # a block of comment-only lines with the same prefix
            pre = m.group(1)
            block = []
            while i < n:
                l2 = lines[i].rstrip()
                m2 = CPREF.match(l2)
                if not m2 or m2.group(1).rstrip() != pre.rstrip():
                    break
                block.append(m2.group(2))
                i += 1
            paras, cur = [], []
            for k, t in enumerate(block):
                if cur and para_start(block[k - 1], t):
                    paras.append(cur)
                    cur = []
                cur.append(t)
            if cur:
                paras.append(cur)
            p = pre if pre.endswith(' ') else pre + ' '
            for para in paras:
                if all(width(p + t if t else pre) <= limit for t in para) or not any(para):
                    out.extend((p + t) if t else pre.rstrip() for t in para)
                else:
                    words = ' '.join(para).split()
                    out.extend(wrap_words(words, p, p, limit))
            continue
        code, com = split_comment(line)
        if com is not None and width(line) > limit and code.strip():
            ccol = width(code)
            words = com[1:].strip().split()
            lead = code + '; '
            first = wrap_words(words, lead, '', limit)
            out.append(first[0])
            rest = ' '.join(first[1:]).split()
            if rest:
                pad = '\t' * (ccol // TAB) + ' ' * (ccol % TAB)
                out.extend(wrap_words(rest, pad + '; ', pad + '; ', limit))
            i += 1
            continue
        out.append(line)
        i += 1
    return out


LABEL = re.compile(r'^[A-Za-z0-9_$.]+:')


def check_lines(path, text, limit):
    errs = []
    if text and not text.endswith('\n'):
        errs.append('%s: no newline at the end of the file' % path)
    for k, line in enumerate(text.split('\n')[:-1] if text.endswith('\n') else text.split('\n'), 1):
        where = '%s:%d: ' % (path, k)
        if line != line.rstrip():
            errs.append(where + 'trailing whitespace')
        if line.startswith(' '):
            errs.append(where + 'space in the indentation')
        if width(line) > limit:
            errs.append(where + 'longer than %d columns (%d)' % (limit, width(line)))
        if not line.strip() or CPREF.match(line):
            continue
        if LABEL.match(line):
            continue
        if not line.startswith('\t') or line.startswith('\t\t') or line[1:2] == ' ':
            errs.append(where + 'instruction or directive not indented by exactly one tab')
            continue
        code, _ = split_comment(line[1:])
        parts = code.rstrip().split(None, 1)
        if len(parts) == 2 and not code.startswith(parts[0] + '\t'):
            errs.append(where + 'operands not after one tab')
    return errs


def main(argv):
    check, limit, files = False, 100, []
    a = argv[1:]
    while a:
        if a[0] == '--check':
            check = True
            a = a[1:]
        elif a[0] == '--width':
            limit = int(a[1])
            a = a[2:]
        else:
            files.append(a[0])
            a = a[1:]
    rc = 0
    for f in files:
        text = open(f).read()
        if check:
            errs = check_lines(f, text, limit)
            for e in errs:
                print(e)
            rc |= bool(errs)
        else:
            lines = text.split('\n')
            if lines and lines[-1] == '':
                lines = lines[:-1]
            new = '\n'.join(fix_lines(lines, limit)) + '\n'
            if new != text:
                open(f, 'w').write(new)
                print('asmfmt: %s rewrapped' % f)
    return rc


if __name__ == '__main__':
    sys.exit(main(sys.argv))
