#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_flash_parts.py - the table of SPI flash parts, spec/flash/parts.tsv (spec/flash/README.md "Flash parts").

  gen_flash_parts.py --flashrom DIR   write the table: every SPI part of the pinned flashrom commit in the git checkout
                                      DIR, then the two hand-written tables spec/flash/parts_own.tsv (parts that flashrom
                                      lacks) and spec/flash/parts_status.tsv (second IDs, status bytes) merged in
  gen_flash_parts.py                  the same with the flashrom rows the committed table holds (no checkout needed):
                                      for a change of a hand-written table
  gen_flash_parts.py --check [--flashrom DIR]
                                      write nothing, fail when the committed table differs
  gen_flash_parts.py --find ID        print the parts with that ID (hex: 5E6014)

Nothing of the checkout is run or compiled. The C preprocessor resolves the names of the part IDs (flashrom's
include/flashchips.h), and the initialisers of the part list are read as text; the feature, erase and register names stay
names, so a new one stops the generator instead of becoming a wrong number. Another flashrom commit = another PIN here;
the diff of parts.tsv shows what changed.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import board_spec  # noqa: E402

PIN = '430e63871e330b4e1be9f381c15d9e8c1f50c1ca'
PIN_DATE = '2026-12-08'
PARTS, OWN, STATUS = ('spec/flash/parts.tsv', 'spec/flash/parts_own.tsv', 'spec/flash/parts_status.tsv')
LICENCE = 'GPL-2.0-or-later'
COLS = ['origin', 'vendor', 'name', 'id_op', 'id', 'id2', 'size_kb', 'page', 'erase', 'sr_we', 'sr_write', 'sr_bits', 'mv',
        'features', 'sr1_open', 'sr1_lock']
OWN_COLS = [c for c in COLS if c not in ('origin', 'id2', 'sr1_open', 'sr1_lock')]
STATUS_COLS = ['id_op', 'id', 'id2', 'erase_op', 'sr1_open', 'sr1_lock']
KIB = 1024

# how flashrom identifies the part -> the command that reads the ID: 9Fh (JEDEC), 90h, ABh, or the family whose own
# command it is
PROBES = {'': '-', 'PROBE_SPI_RDID': '9F', 'PROBE_SPI_RDID4': '9F', 'PROBE_SPI_BIG_SPANSION': '9F', 'PROBE_SPI_AT45DB': '9F',
          'PROBE_SPI_AT45DB_E': '9F', 'PROBE_SPI_REMS': '90', 'PROBE_SPI_RES1': 'AB', 'PROBE_SPI_RES2': 'AB',
          'PROBE_SPI_AT25F': 'AT25F', 'PROBE_SPI_ST95': 'ST95', 'PROBE_EDI_KB9012': '-', 'PROBE_EDI_KB9542GF': '-'}
SR_WE = {'FEATURE_WRSR_WREN': '06', 'FEATURE_WRSR_EWSR': '50', 'FEATURE_WRSR_EITHER': '06/50'}
SR_WRITE = {'FEATURE_WRSR_EXT2': '01x2', 'FEATURE_WRSR_EXT3': '01x3', 'FEATURE_WRSR2': '31', 'FEATURE_WRSR3': '11'}
FEATURES = ('OTP', 'QPI', '4BA', '4BA_WREN', '4BA_EAR7', '4BA_ENTER', '4BA_ENTER_WREN', '4BA_ENTER_EAR7', '4BA_EAR_C5C8',
            '4BA_EAR_1716', '4BA_NATIVE', '4BA_READ', '4BA_FAST_READ', '4BA_WRITE', 'ERASED_ZERO', 'NO_ERASE', 'SCUR', 'CFGR',
            'STATUS_PER_DIE', 'ADDR_2BYTE')
