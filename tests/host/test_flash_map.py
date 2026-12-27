#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: the spec-driven flash layout (protected ranges = board facts, boot layout = chip facts).

  * tools/board_spec.py reads spec/chip/rl6492/boot.tsv and spec/board/pcb800869_flash.tsv of the real tree
    (0x5F000 hdcp_key refuse, 0xBB000 / 0xBC000 settings) and refuses broken copies: a lost tab, a range past the
    flash, no hdcp_key row, a JEDEC ID that differs from spec/board/pcb800869.md, an unknown reason
  * tools/pack.py --chip --board packs from the spec, writes the map into manifest.json, refuses a --marker or
    --code-limit that differs from boot.tsv, and refuses (nothing written) a sector list that touches a protected
    range of a changed flash map
  * tools/gates/gate_bootmark.py B10 passes the packed outputs and fails a sector list with a protected sector or
    a manifest whose flash map differs from the spec
"""
import json, os, shutil, subprocess, sys, tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import board_spec  # noqa: E402

PACK = os.path.join(ROOT, 'tools', 'pack.py')
GATE = os.path.join(ROOT, 'tools', 'gates', 'gate_bootmark.py')
FMAP = os.path.join('spec', 'board', 'pcb800869_flash.tsv')
BOARD_MD = os.path.join('spec', 'board', 'pcb800869.md')
BOOT = os.path.join('spec', 'chip', 'rl6492', 'boot.tsv')
TARGET = os.path.join('spec', 'flash', 'target.tsv')
fails = 0


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


def spec_copy(d, name):
    """A copy of the spec files board_spec reads, under d/name (a root for --spec-root)."""
    r = os.path.join(d, name)
    for rel in (FMAP, BOARD_MD, BOOT, TARGET, os.path.join('spec', 'image.md')):
        os.makedirs(os.path.dirname(os.path.join(r, rel)), exist_ok=True)
        shutil.copy(os.path.join(ROOT, rel), os.path.join(r, rel))
    return r


def replace(root, rel, old, new):
    p = os.path.join(root, rel)
    t = open(p).read()
    assert old in t, (rel, old)
    open(p, 'w').write(t.replace(old, new, 1))


def refused(root, call):
    try:
        call(root)
    except SystemExit as e:
        return str(e)
    return None


def ihx(path, chunks):
    """chunks: {addr: bytes} -> Intel HEX; type 04 records give the upper address (bank 1 = 0x1xxxx)"""
    def rec(fh, body):
        fh.write(':%s%02X\n' % (body.hex().upper(), (-sum(body)) & 0xFF))
    with open(path, 'w') as fh:
        for addr, data in sorted(chunks.items()):
            rec(fh, bytes([2, 0, 0, 4, addr >> 24, (addr >> 16) & 0xFF]))
            for k in range(0, len(data), 16):
                part = data[k:k + 16]
                a = addr + k
                rec(fh, bytes([len(part), (a >> 8) & 0xFF, a & 0xFF, 0]) + part)
        fh.write(':00000001FF\n')


CODE = {0x0000: bytes(range(256)) * 4}


def pack(d, name, extra=(), root=ROOT, chunks=None):
    src = os.path.join(d, name + '.ihx')
    ihx(src, chunks or CODE)
    noi = os.path.join(d, 'silma.noi')
    open(noi, 'w').write('DEF _silma_boot_marker 0x7000\n')
    out = os.path.join(d, name)
    cmd = [sys.executable, PACK, '--ihx', src, '--out', out, '--name', name, '--build-id', '0x1u', '--extra', noi,
           '--chip', 'rl6492', '--board', 'pcb800869', '--spec-root', root, '--common-end', '0x6FFF'] + list(extra)
    return subprocess.run(cmd, capture_output=True, text=True), out


def gate(out, name, root=ROOT, opts=('--marker', '0x7000=55AA', '--board', 'pcb800869', '--chip', 'rl6492')):
    return subprocess.run([sys.executable, GATE, out, name, '--spec-root', root, '--common-end', '0x6FFF'] + list(opts),
                          capture_output=True, text=True)


with tempfile.TemporaryDirectory() as d:
    # 1. the real tree
    m = board_spec.flash_map(ROOT, 'pcb800869')
    check(m['size'] == 0x100000 and m['jedec'] == '5E6014', 'flash part %r' % ((m['size'], m['jedec']),))
    check((0x5F000, 0x1000, 'hdcp_key', 'refuse') in m['protect'], 'HDCP key sector 0x5F000 refuse: %r' % m['protect'])
    check([x[0] for x in m['protect'] if x[2] == 'settings'] == [0xBB000, 0xBC000], 'settings sectors')
    check(board_spec.flash(ROOT, 'pcb800869') == (0x100000, '5E6014'), 'flash() = the map')
    # layout L1b (spec/update/layout.md, D16): the map after the key move; the same part, the keys at 0xBF000 only
    m1 = board_spec.flash_map(ROOT, 'pcb800869', 'l1b')
    check((m1['size'], m1['jedec']) == (m['size'], m['jedec'])
          and [x for x in m1['protect'] if x[2] == 'hdcp_key'] == [(0xBF000, 0x1000, 'hdcp_key', 'refuse')]
          and [x for x in m1['protect'] if x[2] != 'hdcp_key'] == [x for x in m['protect'] if x[2] != 'hdcp_key'],
          'l1b map: keys at 0xBF000, the rest as l0: %r' % m1['protect'])
    check(board_spec.bank_len(m1, 5, 0x10000) == 0x10000, 'l1b map: bank 5 whole')
    check(refused(None, lambda x: board_spec.flash_map(ROOT, 'pcb800869', 'l2')), 'unknown layout refused')
    b = board_spec.boot(ROOT, 'rl6492')
    check((b['marker_addr'], b['marker_bytes'], b['code_limit']) == (0x7000, b'\x55\xaa', 0xFE00), 'boot.tsv %r' % b)
    check(board_spec.xram_link(ROOT, 'rl6492') == (0xE800, 0xFCFF), 'linker XRAM window of the RL6492')
    check(board_spec.protected_hits(m, 0x5E000, 0x2000) == [(0x5F000, 0x1000, 'hdcp_key', 'refuse')]
          and board_spec.protected_hits(m, 0x5E000, 0x1000) == [], 'protected_hits edges')
    # bank_len (docs/banking.md "Bank 5"): a protected tail range shortens the bank, any other range leaves no room
    BK = 0x10000
    check(board_spec.bank_len(m, 5, BK) == 0xF000 and board_spec.bank_len(m, 4, BK) == BK and
          board_spec.bank_len(m, 6, BK) == BK and board_spec.bank_len(m, 11, BK) == 0,
          'bank_len real map: bank 5 = 0xF000, banks 4 / 6 whole, bank 11 (settings mid-bank) none')
    fake = lambda *rows: {'size': 0x100000, 'jedec': '-', 'protect': [(s, z, 'hdcp_key', 'refuse') for s, z in rows]}
    check(board_spec.bank_len(fake((0x10000, 0x1000)), 1, BK) == 0, 'bank_len: range at the bank start -> 0')
    check(board_spec.bank_len(fake((0x0F000, 0x2000)), 1, BK) == 0, 'bank_len: range from below the bank -> 0')
    check(board_spec.bank_len(fake((0x1E000, 0x2000)), 1, BK) == 0xE000, 'bank_len: two-sector tail -> 0xE000')
    check(board_spec.bank_len(fake((0x1A000, 0x1000), (0x1F000, 0x1000)), 1, BK) == 0,
          'bank_len: a middle range besides the tail -> 0')
    check(board_spec.bank_len(fake(), 1, BK) == BK, 'bank_len: no range -> whole bank')

    # 2. broken spec copies are refused
    muts = [
        ('lost tab', FMAP, 'protect\t0x5F000\t0x1000\t-\thdcp_key', 'protect\t0x5F000\t0x1000 -\thdcp_key', 'columns'),
        ('past flash', FMAP, 'protect\t0xBC000\t0x1000', 'protect\t0xFF000\t0x2000', 'outside'),
        ('no hdcp row', FMAP, 'hdcp_key\trefuse', 'factory_other\trefuse', 'hdcp_key'),
        ('jedec drift', BOARD_MD, 'JEDEC ID 5E 60 14', 'JEDEC ID EF 40 14', 'says'),
        ('bad reason', FMAP, '0xBC000\t0x1000\t-\tsettings\tallow', '0xBC000\t0x1000\t-\tconfig\tallow', 'reason'),
        ('hdcp allow', FMAP, 'hdcp_key\trefuse', 'hdcp_key\tallow', 'always'),
        ('overlap', FMAP, 'protect\t0xBC000\t0x1000', 'protect\t0x5F800\t0x1000', 'overlap'),
        ('column order', FMAP, 'reason\twriter', 'writer\treason', 'header'),
        ('flash row reason', FMAP, '5E6014\tpart\t-', '5E6014\tpart\trefuse', 'flash row'),
    ]
    for i, (what, rel, old, new, word) in enumerate(muts):
        r = spec_copy(d, 'mut%d' % i)
        replace(r, rel, old, new)
        e = refused(r, lambda x: board_spec.flash_map(x, 'pcb800869'))
        check(e is not None and word in e, 'mutation %s refused with %r: %s' % (what, word, e))
    bmuts = [('duplicate key', 'code_limit\t0xFE00', 'code_limit\t0xFE00\tx\ncode_limit\t0xF000', 'twice'),
             ('marker 3 bytes', 'marker_bytes\t55AA\t', 'marker_bytes\t55AA00\t', '2 bytes'),
             ('limit past bank', 'code_limit\t0xFE00', 'code_limit\t0x18000', 'code_limit')]
    for i, (what, old, new, word) in enumerate(bmuts):
        r = spec_copy(d, 'bmut%d' % i)
        replace(r, BOOT, old, new)
        e = refused(r, lambda x: board_spec.boot(x, 'rl6492'))
        check(e is not None and word in e, 'boot.tsv mutation %s refused with %r: %s' % (what, word, e))
    xmuts = [('window over the MCU registers', '\t0xFCFF\t', '\t0xFD00\t', 'MCU registers'),
             ('window off a page', 'first\t0xE800', 'first\t0xE810', 'page'),
             ('no last byte', 'xram_link_last', 'xram_end', 'xram_link_last')]
    for i, (what, old, new, word) in enumerate(xmuts):
        r = spec_copy(d, 'xmut%d' % i)
        replace(r, BOOT, old, new)
        e = refused(r, lambda x: board_spec.xram_link(x, 'rl6492'))
        check(e is not None and word in e, 'boot.tsv mutation %s refused with %r: %s' % (what, word, e))
    # the window of a chip whose table has no boot marker is still read
    r = spec_copy(d, 'nomark')
    replace(r, BOOT, 'marker_bytes\t', 'boot_marker\t')
    check(refused(r, lambda x: board_spec.boot(x, 'rl6492')) and board_spec.xram_link(r, 'rl6492') == (0xE800, 0xFCFF),
          'without a boot marker: boot() refuses, xram_link() reads')
    # a chip that says so has none: boot() gives no marker; the row beside a marker, or with another word, is refused
    r = spec_copy(d, 'saysnone')
    p = os.path.join(r, BOOT)
    with open(p) as fh:
        rows = fh.readlines()
    cols = next(ln for ln in rows if ln.startswith('key\t')).count('\t') + 1
    none = '\t'.join(['boot_marker', 'none'] + ['x'] * (cols - 2)) + '\n'
    with open(p, 'w') as fh:
        fh.writelines([ln for ln in rows if not ln.startswith('marker_')] + [none])
    b = board_spec.boot(r, 'rl6492')
    check(b['marker_addr'] is None and b['marker_bytes'] == b'' and b['bank_size'] == 0x10000, 'boot_marker none')
    with open(p, 'w') as fh:
        fh.writelines(rows + [none])
    e = refused(r, lambda x: board_spec.boot(x, 'rl6492'))
    check(e is not None and 'boot_marker' in e, 'boot_marker none beside a marker refused: %s' % e)
    check(board_spec.boot(ROOT, 'rl6432')['marker_addr'] is None, 'the RL6432 has no marker')
    r = spec_copy(d, 'nomap')
    os.remove(os.path.join(r, FMAP))
    e = refused(r, lambda x: board_spec.flash_map(x, 'pcb800869'))
    check(e is not None and 'no flash map' in e, 'board without a flash map refused: %s' % e)

    # a board that keeps no range for a key says so in a nokey row: needed without an hdcp_key range, refused beside one
    check(not m['nokey'] and board_spec.flash_map(ROOT, 'rtd2556t_97')['nokey'], 'nokey: only the board that says so')
    nokey = '\t'.join(['nokey', '-', '-', '-', 'hdcp_key', '-', 'x'][:len(board_spec.FLASH_COLS)]) + '\n'
    for i, (what, new, word) in enumerate((('nokey beside a key range', nokey, 'beside'),
                                           ('nokey with a range', nokey.replace('-', '0x1000', 1), 'nokey row'),
                                           ('two nokey rows', nokey + nokey, 'nokey row'))):
        r = spec_copy(d, 'nokey%d' % i)
        replace(r, FMAP, 'protect\t0xBC000', new + 'protect\t0xBC000')
        e = refused(r, lambda x: board_spec.flash_map(x, 'pcb800869'))
        check(e is not None and word in e, '%s refused with %r: %s' % (what, word, e))

    # 3. pack + gate on the real spec
    p, out = pack(d, 'ok')
    check(p.returncode == 0, 'pack --chip --board: ' + p.stderr)
    man = json.load(open(os.path.join(out, 'manifest.json'))) if p.returncode == 0 else {}
    fl = man.get('flash') or {}
    check(fl.get('jedec') == '5E6014' and {'start': '0x5F000', 'size': '0x1000', 'reason': 'hdcp_key',
                                           'writer': 'refuse'} in fl.get('protect', []), 'manifest flash map %r' % fl)
    check((man.get('boot_marker') or {}).get('bytes') == '55AA', 'marker from boot.tsv')
    g = gate(out, 'ok')
    check(g.returncode == 0, 'gate passes the packed outputs: ' + g.stdout[-300:])
    p2, _ = pack(d, 'badmark', ['--marker', '0x7000=AA55'])
    check(p2.returncode != 0 and 'differs' in p2.stderr, '--marker other than boot.tsv refused: ' + p2.stderr)
    p3, _ = pack(d, 'badlim', ['--code-limit', '0xF000'])
    check(p3.returncode != 0 and 'differs' in p3.stderr, '--code-limit other than boot.tsv refused: ' + p3.stderr)

    # 4. a flash map that protects a bank-0 sector: pack refuses before writing, the gate fails the old outputs
    r = spec_copy(d, 'prot0')
    replace(r, FMAP, 'protect\t0xBC000\t0x1000', 'protect\t0x03000\t0x1000')
    p4, out4 = pack(d, 'prot', root=r)
    check(p4.returncode != 0 and 'protected' in p4.stderr and not os.path.exists(out4),
          'pack refuses a sector list over a protected range, nothing written: ' + p4.stderr)
    g = gate(out, 'ok', root=r)
    check(g.returncode != 0 and 'B10 PROTECT' in g.stdout and '0x03000' in g.stdout,
          'gate B10 fails a sector list over a protected range: ' + g.stdout[-300:])

    # 5. a manifest whose flash map differs from the spec
    o5 = os.path.join(d, 'ok5')
    shutil.copytree(out, o5)
    mp = os.path.join(o5, 'manifest.json')
    mm = json.load(open(mp))
    mm['flash']['protect'] = [x for x in mm['flash']['protect'] if x['reason'] != 'hdcp_key']
    json.dump(mm, open(mp, 'w'))
    g = gate(o5, 'ok')
    check(g.returncode != 0 and 'manifest flash map' in g.stdout, 'gate B10 fails a manifest without the HDCP row')

    # 6. a sector list that names the HDCP sector, manifest map unchanged: the sector check alone fires
    o6 = os.path.join(d, 'ok6')
    shutil.copytree(out, o6)
    with open(os.path.join(o6, 'ok-sectors.tsv'), 'a') as fh:
        fh.write('0x5F000\t0x1000\t%s\n' % ('0' * 64))
    g = gate(o6, 'ok')
    check(g.returncode != 0 and '0x5F000 touches 0x5F000 hdcp_key' in g.stdout and 'manifest flash map' not in g.stdout,
          'gate B10 fails a sector list with the HDCP sector: ' + g.stdout[-300:])

    # 7. bank 1: a map that protects a bank-1 sector refuses a banked image (the bank-0 image still packs)
    banked = {0x0000: CODE[0x0000], 0x18000: b'\x22' * 64}
    p7, out7 = pack(d, 'b1', chunks=banked)
    check(p7.returncode == 0 and os.path.exists(os.path.join(out7, 'b1-bank1.bin')), 'banked image packs: ' + p7.stderr)
    r = spec_copy(d, 'prot1')
    replace(r, FMAP, 'protect\t0xBC000\t0x1000', 'protect\t0x1A000\t0x1000')
    p8, out8 = pack(d, 'b1p', root=r, chunks=banked)
    check(p8.returncode != 0 and '0x1A000' in p8.stderr and not os.path.exists(out8),
          'pack refuses a bank-1 sector over a protected range: ' + p8.stderr)
    p9, _ = pack(d, 'b0p', root=r)
    check(p9.returncode == 0, 'the same map packs a bank-0 image: ' + p9.stderr)

    # 8. gate arguments: a marker other than boot.tsv's, no --chip, a malformed marker
    for what, opts, word in [
            ('other marker', ('--marker', '0x7000=AA55', '--board', 'pcb800869', '--chip', 'rl6492'), 'differs'),
            ('no chip', ('--marker', '0x7000=55AA', '--board', 'pcb800869'), '--chip'),
            ('bad marker', ('--marker', '0x7000', '--board', 'pcb800869', '--chip', 'rl6492'), 'not ADDR=HEX')]:
        g = gate(out, 'ok', opts=opts)
        check(g.returncode != 0 and word in g.stdout + g.stderr, 'gate refuses %s: %s' % (what, (g.stdout + g.stderr)[-200:]))

    # 9. a manifest boot_layout that differs from boot.tsv
    o9 = os.path.join(d, 'ok9')
    shutil.copytree(out, o9)
    mp = os.path.join(o9, 'manifest.json')
    mm = json.load(open(mp))
    mm['boot_layout']['code_limit'] = '0xF000'
    json.dump(mm, open(mp, 'w'))
    g = gate(o9, 'ok')
    check(g.returncode != 0 and 'boot_layout' in g.stdout, 'gate B10 fails a manifest boot_layout off boot.tsv')

print('%s: test_flash_map (%d failures)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
