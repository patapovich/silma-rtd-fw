#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gen_regs.py [--chip CHIP] [--spec REGS.tsv] [--json OUT.json] [--check] [--out DIR]

Without --chip, --check covers every chip of spec/chip/; the other forms take the chip of the board (tools/target.py).

Register model generator (spec/chip/README.md). Reads spec/chip/<chip>/regs.tsv (one row per field) and writes

  chip/<chip>/fields.h  XDATA registers (MCU FD00-FFFF and scaler pages): per register <R>_REG (or <R>_PORT_ADDR +
                        <R>_INDEX for an index-port entry), <R>_NOKEEP_MASK, <R>_NOWR_MASK, <R>_W1C_MASK,
                        <R>_FIXED; per field <F>_REG, <F>_MASK, <F>_SHIFT, <F>_WIDTH (contiguous fields), the access
                        tokens <F>_WR_OK (RW, WO, RW4) and <F>_W1C_OK (W1C), <F>_KEEP,
                        <F>_FIXED and the named values <F>_<NAME>. hal/reg.h pastes the tokens: a write of an RO
                        field or a W1C field through the generic write does not compile.
  chip/<chip>/sfr.h     the DW8051 core SFRs: __sfr / __sbit declarations of the rows with a 'sfr:' / 'sbit:'
                        name in the column decl, and the field macros of every SFR field

<R> is the functional name of the register (column name). A register without one keeps its address name (P38_D8); no
register has both. The address stands in the block's comment and in names.tsv, which has both names for the tools.
  OUT.json              (--json) every row with its parsed mask, for gates, the emulator and the register book