SR_REGS = {'STATUS1': '1', 'STATUS2': '2', 'STATUS3': '3', 'SECURITY': 'S', 'CONFIG': 'C'}
SR_NAMES = ('srp', 'srl', 'bp', 'tb', 'sec', 'cmp', 'wps')
CHIP_ERASE = ('60', '62', 'C7')
# Erase functions that are not named by their opcode; '' = no SPI opcode (written as FF, a controller's own command). The
# AT45DB opcodes stand only in files of flashrom that are GPL-2.0-only, so the table keeps the names of those commands.
ERASE_OPS = {'SPI_ERASE_AT45DB_PAGE': 'AT45_PAGE', 'SPI_ERASE_AT45DB_BLOCK': 'AT45_BLOCK',
             'SPI_ERASE_AT45DB_SECTOR': 'AT45_SECTOR', 'SPI_ERASE_AT45DB_CHIP': 'AT45_CHIP',
             'SPI_ERASE_AT45CS_SECTOR': 'AT45CS_SECTOR', 'S25FL_BLOCK_ERASE': 'DC', 'S25FS_BLOCK_ERASE_D8': 'D8',
             'SPI_BLOCK_ERASE_EMULATION': '', 'EDI_CHIP_BLOCK_ERASE': ''}


def die(msg):
    sys.exit('gen_flash_parts: ' + msg)


# --- the part list as text -----------------------------------------------------------------------------------------

TOKEN = re.compile(r'\s+|"(?:[^"\\]|\\.)*"|0[xX][0-9A-Fa-f]+|\d+|\w+|<<|[{}(),.=|*/+-]')


def tokens(text):
    out, at = [], 0
    while at < len(text):
        m = TOKEN.match(text, at)
        if not m:
            die('cannot read the part list at %r' % text[at:at + 40])
        if not m.group().isspace():
            out.append(m.group())
        at = m.end()
    return out


class Reader:
    """C initialisers -> Python: { .a = x, ... } a dict, { x, y } a list, anything else its tokens as one string"""

    def __init__(self, toks):
        self.t, self.i = toks, 0

    def peek(self):
        return self.t[self.i] if self.i < len(self.t) else ''

    def take(self, want=None):
        tok = self.peek()
        if not tok or (want and tok != want):
            die('part list: expected %r, found %r' % (want, tok))
        self.i += 1
        return tok

    def value(self):
        return self.braces() if self.peek() == '{' else self.expr()

    def expr(self):
        out, depth = [], 0
        while self.peek() and (depth or self.peek() not in (',', '}')):
            tok = self.take()
            depth += (tok == '(') - (tok == ')')
            if tok == '{':
                die('part list: a brace inside the expression %r' % ' '.join(out))
            out.append(tok)
        if not out:
            die('part list: an empty value')
        return ' '.join(out)

    def braces(self):
        self.take('{')
        named, plain = {}, []
        while self.peek() != '}':
            if self.peek() == '.':
                self.take()
                key = self.take()
                self.take('=')
                if key in named:
                    die('part list: field %s given twice' % key)
                named[key] = self.value()
            else:
                plain.append(self.value())
            if self.peek() == ',':
                self.take()
        self.take('}')
        if named and plain:
            die('part list: fields with and without a name in one initialiser')
        return named or plain


def number(expr):
    """value of a constant C expression of numbers, + - * / << | and brackets"""
    text = expr.replace(' ', '')
    if not re.fullmatch(r'(0[xX][0-9A-Fa-f]+|\d+|<<|[()|*/+-])+', text) or '**' in text or '//' in text:
        die('not a number: %r' % expr)
    return int(eval(text.replace('/', '//'), {'__builtins__': {}}))  # only digits and operators are left


def words(expr):
    """'A | B' -> ['A', 'B']"""
    return [w for w in expr.replace('(', ' ').replace(')', ' ').replace('|', ' ').split() if w != '0']


def git(tree, *args):
    r = subprocess.run(['git', '-C', tree] + list(args), capture_output=True, text=True)
    if r.returncode:
        die('git %s in %s: %s' % (args[0], tree, r.stderr.strip()))
    return r.stdout


