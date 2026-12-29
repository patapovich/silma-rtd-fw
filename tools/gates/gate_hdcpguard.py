#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_hdcpguard.py ROOT --board BOARD [--layout l0|l1b] [--ihx FILE] [--obj DIR] [--out DIR] [--report FILE]

No HDCP key material in the repository, the images or the build outputs (design:hdcp, spec/hdcp/README.md S3-S5).
The gate knows no device key and never reads one: it checks places and shapes, and the public facsimile values of
the HDCP 1.4 specification (Appendix A, Table A-1).
  K1 SECTOR    the linked image (--ihx) holds no byte in a hdcp_key range of the board's flash map
               (hw/boards/BOARD.conf, keys of the board); every packed .bin of --out holds only 0xFF there (pack.py blanks the
               range of a base image); --layout l1b reads the board's map after the key move
               (the row keys of spec/flash/places_1mb.tsv, spec/update/layout.md)
  K2 FACSIMILE no public facsimile KSV or key row (either byte order) in the linked image or a packed .bin, and no
               repository text file (git's list, or a walk outside git) names one, except this gate and its host test: Silma's own tests use synthetic
               blocks, the facsimile vectors live in the emulator's test data (emu2, tagged PUBLIC FACSIMILE)
  K3 TAG       a tracked test data file whose name says hdcp carries the words PUBLIC FACSIMILE or SYNTHETIC
  K4 STREAM    (--obj) in the HDCP loader's object (ip/hdcp/*.asm) a byte read from the flash read port's data
               register (0xFF7B) is followed through A, R0-R7 and DPL/DPH: it may go only to the download port
               (0x02C1) or the HDCP data port (0x02C4); never to other XDATA or DATA, the stack, an address, a
               call argument or a return value (except the reviewed reducers, REDUCERS: a bit count)
  K5 READERS   (--obj) only the HDCP loader reads 0xFF7B; another reader must have a row in
               tools/gates/hdcpguard.allow (object name, reason) and its own refusal of the key range
Exit 1 on any failure.
"""
import argparse, glob, os, pathlib, re, subprocess, sys

TOOLS = pathlib.Path(__file__).resolve().parents[1]     # tools/: board_spec
sys.path[:0] = [str(TOOLS)]
import board_spec  # noqa: E402

# PUBLIC FACSIMILE (Table A-1, published test values, no device key): the KSVs of transmitters A1, A2
# and receivers B1, B2, and their key 0 rows (56 bits each)
FACSIMILE = ('b70361f714', '43f72d5066', '511ef21acd', 'e72697f401',
             '4da4588f131e69', '9aaba1f9ef907c', 'bc13e0c75bf0fd', '93afe1ff4ca0ed')
SELF = ('tools/gates/gate_hdcpguard.py', 'tests/host/test_gate_hdcpguard.py')
TEXT_EXT = ('.c', '.h', '.s', '.py', '.sh', '.md', '.tsv', '.json', '.txt', '.toml', '.allow', '.lk', '')
PORT_DATA = 0xFF7B
SINKS = (0x02C1, 0x02C4)
# K4: functions whose return value (dpl) is a reduction of read port bytes, reviewed: a bit count (0-8), no byte
REDUCERS = ('_hdcp_next_ones',)
REG = re.compile(r'^a?r([0-7])$')
NEUTRAL = re.compile(r'^(clr\s+c|setb\s+c|cpl\s+c|nop|cjne|djnz|jc|jnc|sjmp|\d+\$:)')


def read_ihx(path):
    mem, ext = {}, 0
    for ln in open(path):
        ln = ln.strip()
        if not ln.startswith(':'):
            continue
        b = bytes.fromhex(ln[1:])
        n, addr, kind = b[0], (b[1] << 8) | b[2], b[3]
        if kind == 0:
            for i in range(n):
                mem[ext + addr + i] = b[4 + i]
        elif kind == 4:
            ext = ((b[4] << 8) | b[5]) << 16
    return mem


def patterns():
    out = []
    for h in FACSIMILE:
        b = bytes.fromhex(h)
        out += [(h, b), (h + ' reversed', b[::-1])]
    return out


def key_ranges(root, board, layout='l0'):
    return [(s, n) for s, n, reason, _w in board_spec.flash_map(root, board, layout)['protect'] if reason == 'hdcp_key']


def k1_k2_images(errs, ranges, ihx, out):
    pats = patterns()
    if ihx:
        mem = read_ihx(ihx)
        for s, n in ranges:
            hit = [a for a in mem if s <= a < s + n]
            if hit:
                errs.append('K1 SECTOR    %s: %d bytes linked in the key range 0x%05X+0x%X' % (ihx, len(hit), s, n))
        top = max(mem) + 1 if mem else 0
        flat = bytearray(b'\xff' * top)
        for a, v in mem.items():
            flat[a] = v
        for name, p in pats:
            if p in flat:
                errs.append('K2 FACSIMILE %s: facsimile value %s at 0x%05X' % (ihx, name, flat.index(p)))
    for binf in sorted(glob.glob(os.path.join(out, '*.bin'))) if out else []:
        data = open(binf, 'rb').read()
        if len(data) == 0x100000:
            for s, n in ranges:
                if data[s:s + n] != b'\xff' * n:
                    errs.append('K1 SECTOR    %s: the key range 0x%05X+0x%X is not all 0xFF' % (binf, s, n))
        for name, p in pats:
            if p in data:
                errs.append('K2 FACSIMILE %s: facsimile value %s at 0x%05X' % (binf, name, data.index(p)))


def tracked(root):
    """the repository's files: git's tracked and untracked-not-ignored list, or a walk where the tree has no .git of
    its own (the CI container's source copy, an export inside another repository, which would list nothing for a folder
    it ignores), build/ left out in both"""
    try:
        if not os.path.exists(os.path.join(root, '.git')):
            raise OSError('no work tree')
        r = subprocess.run(['git', '-C', root, 'ls-files', '-co', '--exclude-standard', '-z'], capture_output=True,
                           check=True)
        return sorted(f for f in r.stdout.decode().split('\0') if f and not f.startswith('build/'))
    except (OSError, subprocess.CalledProcessError):
        out = []
        for top, dirs, names in os.walk(root):
            dirs[:] = [d for d in dirs if d not in ('.git', 'build')]
            out += [os.path.relpath(os.path.join(top, n), root) for n in names]
        return sorted(out)


def k2_k3_repo(errs, root, files):
    if not files:
        errs.append('K2 NOFILES   %s: no repository file read' % root)
    hexes = [h.lower() for h in FACSIMILE]
    for f in files:
        if f in SELF or os.path.splitext(f)[1] not in TEXT_EXT:
            continue
        p = os.path.join(root, f)
        if not os.path.isfile(p):
            continue
        txt = open(p, errors='replace').read()
        low = re.sub(r'[\s,:_]|0x', '', txt.lower())
        for h in hexes:
            if h in low:
                errs.append('K2 FACSIMILE %s names facsimile value %s (keep facsimile vectors in emu2 test data)' % (f, h))
        if f.startswith('tests/') and 'hdcp' in os.path.basename(f).lower() and \
                os.path.splitext(f)[1] in ('.json', '.tsv', '.txt', '.bin', '.hex', ''):
            if 'PUBLIC FACSIMILE' not in txt and 'SYNTHETIC' not in txt:
                errs.append('K3 TAG       %s: HDCP test data without PUBLIC FACSIMILE / SYNTHETIC' % f)


def asm_funcs(path):
    """{function: [instruction text]} of an SDCC .asm, comments and blank lines dropped."""
    funcs, cur = {}, None
    for ln in open(path, errors='replace'):
        ln = ln.split(';', 1)[0].rstrip()
        if not ln.strip():
            continue
        m = re.match(r'^(_\w+):', ln)
        if m:
            cur = m.group(1)
            funcs[cur] = []
            continue
        if cur and ln.startswith((' ', '\t')):
            funcs[cur].append(ln.strip())
    return funcs


def dptr_const(ins):
    m = re.match(r'^mov\s+dptr,\s*#0x([0-9a-fA-F]+)$', ins)
    return int(m.group(1), 16) if m else None


def _loc(op):
    """'a', 'rN', 'dpl', 'dph', 'acc' or None (an immediate, a direct address, anything else)"""
    op = op.strip()
    if op in ('a', 'acc'):
        return 'a'
    m = REG.match(op)
    if m:
        return 'r' + m.group(1)
    return op if op in ('dpl', 'dph') else None


def _clobbers_a(ins):
    """True when a function's code writes A before it reads it (a tainted A passed to it dies there)"""
    for x in ins:
        if dptr_const(x) is not None:
            continue
        if re.match(r'^(mov\s+a,\s*(#|r[0-7]$)|clr\s+a$|movx\s+a,\s*@dptr$)', x):
            return True
        return False
    return False


def k4_func(errs, name, fn, ins, funcs):
    """Taint of read port bytes through A, R0-R7, DPL/DPH in one function, instruction by instruction (a loop
    body is scanned in its text order; a taint stays until its register is written with a clean value)."""
    t, dp, dptr_t = set(), None, False

    def bad(why, x):
        errs.append('K4 STREAM    %s %s: %s (%r)' % (name, fn, why, x))

    for x in ins:
        c = dptr_const(x)
        if c is not None:
            dp, dptr_t = c, False
            continue
        if re.match(r'^mov\s+dptr,', x):      # a symbol or another source: not a sink address
            dp, dptr_t = None, False
            continue
        if re.match(r'^inc\s+dptr$', x):
            dp = None
            continue
        if re.match(r'^movx\s+a,\s*@dptr$', x):
            if dp == PORT_DATA and not dptr_t:
                t.add('a')
            else:
                t.discard('a')
            continue
        if re.match(r'^movx\s+@dptr,\s*a$', x):
            if 'a' in t and (dptr_t or dp not in SINKS):
                bad('a read port byte written to %s' % ('a computed address' if dptr_t or dp is None else
                                                          '0x%04X' % dp), x)
            continue
        m = re.match(r'^mov\s+([^,]+),\s*(.+)$', x)
        if m:
            dst, src = _loc(m.group(1)), m.group(2).strip()
            if dst is None:
                if _loc(src) in t:
                    bad('a read port byte stored to memory', x)
                continue
            st = _loc(src) in t
            if dst in ('dpl', 'dph'):
                dp = None
                dptr_t = dptr_t or st
                (t.add if st else t.discard)(dst)
            else:
                (t.add if st else t.discard)(dst)
            continue
        m = re.match(r'^(anl|orl|xrl|add|addc|subb)\s+a,\s*(.+)$', x)
        if m:
            if _loc(m.group(2)) in t:
                t.add('a')
            continue
        if re.match(r'^(swap|rr|rl|rrc|rlc|cpl|inc|dec)\s+a$', x) or re.match(r'^(inc|dec)\s+r[0-7]$', x):
            continue
        if re.match(r'^clr\s+a$', x):
            t.discard('a')
            continue
        if re.match(r'^(jz|jnz)\b', x) or NEUTRAL.match(x):
            continue
        if x in ('ret', 'reti'):
            if 'dpl' in t and fn not in REDUCERS:
                bad('a read port byte returned', x)
            t, dp, dptr_t = set(), None, False
            continue
        m = re.match(r'^(lcall|acall|ljmp|ajmp)\s+(\w+)$', x)
        if m:
            target = m.group(2)
            live = t - {'a'} if target in funcs and _clobbers_a(funcs[target]) else set(t)
            if live:
                bad('a call or jump with a read port byte in %s' % ', '.join(sorted(live)), x)
            t, dptr_t = set(), False
            if target in REDUCERS:
                t.discard('dpl')
            continue
        if t:
            bad('an instruction the check does not follow with a read port byte held', x)
            t = set()


def k4_stream(errs, obj):
    for path in sorted(glob.glob(os.path.join(obj, 'ip_hdcp_*.asm'))):
        funcs = asm_funcs(path)
        for fn, ins in funcs.items():
            k4_func(errs, os.path.basename(path), fn, ins, funcs)


def k5_readers(errs, obj, allow):
    for path in sorted(glob.glob(os.path.join(obj, '*.asm'))):
        base = os.path.basename(path)
        if base.startswith('ip_hdcp_') or base[:-4] in allow:
            continue
        txt = open(path, errors='replace').read()
        if re.search(r'mov\s+dptr,\s*#0xff7b\b', txt, re.I):
            errs.append('K5 READERS   %s reads the flash read port data (0xFF7B) outside the HDCP loader' % base)


def load_allow(path):
    out = {}
    if os.path.isfile(path):
        for ln in open(path):
            ln = ln.rstrip('\n')
            if ln.strip() and not ln.startswith('#'):
                name, _sep, reason = ln.partition('\t')
                if not reason.strip():
                    raise SystemExit('gate_hdcpguard: %s: row %r has no reason' % (path, name))
                out[name] = reason
    return out


def main():
    cli = argparse.ArgumentParser(prog='gate_hdcpguard.py')
    cli.add_argument('root')
    cli.add_argument('--board', required=True)
    cli.add_argument('--ihx')
    cli.add_argument('--obj')
    cli.add_argument('--out')
    cli.add_argument('--report')
    cli.add_argument('--layout', default='l0', choices=('l0', 'l1b'),
                     help='flash layout of the build (spec/update/layout.md): l1b reads the key range '
                          'after the key move')
    a = cli.parse_args()
    errs = []
    ranges = key_ranges(a.root, a.board, a.layout)
    if not ranges and not board_spec.flash_map(a.root, a.board, a.layout)['nokey']:
        errs.append('K1 SECTOR    hw/boards/%s.conf names no place for the keys of the board' % a.board)
    k1_k2_images(errs, ranges, a.ihx, a.out)
    k2_k3_repo(errs, a.root, tracked(a.root))
    if a.obj:
        if not glob.glob(os.path.join(a.obj, 'ip_hdcp_*.asm')):
            errs.append('K4 STREAM    no ip/hdcp object in %s' % a.obj)
        k4_stream(errs, a.obj)
        k5_readers(errs, a.obj, load_allow(os.path.join(a.root, 'tools', 'gates', 'hdcpguard.allow')))
    text = '\n'.join(errs) + ('\n' if errs else '') + ('FAIL' if errs else 'PASS') + ': gate_hdcpguard (%d)\n' % len(errs)
    if a.report:
        open(a.report, 'w').write(text)
    sys.stdout.write(text)
    sys.exit(1 if errs else 0)


if __name__ == '__main__':
    main()