--check compares the committed headers with a fresh generation (gate 'gen' of tools/gates/run_gates.sh);
exit 1 on any difference. The output is clang-format clean (.clang-format: consecutive #define values aligned).
"""
import csv, glob, json, os, re, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
from style import cfmt  # noqa: E402
import target  # noqa: E402
ACCESS = ('RW', 'RO', 'WO', 'W1C', 'RW4', 'RSV', '-')
WRITABLE = ('RW', 'WO', 'RW4')
NOKEEP = ('RO', 'RSV', 'W1C', 'WO')   # bits a field write does not read back: they get their write_value
COL = 100


def die(msg):
    sys.exit('gen_regs: ' + msg)


def parse_bits(b, key):
    m = 0
    for part in b.split(','):
        mm = re.fullmatch(r'(\d+)(?::(\d+))?', part.strip())
        if not mm:
            die('%s: bits %r' % (key, b))
        hi = int(mm.group(1))
        lo = int(mm.group(2)) if mm.group(2) is not None else hi
        if not 0 <= lo <= hi <= 7:
            die('%s: bits %r outside one byte' % (key, b))
        for i in range(lo, hi + 1):
            m |= 1 << i
    return m


def contiguous(m):
    if not m:
        return None
    lo = (m & -m).bit_length() - 1
    w = (m >> lo).bit_length()
    return (lo, w) if (m >> lo) == (1 << w) - 1 else None


def cname(s):
    s = re.sub(r'\[([0-9A-Fa-fx]+)\]', lambda m: '_I' + m.group(1).upper().replace('0X', ''), s)
    s = re.sub(r'[^A-Za-z0-9]+', '_', s).strip('_').upper()
    if not re.fullmatch(r'[A-Z_][A-Z0-9_]*', s):
        die('no C name for %r' % s)
    return s


def reg_name(r):
    pg, a = r['page'], int(r['addr'], 16)
    if pg == 'SFR':
        return 'SFR_' + cname(r['key'].split('.')[1])
    n = ('%s_%04X' % (pg, a)) if pg in ('MCU', 'XDATA') else ('P%s_%02X' % (pg.upper(), a & 0xFF))
    if r['port']:
        n += '_I%02X' % int(r['port'], 16)
    return n


def addr_key(r):
    """address key of a row's register, as the keys and the logs spell it: P38.D5, P00.25[00], MCU.FFEA"""
    pg, a = r['page'], int(r['addr'], 16)
    if pg in ('SFR', 'MCU', 'XDATA'):
        return '%s.%s' % (pg, r['key'].split('.')[1] if pg == 'SFR' else '%04X' % a)
    return 'P%s.%02X' % (pg.upper(), a & 0xFF) + ('[%02X]' % int(r['port'], 16) if r['port'] else '')


def load(chip, p=None):
    p = p or os.path.join(ROOT, 'spec', 'chip', chip, 'regs.tsv')
    rows = list(csv.DictReader(open(p, newline=''), delimiter='\t'))
    if rows and 'chip_reg' in rows[0]:
        die('GEN-NAME column chip_reg: the table holds no register database names (spec/chip/README.md)')
    keys = set()
    for r in rows:
        if r['key'] in keys:
            die('duplicate key %s' % r['key'])
        keys.add(r['key'])
        if r['access'] not in ACCESS:
            die('%s: access %r (spec/chip/README.md, access table)' % (r['key'], r['access']))
        r['_field'] = bool(r['field']) and bool(r['bits']) and r['access'] != '-'
        r['_mask'] = parse_bits(r['bits'], r['key']) if r['bits'] else 0
        if r['access'] == 'RW4' and not r['apply']:
            die('%s: RW4 without an apply key (or "unknown")' % r['key'])
    check_names(rows)
    return rows


def prefixes():
    """the fixed prefix list of functional names: the table of spec/chip/README.md, section 'Functional names'"""
    t = open(os.path.join(ROOT, 'spec', 'chip', 'README.md')).read().split('## Functional names', 1)[-1]
    pre = tuple(re.findall(r'^\| `([A-Z]+_)` \|', t.split('\n## ', 1)[0], re.M))
    if not pre:
        die('no prefix list in spec/chip/README.md (section Functional names)')
    return pre


def private_reg_names():
    p = os.environ.get('SILMA_CHIP_REG_NAMES')
    if not p:
        return set()
    if not os.path.isfile(p):
        die('SILMA_CHIP_REG_NAMES=%s is not a file' % p)
    lines = open(p, newline='').read().splitlines()
    if lines and '\t' in lines[0]:
        return {cname(r['chip_reg']) for r in csv.DictReader(lines, delimiter='\t') if r.get('chip_reg')}
    return {cname(x) for x in lines if x.strip() and not x.startswith('#')}


# a page or address inside a name: P38, a hex byte with a digit and a letter (D5, 3A), a die or part number
ADDR_IN_NAME = re.compile(r'(^|_)(P(?=[0-9A-F]?[0-9])[0-9A-F]{2}|RL[0-9]+|RTD[0-9]+|'
                          r'(?=[0-9A-F]*[0-9])(?=[0-9A-F]*[A-F])[0-9A-F]{2,4})(_|$)')


def check_names(rows):
    """column name (functional register name, spec/chip/README.md): C form, a prefix of the fixed list, no page or
    address, one name per register and one register per name (gate gen runs it through load)"""
    pre, byreg, byname = prefixes(), {}, {}
    for r in rows:
        n = r['name'] = r.get('name') or ''
        if not n:
            continue
        if not r['addr']:
            die('GEN-NAME %s: name %s on a row without an address' % (r['key'], n))
        if not re.fullmatch(r'[A-Z][A-Z0-9]*(_[A-Z0-9]+)+', n):
            die('GEN-NAME %s: name %r is not an upper-case C name with a prefix' % (r['key'], n))
        if not n.startswith(pre) or n in pre:
            die('GEN-NAME %s: name %s does not start with a prefix of spec/chip/README.md' % (r['key'], n))
        if ADDR_IN_NAME.search(n):
            die('GEN-NAME %s: name %s holds a page, address or die (names are chip-neutral)' % (r['key'], n))
        reg = (r['page'], int(r['addr'], 16), r['port'])
        byreg.setdefault(reg, set()).add(n)
        byname.setdefault(n, set()).add(reg)
    # own words only: no functional name (register name or name_FIELD) equals a register database name: the private
    # list SILMA_CHIP_REG_NAMES (a file outside the repo: one name per line or a TSV with column chip_reg; the repo
    # holds no list, and the table has no such column)
    db = private_reg_names()
    for r in rows:
        for n in filter(None, (r['name'], r['name'] and r['field'] and r['name'] + '_' + cname(r['field']))):
            if n in db:
                die('GEN-NAME %s: functional name %s equals a register database name (own words only)' % (r['key'], n))
    for reg, s in byreg.items():
        if len(s) > 1:
            die('GEN-NAME register %s %s has more than one name: %s' % (reg[0], hex(reg[1]), sorted(s)))
    for n, s in byname.items():
        if len(s) > 1:
            die('GEN-NAME name %s is given to %d registers' % (n, len(s)))


def wv(r):
    """write value of a non-writable field (in register bit positions)"""
    v = r['write_value'].split()[0] if r['write_value'] else '0'
    v = int(v, 0)
    sh = (r['_mask'] & -r['_mask']).bit_length() - 1
    return (v << sh) & r['_mask']


def registers(rows):
    """(page, addr, port) -> dict(name, rows, per-bit access)"""
    regs = {}
    for r in rows:
        if not r['addr'] or not r['bits'] and r['field']:
            continue
        k = (r['page'], int(r['addr'], 16), r['port'])
        g = regs.setdefault(k, {'name': reg_name(r), 'rows': [], 'page': r['page'], 'addr': int(r['addr'], 16),
                                'port': r['port'], 'akey': addr_key(r), 'fname': ''})
        g['rows'].append(r)
        g['fname'] = g['fname'] or r['name']
    for g in regs.values():
        # per bit: the narrowest field row that covers it gives its access (a whole-byte row of the M0/M1a tables
        # and the field rows of the same register describe the same bits)
        acc, fixed = {}, 0
        for bit in range(8):
            cov = [r for r in g['rows'] if r['_field'] and r['_mask'] >> bit & 1]
            if not cov:
                continue
            w = min(bin(r['_mask']).count('1') for r in cov)
            narrow = {r['access'] for r in cov if bin(r['_mask']).count('1') == w}
            if len(narrow) > 1:
                die('%s bit %d: rows of the same width disagree on the access (%s)' % (g['name'], bit, sorted(narrow)))
            a = narrow.pop()
            acc[bit] = a
            if a in NOKEEP:
                rr = [r for r in cov if bin(r['_mask']).count('1') == w][0]
                fixed |= wv(rr) & (1 << bit)
        g['acc'] = acc
        g['fixed'] = fixed
        g['nokeep'] = sum(1 << b for b, a in acc.items() if a in NOKEEP)
        g['nowr'] = sum(1 << b for b, a in acc.items() if a in ('RO', 'RSV'))
        g['w1c'] = sum(1 << b for b, a in acc.items() if a == 'W1C')
    return regs


def wrap_comment(text):
    """a C comment, clang-format clean: one line if it fits, else a kernel block comment wrapped at COL"""
    text = re.sub(r'\s+', ' ', text.replace('*/', '* /')).strip()
    if len(text) + 6 <= COL:
        return ['/* %s */' % text]
    out, line = ['/*'], ' *'
    for w in text.split(' '):
        if len(line) + 1 + len(w) > COL and line != ' *':
            out.append(line)
            line = ' *'
        line += ' ' + w
    out.append(line)
    out.append(' */')
    return out


def block(defs):
    """consecutive #defines, values aligned (AlignConsecutiveMacros)"""
    if not defs:
        return []
    w = max(len(n) for n, _ in defs)
    return ['#define %-*s %s' % (w, n, v) for n, v in defs]


def hx(v):
    return '0x%02Xu' % v


def macro_name(g):
    """the one name of a register's macros: the functional name, or the address name (P38_D5) while it has none"""
    return g['fname'] or g['name']


def field_defs(r, g, defined):
    """field macros: <register>_<last part of the key> under the functional name (EDPTX_CMU_CTRL_CTL), the whole key
    under the address name (P38_D6_CTL)"""
    n = g['fname'] + '_' + cname(r['key'].split('.')[-1]) if g['fname'] else cname(r['key'])
    reg = macro_name(g)
    d = []
    def add(name, val):
        if name in defined:
            if defined[name] != val:
                die('macro %s defined twice with different values (%s, %s)' % (name, defined[name], val))
            return
        defined[name] = val
        d.append((name, val))
    if g['port']:
        add(n + '_PORT_ADDR', '%s_PORT_ADDR' % reg)
        add(n + '_INDEX', '%s_INDEX' % reg)
    elif g['page'] != 'SFR':
        add(n + '_REG', '%s_REG' % reg)
    add(n + '_MASK', hx(r['_mask']))
    c = contiguous(r['_mask'])
    if c:
        add(n + '_SHIFT', str(c[0]))
        add(n + '_WIDTH', str(c[1]))
    if r['access'] in WRITABLE:
        add(n + '_WR_OK', '1')
        add(n + '_KEEP', hx(0xFF & ~(r['_mask'] | g['nokeep'])))
        add(n + '_FIXED', hx(g['fixed'] & ~r['_mask']))
    if r['access'] == 'W1C':
        add(n + '_W1C_OK', '1')
        add(n + '_KEEP', hx(0xFF & ~(r['_mask'] | g['nokeep'])))
        add(n + '_FIXED', hx(g['fixed'] & ~r['_mask']))
        add(n + '_CLEAR', hx(r['_mask']))
    for nv in filter(None, (r['values'] or '').split(';')):
        nm, _, v = nv.partition('=')
        if not c:
            die('%s: named values need a contiguous field' % r['key'])
        if int(v, 0) >> c[1]:
            die('%s: value %s=%s does not fit %d bits' % (r['key'], nm, v, c[1]))
        add(n + '_' + cname(nm), hx(int(v, 0) << c[0]))
    return d


def comment_of(r):
    t = '%s (%s %s%s): %s' % (r['key'], r['access'], 'bit' if ':' not in r['bits'] and ',' not in r['bits'] else 'bits',
                               ' ' + r['bits'], r['meaning'] or r['field'])
    return wrap_comment(t)


HEAD = ['/* SPDX-License-Identifier: GPL-2.0-or-later */', '/* Copyright (C) 2026 The Silma authors */']


def gen_fields(chip, rows, regs):
    g_ = 'SILMA_CHIP_%s_FIELDS_H' % chip.upper()
    out = HEAD + wrap_comment(
        'Generated by tools/gen_regs.py from spec/chip/%s/regs.tsv: do not edit (make regs regenerates it, gate gen '
        'checks it). Register fields of the XDATA registers (MCU FD00-FFFF, scaler page << 8 | register). Write them '
        'with the helpers of hal/reg.h: an RO field or a W1C field written by the generic field write does not '
        'compile (no _WR_OK token), W1C fields are cleared only with reg_clear(). Schema: spec/chip/README.md.' % chip)
    out += ['#ifndef ' + g_, '#define ' + g_]
    defined = {}
    for k in sorted(regs, key=lambda k: (k[0] == 'SFR', k[1], k[2])):
        g = regs[k]
        if g['page'] == 'SFR' or not any(r['_field'] for r in g['rows']):
            continue
        out.append('')
        # the register database's name stays out of the generated files (tools/rules_check.md rule 6): address key only
        n = macro_name(g)
        title = '---- %s (%s): %s%s' % (n, g['akey'], 'MCU 0x%04X' % g['addr'] if g['page'] == 'MCU' else
                                        'page %s 0x%04X' % (g['page'], g['addr']),
                                        (' index 0x%02X' % int(g['port'], 16)) if g['port'] else '')
        out += wrap_comment(title)
        rd = []
        if g['port']:
            rd.append((n + '_PORT_ADDR', '0x%04Xu' % g['addr']))
            rd.append((n + '_INDEX', hx(int(g['port'], 16))))
        else:
            rd.append((n + '_REG', '0x%04Xu' % g['addr']))
        rd += [(n + '_NOKEEP_MASK', hx(g['nokeep'])), (n + '_NOWR_MASK', hx(g['nowr'])),
               (n + '_W1C_MASK', hx(g['w1c'])), (n + '_FIXED', hx(g['fixed']))]
        if g['w1c']:
            rd.append((n + '_ACKRB_OK', '1'))
        for m, v in rd:
            if m in defined:
                die('register macro %s twice' % m)
            defined[m] = v
        out += block(rd)
        for r in g['rows']:
            if not r['_field']:
                continue
            d = field_defs(r, g, defined)
            if d:
                out += comment_of(r)
                out += block(d)
    out += ['', '#endif /* %s */' % g_]
    return '\n'.join(out) + '\n'


def gen_names(chip, rows, regs):
    """chip/<chip>/names.tsv: the one name table of the tools (bench harness, emu2, trace decoders;
    tools/regnames.py reads it): per register and field row its address key, address, mask and the address and
    functional names.
    No register database name (tools/rules_check.md rule 6)."""
    out = ['# Generated by tools/gen_regs.py from spec/chip/%s/regs.tsv: do not edit (make regs; gate gen checks it).'
           % chip, '\t'.join(('akey', 'xaddr', 'port', 'key', 'mask', 'access', 'c_name', 'name'))]
    for k in sorted(regs, key=lambda k: (k[0] == 'SFR', k[1], k[2])):
        g = regs[k]
        if g['page'] == 'SFR':
            continue
        out.append('\t'.join((g['akey'], '0x%04X' % g['addr'], g['port'], '', '0xFF', '-', g['name'], g['fname'])))
        for r in g['rows']:
            if r['_field']:
                fn = g['fname'] + '.' + cname(r['key'].split('.')[-1]) if g['fname'] else ''
                out.append('\t'.join((g['akey'], '0x%04X' % g['addr'], g['port'], r['key'], '0x%02X' % r['_mask'],
                                      r['access'], cname(r['key']), fn)))
    return '\n'.join(out) + '\n'


def gen_sfr_core_test(rows, sfrs):
    """the part of sfr.h only the DEBUG core test (spec/core_test.md) sees: declarations of the SFR rows without a
    'decl', one name per direct address and the two dump routines of test 1 (generated C: no assembler idioms)"""
    declared = {a for a, _, _ in sfrs}
    names, extra = {}, []
    for r in rows:
        if r['page'] != 'SFR':
            continue
        a = int(r['addr'], 16)
        reg = r['key'].split('.')[1]
        names.setdefault(a, reg)
        if a not in declared and reg == r['key'][len('SFR.'):] and reg not in [n for _, n in extra]:
            extra.append((a, reg))
    out = ['', '#ifdef SILMA_SFR_CORE_TEST']
    out += wrap_comment('DEBUG core test only (spec/core_test.md, C5 41): the SFRs no other code may use (MPAGE: '
                        'coding rule 7) and the dump routines of test 1. A file defines SILMA_SFR_CORE_TEST before '
                        'it includes this header.')
    for a, n in sorted(extra):
        out.append('__sfr __at(0x%02X) %s;' % (a, n))
    out += ['']
    out += wrap_comment('one name per direct address 0x80-0xFF for the dump of test 1 (also the addresses no row '
                        'names; a row name may share the address)')
    for a in range(0x80, 0x100):
        out.append('__sfr __at(0x%02X) CT_SFR_%02X;' % (a, a))
    for half, base in (('lo', 0x80), ('hi', 0xC0)):
        out += ['']
        out += wrap_comment('sfr_dump_%s() - read the direct addresses 0x%02X-0x%02X, one direct read each, into '
                            'SFR_DUMP_DST[0..63] (an XDATA array the including file defines before it includes this '
                            'header). ACC, DPL and DPH show the store itself. Generated: every address.'
                            % (half, base, base + 0x3F))
        out += ['static void sfr_dump_%s(void)' % half, '{']
        for a in range(base, base + 0x40):
            out.append('\tSFR_DUMP_DST[0x%02X] = CT_SFR_%02X; /* %s */' % (a - base, a, names.get(a, 'no row')))
        out += ['}']
    out += ['', '#endif /* SILMA_SFR_CORE_TEST */']
    return out


def gen_sfr(chip, rows, regs):
    g_ = 'SILMA_CHIP_%s_SFR_H' % chip.upper()
    out = HEAD + wrap_comment(
        'Generated by tools/gen_regs.py from spec/chip/%s/regs.tsv (page SFR): do not edit. MCU core SFRs (8051 family '
        'with the DS80C320-style extensions). Only the SFRs with a name in the column decl are'
        'declared; MPAGE (0x92) is deliberately not declared outside the DEBUG core test: crt0 sets it to the PDATA '
        'page once and no C code writes it (coding rule 7).' % chip)
    out += ['#ifndef ' + g_, '#define ' + g_, '', '#ifdef __SDCC', '']
    sfrs, sbits = [], []
    for r in rows:
        if r['page'] != 'SFR':
            continue
        for item in filter(None, (r['decl'] or '').split(';')):
            kind, _, rest = item.partition(':')
            a = int(r['addr'], 16)
            if kind == 'sfr':
                sfrs.append((a, rest, r))
            elif kind == 'sbit':
                c = contiguous(r['_mask'])
                if not c or c[1] != 1 or a & 7:
                    die('%s: sbit %s needs a one-bit field of a bit-addressable SFR' % (r['key'], rest))
                sbits.append((a + c[0], rest, r))
            else:
                die('%s: decl item %r' % (r['key'], item))
    for a, n, r in sorted(sfrs, key=lambda x: x[0]):
        out.append('__sfr __at(0x%02X) %s;' % (a, n))
    out.append('')
    for a, n, r in sorted(sbits, key=lambda x: (x[0] & 0xF8, -x[0])):
        out += wrap_comment('%s: %s' % (r['key'], r['meaning']))
        out.append('__sbit __at(0x%02X) %s;' % (a, n))
    out += gen_sfr_core_test(rows, sfrs)
    out += ['', '#endif /* __SDCC */']
    defined = {}
    for k in sorted(regs, key=lambda k: k[1]):
        g = regs[k]
        if g['page'] != 'SFR' or not any(r['_field'] for r in g['rows']):
            continue
        out.append('')
        out += wrap_comment('---- %s: SFR 0x%02X' % (g['name'], g['addr']))
        rd = [(g['name'] + '_ADDR', hx(g['addr']))]
        for n, v in rd:
            defined[n] = v
        out += block(rd)
        for r in g['rows']:
            if r['_field']:
                d = field_defs(r, g, defined)
                if d:
                    out += comment_of(r)
                    out += block(d)
    out += ['', '#endif /* %s */' % g_]
    return '\n'.join(out) + '\n'


def main():
    a = sys.argv[1:]
    if '--check' in a and '--chip' not in a and '--spec' not in a:
        chips = sorted(os.path.basename(os.path.dirname(p)) for p in
                       glob.glob(os.path.join(ROOT, 'spec', 'chip', '*', 'regs.tsv')))
        sys.exit(max([subprocess.call([sys.executable, os.path.abspath(__file__), "--chip", c] + a) for c in chips],
                     default=1))
    opt = lambda k, d=None: a[a.index(k) + 1] if k in a else d
    chip = opt('--chip') or target.load(ROOT).chip
    outdir = opt('--out', os.path.join(ROOT, 'chip', chip))
    rows = load(chip, opt('--spec'))
    regs = registers(rows)
    files = {'fields.h': gen_fields(chip, rows, regs), 'sfr.h': gen_sfr(chip, rows, regs),
             'names.tsv': gen_names(chip, rows, regs)}
    # generated C goes through the pinned formatter (tools/style/cfmt.py): in the layout by construction
    files = cfmt.format_generated(files, 'gen_regs')
    if '--check' in a:
        bad = []
        for fn, txt in files.items():
            p = os.path.join(ROOT, 'chip', chip, fn)
            if not os.path.exists(p) or not cfmt.fresh(open(p).read(), txt):
                bad.append(fn)
                print('GEN-STALE chip/%s/%s differs from a fresh generation from spec/chip/%s/regs.tsv '
                      '(run: make regs)' % (chip, fn, chip))
        nf = sum(1 for r in rows if r['_field'])
        print('# gate_gen: %s: %d rows, %d fields, %d registers; %d stale generated file(s)' % (
            chip, len(rows), nf, len(regs), len(bad)))
        sys.exit(1 if bad else 0)
    os.makedirs(outdir, exist_ok=True)
    for fn, txt in files.items():
        open(os.path.join(outdir, fn), 'w').write(txt)
    j = opt('--json')
    if j:
        recs = []
        for k, g in sorted(regs.items(), key=lambda x: (x[0][0], x[0][1], x[0][2])):
            for r in g['rows']:
                recs.append({c: r[c] for c in r if not c.startswith('_')} | {
                    'mask': r['_mask'], 'is_field': r['_field'], 'reg_name': g['name'],
                    'c_name': cname(r['key']), 'xaddr': g['addr']})
        regsj = [{'name': g['name'], 'page': g['page'], 'addr': g['addr'], 'port': g['port'], 'nokeep': g['nokeep'],
                  'nowr': g['nowr'], 'w1c': g['w1c'], 'fixed': g['fixed'],
                  'acc': {str(b): v for b, v in sorted(g['acc'].items())}}
                 for k, g in sorted(regs.items(), key=lambda x: (x[0][0], x[0][1], x[0][2]))]
        os.makedirs(os.path.dirname(os.path.abspath(j)), exist_ok=True)
        json.dump({'chip': chip, 'rows': recs, 'registers': regsj}, open(j, 'w'), indent=0, sort_keys=True)


if __name__ == '__main__':
    main()