def part_list(tree):
    """[(file, part initialiser)] of flashchips[] in the checkout; [copyright lines]"""
    if git(tree, 'rev-parse', 'HEAD').strip() != PIN:
        die('%s is not at the pinned flashrom commit %s' % (tree, PIN))
    top = open(os.path.join(tree, 'flashchips.c')).read()
    files = re.findall(r'^#include "(flashchips/\w+\.c)"$', top, re.M)
    used = ['include/flashchips.h', 'flashchips.c'] + files
    if git(tree, 'status', '--porcelain', '--', *used).strip():
        die('%s: the files of the part list differ from the commit' % tree)
    holders = set()
    for f in used:
        head = open(os.path.join(tree, f)).read().split('*/')[0]
        if 'SPDX-License-Identifier: %s\n' % LICENCE not in head:
            die('%s is not %s: its data can not go into the table' % (f, LICENCE))
        holders.update(re.sub(r'\s*<[^>]*>', '', x).strip() for x in re.findall(r'SPDX-FileCopyrightText: (.*)', head))
    with tempfile.TemporaryDirectory() as tmp:
        open(os.path.join(tmp, 'chipdrivers.h'), 'w').close()       # its types and functions are not needed
        cpp = subprocess.run(['cpp', '-nostdinc', '-undef', '-DKiB=1024', '-DMiB=(1024*1024)', '-I', tmp, '-I',
                              os.path.join(os.path.abspath(tree), 'include'), os.path.join(tree, 'flashchips.c')],
                             capture_output=True, text=True)
    if cpp.returncode:
        die('the preprocessor failed: ' + cpp.stderr.strip()[:400])
    out, name, body = [], None, {}
    for ln in cpp.stdout.splitlines():
        m = re.match(r'# \d+ "([^"]*)"', ln)
        if m:
            name = m.group(1)
            continue
        body.setdefault(name, []).append(ln)
    main = next(k for k in body if k.endswith('/flashchips.c'))
    for f in files + [None]:
        text = '\n'.join(body[main] if f is None else next(body[k] for k in body if k.endswith('/' + f)))
        if f is None:                       # what is left of flashchips.c itself: the generic entries and the end mark
            text = text[text.index('flashchips [ ]' if 'flashchips [ ]' in text else 'flashchips[]'):]
            text = text[text.index('{') + 1:text.rindex('} ;' if '} ;' in text else '};')]
        rd = Reader(tokens(text))
        while rd.peek():
            out.append(rd.value())
            if rd.peek() == ',':
                rd.take()
    return out, sorted(holders)


# --- one part -> one row -------------------------------------------------------------------------------------------

def size_text(n):
    return '%dM' % (n >> 20) if n % (1 << 20) == 0 else '%dK' % (n >> 10) if n % KIB == 0 else '%dB' % n


def erase_text(name, blocks, total):
    """'20:4K' = opcode 20h, 4 KB blocks over the whole part; 'C7:chip'; 'D8:2x8K+1x16K+...' = blocks of several sizes
    from address 0 up; '20:4K=128K' = the blocks cover only that much of the part"""
    out = []
    for b in blocks:
        fn = b['block_erase']
        op = ERASE_OPS[fn] if fn in ERASE_OPS else fn.replace('SPI_BLOCK_ERASE_', '')
        if fn not in ERASE_OPS and not re.fullmatch('[0-9A-F]{2}', op):
            die('%s: erase function %s' % (name, fn))
        if not op:
            continue
        regions = [(number(x[0]), number(x[1])) for x in b['eraseblocks']]
        covered = sum(s * n for s, n in regions)
        if len(regions) == 1 and regions[0][1] == 1 and covered == total and op in CHIP_ERASE + ('AT45_CHIP',):
            out.append(op + ':chip')
        elif len(regions) == 1:
            out.append('%s:%s%s' % (op, size_text(regions[0][0]), '' if covered == total else '=' + size_text(covered)))
        else:
            out.append(op + ':' + '+'.join('%dx%s' % (n, size_text(s)) for s, n in regions) +
                       ('' if covered == total else '=' + size_text(covered)))
    return ' '.join(out) or '-'


def bits_text(name, reg_bits):
    def one(v):
        reg, bit, access = v
        if reg not in SR_REGS or access not in ('RW', 'RO', 'OTP'):
            die('%s: status bit %s' % (name, v))
        return '%s.%s%s' % (SR_REGS[reg], bit, '' if access == 'RW' else access.lower())
    bad = set(reg_bits) - set(SR_NAMES)
    if bad:
        die('%s: status fields %s' % (name, sorted(bad)))
    out = []
    for k in SR_NAMES:
        if k in reg_bits:
            v = reg_bits[k]
            out.append('%s=%s' % (k, ','.join(one(x) for x in (v if isinstance(v[0], list) else [v]))))
    return ' '.join(out) or '-'


def id_text(name, op, maker, model):
    """the bytes in the order the part answers them"""
    if op == '-':
        return '-'
    h = '%X' % maker
    h = '0' * (len(h) % 2) + h
    if op == '9F' and model > 0xFFFF:       # 6-byte answer: flashrom skips the byte after the first three
        m = '%08X' % model
        return h + m[:4] + '..' + m[4:]
    if op == '9F':
        two = len(h) == 2 or model > 0xFF
        return h + ('%04X' if two else '%02X') % model
    if op == 'AB' and maker == 0:
        return '%02X' % model               # one-byte answer: no maker byte
    if model > 0xFF:
        die('%s: ID %s %X on command %s' % (name, h, model, op))
    return h + '%02X' % model


def row(c):
    """the table row of one flashrom part, None for an entry that is no SPI part (a generic entry, another bus)"""
    if c == ['0'] or 'BUS_SPI' not in words(c.get('bustype', '0')):    # { 0 } ends the list
        return None
    name = c['name'].strip('"')
    total = number(c.get('total_size', '0')) * KIB
    if total == 0:
        return None
    probe = c.get('probe', '')              # none: a part without an ID command (an EEPROM)
    if probe not in PROBES:
        die('%s: probe %s' % (name, probe))
    op, feat = PROBES[probe], words(c.get('feature_bits', '0'))
    we = '/'.join(sorted({op for f in feat if f in SR_WE for op in SR_WE[f].split('/')}))
    write = [SR_WRITE[f] for f in feat if f in SR_WRITE]
    rest = [f.replace('FEATURE_', '', 1) for f in feat if f not in SR_WE and f not in SR_WRITE]
    if [f for f in rest if f not in FEATURES]:
        die('%s: features %s' % (name, feat))
    volt = [number(x) for x in c['voltage']] if 'voltage' in c else None
    ident = ('-' if op == '-' else id_text(name, op, number(c['manufacture_id']), number(c['model_id'])))
    return {
        'origin': 'flashrom', 'vendor': c['vendor'].strip('"'), 'name': name, 'id_op': op, 'id': ident,
        'size_kb': str(total // KIB), 'page': c['page_size'], 'erase': erase_text(name, c.get('block_erasers', []), total),
        'sr_we': we or '-', 'sr_write': ' '.join(['01'] + write) if we else '-',
        'sr_bits': bits_text(name, c.get('reg_bits', {})), 'mv': '%d-%d' % tuple(volt) if volt else '-',
        'features': ' '.join(rest) or '-'}


# --- the hand-written tables and the merge -------------------------------------------------------------------------

def table(root, rel, cols):
    head, rows = board_spec._rows(os.path.join(root, rel), 'flash parts')
    if head[:len(cols)] != cols or len(head) > len(cols) + 1:            # the last column says where the row comes from
        die('%s: columns %s, expected %s' % (rel, head, cols))
    return rows


def merge(parts, own, status):
    """flashrom rows + own parts, then the second ID and the status bytes by ID; an ID that no part has gets a row"""
    rows = [dict(r) for r in parts]
    for r in own:
        if any(x['id_op'] == r['id_op'] and x['id'] == r['id'] for x in parts):
            die('%s: %s is in flashrom too: take the row out or correct flashrom\'s' % (OWN, r['id']))
        rows.append(dict(r, origin='silma'))
    for s in status:
        if not re.fullmatch('[0-9A-F]{2}', s['sr1_open']) or not re.fullmatch('[0-9A-F]{2}', s['sr1_lock']):
            die('%s: %s: status bytes %s %s' % (STATUS, s['id'], s['sr1_open'], s['sr1_lock']))
        hit = [r for r in rows if (r['id_op'], r['id']) == (s['id_op'], s['id'])]
        if not hit:
            hit = [dict.fromkeys(COLS, '-')]
            hit[0].update(origin='silma', id_op=s['id_op'], id=s['id'])
            rows += hit
        for r in hit:
            for k in ('id2', 'sr1_open', 'sr1_lock'):
                r[k] = r[k] + '|' + s[k] if r.get(k, '-') != '-' else s[k]
    for r in rows:
        for k in ('id2', 'sr1_open', 'sr1_lock'):
            r.setdefault(k, '-')
    return sorted(rows, key=lambda r: (r['origin'], r['vendor'].lower(), r['id_op'], r['id'], r['name']))


def render(rows, holders):
    for r in rows:
        if not all(r[c] and '\t' not in r[c] for c in COLS):
            die('%s %s: an empty cell or a tab' % (r['vendor'], r['name']))
    out = ['# SPDX-License-Identifier: ' + LICENCE]
    out += ['# SPDX-FileCopyrightText: ' + h for h in holders]
    out += ['# SPDX-FileCopyrightText: 2026 The Silma authors',
            '# SPI flash parts. Generated by tools/gen_flash_parts.py: do not edit (spec/flash/README.md "Flash parts" has the columns).',
            '# Rows of origin flashrom: data of flashrom (https://www.flashrom.org), commit %s' % PIN,
            '# (%s), files flashchips.c, flashchips/*.c and include/flashchips.h; the lines above name their authors.' % PIN_DATE,
            '# Rows of origin silma: spec/flash/parts_own.tsv. The columns id2, sr1_open and sr1_lock: spec/flash/parts_status.tsv.',
            '\t'.join(COLS)]
    out.extend('\t'.join(r[c] for c in COLS) for r in rows)
    return '\n'.join(out) + '\n'


def committed(root):
    """(flashrom rows without the merged columns, copyright lines) of the committed table"""
    path = os.path.join(root, PARTS)
    if not os.path.exists(path):
        die('%s is missing: write it with --flashrom DIR' % PARTS)
    holders = re.findall(r'^# SPDX-FileCopyrightText: (.*)$', open(path).read(), re.M)
    rows = board_spec._rows(path, 'flash parts')[1]
    parts = []
    for r in rows:
        if r['origin'] == 'flashrom':
            parts.append({k: v for k, v in r.items() if k not in ('id2', 'sr1_open', 'sr1_lock')})
    return parts, [h for h in holders if h != '2026 The Silma authors']


def find(root, ident):
    """rows of the committed table with this ID (hex, blanks allowed), command 9Fh unless the ID says 'AB:12'"""
    op, _, hx = ident.upper().replace(' ', '').rpartition(':')
    return [r for r in board_spec._rows(os.path.join(root, PARTS), 'flash parts')[1]
            if r['id'] == hx and r['id_op'] == (op or '9F')]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--flashrom', metavar='DIR')
    ap.add_argument('--check', action='store_true')
    ap.add_argument('--find', metavar='ID')
    ap.add_argument('--root', default=ROOT, help=argparse.SUPPRESS)
    a = ap.parse_args()
    if a.find:
        hits = find(a.root, a.find)
        for r in hits:
            print('  '.join('%s=%s' % (k, v) for k, v in r.items() if v != '-'))
        sys.exit(0 if hits else 'no part with ID ' + a.find)
    if a.flashrom:
        raw, holders = part_list(a.flashrom)
        parts = [r for r in (row(x) for x in raw) if r]
    else:
        parts, holders = committed(a.root)
    text = render(merge(parts, table(a.root, OWN, OWN_COLS), table(a.root, STATUS, STATUS_COLS)), holders)
    path = os.path.join(a.root, PARTS)
    if a.check:
        if not os.path.exists(path) or open(path).read() != text:
            die('%s is stale: run tools/gen_flash_parts.py' % PARTS)
    else:
        with open(path, 'w') as f:
            f.write(text)
    print('gen_flash_parts: %d parts, %d of them from flashrom%s' % (
        text.count('\n') - text.count('\n#') - 2, len(parts), ', table unchanged' if a.check else ''))


if __name__ == '__main__':
    main()
