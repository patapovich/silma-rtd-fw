#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: the boot marker (spec/image.md, rules BM2, BM3, BM5) in tools/pack.py, tools/gates/gate_bootmark.py and
tools/flash/bm5_stages.py, on made-up images:
  * the packer writes 55 AA where the linked image leaves 0x7000-0x7001 free, keeps a linked marker, and refuses
    (nothing written) any other linked byte there, 0xFF 0xFF included
  * the post-pack gate passes the packer's outputs and fails each injected fault (marker bytes, unmarked stage,
    1 MB image, sector list row and hash, manifest hash, write plan, reserve symbol)
  * B1: the marker sector holds only the marker (packer, post-pack gate, bm5_stages)
  * the three write sets: applied in order to a simulated flash they give the built bank 0; set 1 and set 3 touch
    only the marker sector; no state between the first erase and the last write holds the marker
"""
import hashlib, json, os, shutil, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PACK = os.path.join(ROOT, 'tools', 'pack.py')
GATE = os.path.join(ROOT, 'tools', 'gates', 'gate_bootmark.py')
STAGES = os.path.join(ROOT, 'tools', 'flash', 'bm5_stages.py')
MARK = '0x7000=55AA'
BANK, SECTOR = 0x10000, 0x1000
fails = 0


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


def ihx(path, chunks):
    """chunks: {addr: bytes} -> Intel HEX"""
    with open(path, 'w') as fh:
        hi = 0
        for addr, data in sorted(chunks.items()):
            for k in range(0, len(data), 16):
                part = data[k:k + 16]
                a = addr + k
                if a >> 16 != hi:           # extended linear address record (type 04) for code banks 1 and 2
                    hi = a >> 16
                    ext = bytes([2, 0, 0, 4, hi >> 8, hi & 0xFF])
                    fh.write(':%s%02X\n' % (ext.hex().upper(), (-sum(ext)) & 0xFF))
                a &= 0xFFFF
                rec = bytes([len(part), a >> 8, a & 0xFF, 0]) + part
                fh.write(':%s%02X\n' % (rec.hex().upper(), (-sum(rec)) & 0xFF))
        fh.write(':00000001FF\n')


def pack(d, name, chunks, marker=MARK, extra=()):
    src = os.path.join(d, name + '.ihx')
    ihx(src, chunks)
    noi = os.path.join(d, 'silma.noi')
    open(noi, 'w').write('DEF _silma_boot_marker 0x7000\nDEF _other 0x0100\n')
    out = os.path.join(d, name)
    cmd = [sys.executable, PACK, '--ihx', src, '--out', out, '--name', name, '--build-id', '0x12345678u',
           '--code-limit', '0xFE00', '--extra', noi, '--board', 'pcb800869', '--chip', 'rl6492'] + (
               ['--marker', marker] if marker else []) + list(extra)
    r = subprocess.run(cmd, capture_output=True, text=True)
    return r, out


def gate(out, name, board='pcb800869'):
    return subprocess.run([sys.executable, GATE, out, name, '--marker', MARK, '--board', board, '--chip', 'rl6492'],
                          capture_output=True, text=True)


code = bytes((i * 7 + 3) & 0xFF for i in range(0x300))
with tempfile.TemporaryDirectory() as d:
    # 1. free bytes: the packer writes the marker
    r, out = pack(d, 'free', {0x0000: code})
    check(r.returncode == 0, 'pack of an image with 0x7000 free: ' + r.stderr)
    b0 = open(os.path.join(out, 'free-bank0.bin'), 'rb').read()
    check(b0[0x7000:0x7002] == b'\x55\xaa', 'packer wrote 55 AA at 0x7000')
    check(b0[:0x300] == code and b0[0x300:0x7000] == b'\xff' * (0x7000 - 0x300), 'code kept, the rest 0xFF')
    man = json.load(open(os.path.join(out, 'manifest.json')))
    check(man['boot_marker']['written_by'] == 'packer' and man['code_bytes'] == 0x300 and man['code_top'] == '0x02FF',
          'manifest: marker written by the packer, code size without the marker')
    # the argument limits of the debug commands: a DEBUG image names those of spec/debug_cmds.tsv, a release image none
    want = {c[0]: int(c[2], 0) for c in (ln.split('\t') for ln in open(os.path.join(ROOT, 'spec', 'debug_cmds.tsv')))
            if len(c) > 2 and c[1] == 'arg' and '_MAX' in c[0]}
    rd, outd = pack(d, 'dbg', {0x0000: code}, extra=['--variant', 'debug=1'])
    got = json.load(open(os.path.join(outd, 'manifest.json')))['dbg_args'] if rd.returncode == 0 else None
    check(man['dbg_args'] == {} and 'OSD_PAGE_MAX' in want and got == want, 'manifest dbg_args: %r' % got)
    unm = open(os.path.join(out, 'free-bank0-unmarked.bin'), 'rb').read()
    check(unm[0x7000:0x7002] == b'\xff\xff' and unm[:0x7000] == b0[:0x7000] and unm[0x7002:] == b0[0x7002:],
          'unmarked stage = bank 0 with FF FF at the marker')
    rows = [l.split('\t') for l in open(os.path.join(out, 'free-sectors.tsv')) if not l.startswith('#')]
    check(len(rows) == 16 and rows[7][0] == '0x07000' and
          rows[7][2].strip() == hashlib.sha256(b0[0x7000:0x8000]).hexdigest(), 'sector list holds 0x07000 with its hash')
    g = gate(out, 'free')
    check(g.returncode == 0 and 'bootmark     PASS' in g.stdout, 'gate passes the packed outputs: ' + g.stdout)
    g = gate(out, 'free', 'copiedboard')
    check(g.returncode != 0 and 'no image layout of its own' in g.stderr,
          'gate refuses a board without its own layout (point 19)')

    # 2. a marker linked by the linker is kept
    r, out2 = pack(d, 'linked', {0x0000: code, 0x7000: b'\x55\xaa'})
    check(r.returncode == 0, 'pack of an image with a linked marker: ' + r.stderr)
    m2 = json.load(open(os.path.join(out2, 'manifest.json')))
    check(m2['boot_marker']['written_by'] == 'linker' and m2['code_top'] == '0x02FF', 'linked marker kept, not code')
    check(gate(out2, 'linked').returncode == 0, 'gate passes a linked marker')

    # 3. anything else linked at 0x7000-0x7001 is a build error and nothing is written
    for nm, chunk in (('code', b'\x12\x34'), ('ffff', b'\xff\xff'), ('half', b'\x55'), ('swap', b'\xaa\x55')):
        r, o = pack(d, 'bad' + nm, {0x0000: code, 0x7000: chunk})
        check(r.returncode != 0 and not os.path.exists(os.path.join(o, 'bad%s-bank0.bin' % nm)),
              'linked bytes %s at 0x7000 refused, nothing written' % chunk.hex())
    r, o = pack(d, 'bad7001', {0x0000: code, 0x7001: b'\x00'})
    check(r.returncode != 0, 'a linked byte at 0x7001 alone refused')

    # 4. each injected fault fails the gate
    def faulted(tag, fn):
        o = os.path.join(d, 'f_' + tag)
        shutil.copytree(out, o)
        fn(o)
        g = gate(o, 'free')
        check(g.returncode != 0 and 'bootmark     FAIL' in g.stdout, 'gate fails: %s' % tag)

    def patch(path, off, data):
        b = bytearray(open(path, 'rb').read())
        b[off:off + len(data)] = data
        open(path, 'wb').write(b)

    faulted('no marker in bank 0', lambda o: patch(os.path.join(o, 'free-bank0.bin'), 0x7000, b'\xff\xff'))
    faulted('unmarked stage with the marker', lambda o: patch(os.path.join(o, 'free-bank0-unmarked.bin'), 0x7000, b'\x55\xaa'))
    faulted('unmarked stage differs elsewhere', lambda o: patch(os.path.join(o, 'free-bank0-unmarked.bin'), 0x10, b'\x00'))
    faulted('1 MB image without the marker', lambda o: patch(os.path.join(o, 'free-1mb.bin'), 0x7000, b'\xff\xff'))

    def drop_row(o):
        p = os.path.join(o, 'free-sectors.tsv')
        open(p, 'w').write(''.join(l for l in open(p) if not l.startswith('0x07000')))
    faulted('sector list without 0x07000', drop_row)

    def bad_hash(o):
        p = os.path.join(o, 'free-sectors.tsv')
        s = open(p).read()
        h = hashlib.sha256(b0[0x7000:0x8000]).hexdigest()
        open(p, 'w').write(s.replace(h, hashlib.sha256(unm[0x7000:0x8000]).hexdigest()))
    faulted('sector list with the unmarked hash', bad_hash)

    def bad_manifest(o):
        p = os.path.join(o, 'manifest.json')
        m = json.load(open(p))
        m['bank0']['sha256'] = '0' * 64
        json.dump(m, open(p, 'w'))
    faulted('manifest hash', bad_manifest)

    def no_marker_manifest(o):
        p = os.path.join(o, 'manifest.json')
        m = json.load(open(p))
        m['boot_marker'] = None
        json.dump(m, open(p, 'w'))
    faulted('manifest without the marker', no_marker_manifest)

    def bad_plan(o):
        p = os.path.join(o, 'free-writeplan.txt')
        open(p, 'w').write(''.join(l for l in open(p) if not l.startswith('stage\t3')))
    faulted('write plan without stage 3', bad_plan)
    faulted('reserve symbol missing', lambda o: open(os.path.join(o, 'silma.noi'), 'w').write('DEF _other 0x0100\n'))

    # 4b. code banks 1 and 2 (docs/banking.md; bank 2 = the OSD data bank): each gets the common-area copy, its
    # sixteen sectors after bank 0 and a manifest entry; the gate checks both
    r, ob = pack(d, 'banked', {0x0000: code, 0x18000: b'\x11' * 0x40, 0x28000: b'\x22' * 0x80},
                 extra=['--common-end', '0x6FFF'])
    check(r.returncode == 0, 'pack of an image with banks 1 and 2: ' + r.stderr)
    mb = json.load(open(os.path.join(ob, 'manifest.json')))
    b2 = open(os.path.join(ob, 'banked-bank2.bin'), 'rb').read()
    check(mb['bank2'] and mb['bank2']['bank2_bytes'] == 0x80 and mb['bank1']['bank1_bytes'] == 0x40 and
          mb['sectors']['banks'] == [0, 1, 2] and mb['sectors']['count'] == 48, 'manifest names banks 1 and 2')
    check(b2[:0x300] == code and b2[0x8000:0x8080] == b'\x22' * 0x80 and b2[0x8080:] == b'\xff' * (BANK - 0x8080),
          'bank 2 = common copy + its bytes, 0xFF elsewhere')
    rows = [l.split('\t')[0] for l in open(os.path.join(ob, 'banked-sectors.tsv')) if not l.startswith('#')]
    check(len(rows) == 48 and rows[32] == '0x20000' and rows[-1] == '0x2F000', 'sector list: banks 0, 1, 2')
    g = subprocess.run([sys.executable, GATE, ob, 'banked', '--marker', MARK, '--board', 'pcb800869', '--chip', 'rl6492', '--common-end',
                        '0x6FFF'], capture_output=True, text=True)
    check(g.returncode == 0, 'gate passes banks 1 and 2: ' + g.stdout + g.stderr)
    patch_b2 = bytearray(b2)
    patch_b2[0x10] ^= 0xFF
    open(os.path.join(ob, 'banked-bank2.bin'), 'wb').write(patch_b2)
    g = subprocess.run([sys.executable, GATE, ob, 'banked', '--marker', MARK, '--board', 'pcb800869', '--chip', 'rl6492', '--common-end',
                        '0x6FFF'], capture_output=True, text=True)
    check(g.returncode != 0 and 'B9 BANK2' in g.stdout + g.stderr, 'gate fails a bank 2 common area that differs')
    # 4c. bank 2 without bank 1 (an image whose cold code fits bank 0): no bank 1 file, manifest bank1 = None,
    # the sector list goes from bank 0 straight to 0x20000 (the writer never touches bank 1 sectors)
    r, ob = pack(d, 'b2only', {0x0000: code, 0x28000: b'\x22' * 0x80}, extra=['--common-end', '0x6FFF'])
    check(r.returncode == 0, 'pack of an image with bank 2 only: ' + r.stderr)
    mb = json.load(open(os.path.join(ob, 'manifest.json')))
    check(mb['bank1'] is None and mb['bank2'] and mb['bank2']['bank2_bytes'] == 0x80 and
          mb['sectors']['banks'] == [0, 2] and mb['sectors']['count'] == 32, 'manifest names bank 2 only')
    check(not os.path.exists(os.path.join(ob, 'b2only-bank1.bin')), 'no bank 1 file without bank 1 bytes')
    b2 = open(os.path.join(ob, 'b2only-bank2.bin'), 'rb').read()
    check(b2[:0x300] == code and b2[0x8000:0x8080] == b'\x22' * 0x80, 'bank 2 only: common copy + its bytes')
    rows = [l.split('\t')[0] for l in open(os.path.join(ob, 'b2only-sectors.tsv')) if not l.startswith('#')]
    check(len(rows) == 32 and rows[15] == '0x0F000' and rows[16] == '0x20000' and rows[-1] == '0x2F000',
          'sector list: banks 0 and 2, no bank 1 sector')
    g = subprocess.run([sys.executable, GATE, ob, 'b2only', '--marker', MARK, '--board', 'pcb800869', '--chip', 'rl6492', '--common-end',
                        '0x6FFF'], capture_output=True, text=True)
    check(g.returncode == 0, 'gate passes bank 2 only: ' + g.stdout + g.stderr)
    r, o = pack(d, 'bank8', {0x0000: code, 0x88000: b'\x33'}, extra=['--common-end', '0x6FFF'])
    check(r.returncode != 0 and 'above the last code bank 7' in r.stderr, 'bytes above bank 7 refused: ' + r.stderr)
    # 4d. bank 3 (the second OSD data bank) with banks 1 and 2: same layout rules, 64 sectors, OFL licence listed
    r, ob = pack(d, 'banked3', {0x0000: code, 0x18000: b'\x11' * 0x40, 0x28000: b'\x22' * 0x80, 0x38000: b'\x33' * 0x90},
                 extra=['--common-end', '0x6FFF'])
    check(r.returncode == 0, 'pack of an image with banks 1, 2 and 3: ' + r.stderr)
    mb = json.load(open(os.path.join(ob, 'manifest.json')))
    b3 = open(os.path.join(ob, 'banked3-bank3.bin'), 'rb').read()
    check(mb['bank3'] and mb['bank3']['bank3_bytes'] == 0x90 and mb['sectors']['banks'] == [0, 1, 2, 3] and
          mb['sectors']['count'] == 64, 'manifest names banks 1, 2 and 3')
    check(b3[:0x300] == code and b3[0x8000:0x8090] == b'\x33' * 0x90 and b3[0x8090:] == b'\xff' * (BANK - 0x8090),
          'bank 3 = common copy + its bytes, 0xFF elsewhere')
    rows = [l.split('\t')[0] for l in open(os.path.join(ob, 'banked3-sectors.tsv')) if not l.startswith('#')]
    check(len(rows) == 64 and rows[48] == '0x30000' and rows[-1] == '0x3F000', 'sector list: banks 0 to 3')
    check('bank2 to bank4' in json.dumps(mb['licences']) and os.path.exists(os.path.join(ob, 'OFL.txt')), 'OFL licence with bank 3')
    g = subprocess.run([sys.executable, GATE, ob, 'banked3', '--marker', MARK, '--board', 'pcb800869', '--chip', 'rl6492', '--common-end',
                        '0x6FFF'], capture_output=True, text=True)
    check(g.returncode == 0, 'gate passes banks 1, 2 and 3: ' + g.stdout + g.stderr)
    patch_b3 = bytearray(b3)
    patch_b3[0x10] ^= 0xFF
    open(os.path.join(ob, 'banked3-bank3.bin'), 'wb').write(patch_b3)
    g = subprocess.run([sys.executable, GATE, ob, 'banked3', '--marker', MARK, '--board', 'pcb800869', '--chip', 'rl6492', '--common-end',
                        '0x6FFF'], capture_output=True, text=True)
    check(g.returncode != 0 and 'B9 BANK3' in g.stdout + g.stderr, 'gate fails a bank 3 common area that differs')
    # bank 3 alone (no banks 1 and 2): the sector list goes from bank 0 straight to 0x30000
    r, ob = pack(d, 'b3only', {0x0000: code, 0x38000: b'\x33' * 0x80}, extra=['--common-end', '0x6FFF'])
    check(r.returncode == 0, 'pack of an image with bank 3 only: ' + r.stderr)
    mb = json.load(open(os.path.join(ob, 'manifest.json')))
    check(mb['bank1'] is None and mb['bank2'] is None and mb['bank3'] and mb['sectors']['banks'] == [0, 3] and
          mb['sectors']['count'] == 32, 'manifest names bank 3 only')
    rows = [l.split('\t')[0] for l in open(os.path.join(ob, 'b3only-sectors.tsv')) if not l.startswith('#')]
    check(rows[15] == '0x0F000' and rows[16] == '0x30000', 'sector list: banks 0 and 3, no bank 1 or 2 sector')

    # 4e. bank 4 (the third OSD data bank) with banks 1 to 3: 80 sectors, OFL licence listed
    r, ob = pack(d, 'banked4', {0x0000: code, 0x18000: b'\x11' * 0x40, 0x28000: b'\x22' * 0x80, 0x38000: b'\x33' * 0x90,
                                0x48000: b'\x44' * 0xA0}, extra=['--common-end', '0x6FFF'])
    check(r.returncode == 0, 'pack of an image with banks 1 to 4: ' + r.stderr)
    mb = json.load(open(os.path.join(ob, 'manifest.json')))
    b4 = open(os.path.join(ob, 'banked4-bank4.bin'), 'rb').read()
    check(mb['bank4'] and mb['bank4']['bank4_bytes'] == 0xA0 and mb['sectors']['banks'] == [0, 1, 2, 3, 4] and
          mb['sectors']['count'] == 80, 'manifest names banks 1 to 4')
    check(b4[:0x300] == code and b4[0x8000:0x80A0] == b'\x44' * 0xA0 and b4[0x80A0:] == b'\xff' * (BANK - 0x80A0),
          'bank 4 = common copy + its bytes, 0xFF elsewhere')
    rows = [l.split('\t')[0] for l in open(os.path.join(ob, 'banked4-sectors.tsv')) if not l.startswith('#')]
    check(len(rows) == 80 and rows[64] == '0x40000' and rows[-1] == '0x4F000' and '0x5F000' not in rows,
          'sector list: banks 0 to 4, never 0x5F000')
    check('bank2 to bank4' in json.dumps(mb['licences']) and os.path.exists(os.path.join(ob, 'OFL.txt')), 'OFL licence with bank 4')
    g = subprocess.run([sys.executable, GATE, ob, 'banked4', '--marker', MARK, '--board', 'pcb800869', '--chip', 'rl6492', '--common-end',
                        '0x6FFF'], capture_output=True, text=True)
    check(g.returncode == 0, 'gate passes banks 1 to 4: ' + g.stdout + g.stderr)
    patch_b4 = bytearray(b4)
    patch_b4[0x10] ^= 0xFF
    open(os.path.join(ob, 'banked4-bank4.bin'), 'wb').write(patch_b4)
    g = subprocess.run([sys.executable, GATE, ob, 'banked4', '--marker', MARK, '--board', 'pcb800869', '--chip', 'rl6492', '--common-end',
                        '0x6FFF'], capture_output=True, text=True)
    check(g.returncode != 0 and 'B9 BANK4' in g.stdout + g.stderr, 'gate fails a bank 4 common area that differs')
    # bank 4 alone: the sector list goes from bank 0 straight to 0x40000
    r, ob = pack(d, 'b4only', {0x0000: code, 0x48000: b'\x44' * 0x80}, extra=['--common-end', '0x6FFF'])
    check(r.returncode == 0, 'pack of an image with bank 4 only: ' + r.stderr)
    mb = json.load(open(os.path.join(ob, 'manifest.json')))
    check(mb['bank1'] is None and mb['bank3'] is None and mb['bank4'] and mb['sectors']['banks'] == [0, 4] and
          mb['sectors']['count'] == 32, 'manifest names bank 4 only')
    rows = [l.split('\t')[0] for l in open(os.path.join(ob, 'b4only-sectors.tsv')) if not l.startswith('#')]
    check(rows[15] == '0x0F000' and rows[16] == '0x40000', 'sector list: banks 0 and 4, no bank 1 to 3 sector')
    # bank 6 (the M3 bank, docs/banking.md "Bank 6"): sectors 0x60000-0x6F000, never a bank 5 sector
    r, ob = pack(d, 'b6only', {0x0000: code, 0x68000: b'\x66' * 0x80}, extra=['--common-end', '0x6FFF'])
    check(r.returncode == 0, 'pack of an image with bank 6 only: ' + r.stderr)
    mb = json.load(open(os.path.join(ob, 'manifest.json')))
    check(mb['bank4'] is None and mb['bank6'] and mb['sectors']['banks'] == [0, 6] and mb['sectors']['count'] == 32,
          'manifest names bank 6 only')
    rows = [l.split('\t')[0] for l in open(os.path.join(ob, 'b6only-sectors.tsv')) if not l.startswith('#')]
    check(rows[16] == '0x60000' and rows[-1] == '0x6F000' and not any(x.startswith('0x5') for x in rows),
          'sector list: banks 0 and 6, no bank 5 sector (0x5F000 never)')
    g = subprocess.run([sys.executable, GATE, ob, 'b6only', '--marker', MARK, '--board', 'pcb800869', '--chip', 'rl6492',
                        '--common-end', '0x6FFF'], capture_output=True, text=True)
    check(g.returncode == 0, 'gate passes a bank 6 image: ' + g.stdout + g.stderr)
    # bank 7 (the growth bank, docs/banking.md "Bank 7"): sectors 0x70000-0x7F000 after the bank 6 ones
    r, ob = pack(d, 'b67', {0x0000: code, 0x68000: b'\x66' * 0x80, 0x78000: b'\x77' * 0x7E00}, extra=['--common-end', '0x6FFF'])
    check(r.returncode == 0, 'pack of an image with banks 6 and 7: ' + r.stderr)
    mb = json.load(open(os.path.join(ob, 'manifest.json')))
    b7 = open(os.path.join(ob, 'b67-bank7.bin'), 'rb').read()
    check(mb['bank7'] and mb['bank7']['bank7_bytes'] == 0x7E00 and mb['sectors']['banks'] == [0, 6, 7] and
          mb['sectors']['count'] == 48, 'manifest names banks 6 and 7')
    check(b7[:0x300] == code and b7[0x7000:0x8000] == b'\xff' * SECTOR and b7[0x8000:0xFE00] == b'\x77' * 0x7E00 and
          b7[0xFE00:] == b'\xff' * 0x200, 'bank 7 = common copy + its bytes, 0xFF elsewhere')
    rows = [l.split('\t')[0] for l in open(os.path.join(ob, 'b67-sectors.tsv')) if not l.startswith('#')]
    check(len(rows) == 48 and rows[32] == '0x70000' and rows[-1] == '0x7F000', 'sector list: banks 0, 6 and 7')
    plan = open(os.path.join(ob, 'b67-writeplan.txt')).read()
    check('stage\t2\tevery bank-7 sector' in plan, 'write plan: bank 7 in stage 2')
    gargs = [sys.executable, GATE, ob, 'b67', '--marker', MARK, '--board', 'pcb800869', '--chip', 'rl6492', '--common-end', '0x6FFF']
    g = subprocess.run(gargs, capture_output=True, text=True)
    check(g.returncode == 0, 'gate passes a bank 7 image: ' + g.stdout + g.stderr)
    open(os.path.join(ob, 'b67-bank7.bin'), 'wb').write(bytes([b7[0] ^ 0xFF]) + b7[1:])
    g = subprocess.run(gargs, capture_output=True, text=True)
    check(g.returncode != 0 and 'B9 BANK7' in g.stdout + g.stderr, 'gate fails a bank 7 common area that differs')
    os.remove(os.path.join(ob, 'b67-bank7.bin'))
    g = subprocess.run(gargs, capture_output=True, text=True)
    check(g.returncode != 0 and 'the manifest lists bank 7' in g.stdout + g.stderr, 'gate fails a missing bank 7 file')

    # 4f. bank 5 (docs/banking.md "Bank 5"): only 0x50000-0x5EFFF; the board's HDCP key sector 0x5F000 is never in the
    # bank file, the sector list or (over a base image) the 1 MB image
    base = bytearray((i * 7 + 3) & 0xFF for i in range(0x100000))
    basep = os.path.join(d, 'base5.bin')
    open(basep, 'wb').write(base)
    r, ob = pack(d, 'b5', {0x0000: code, 0x58000: b'\x55' * 0x7000}, extra=['--common-end', '0x6FFF', '--base', basep])
    check(r.returncode == 0, 'pack of an image with bank 5 up to 0x5EFFF: ' + r.stderr)
    mb = json.load(open(os.path.join(ob, 'manifest.json')))
    b5 = open(os.path.join(ob, 'b5-bank5.bin'), 'rb').read()
    check(mb['bank5'] and mb['bank5']['bank5_bytes'] == 0x7000 and mb['sectors']['banks'] == [0, 5] and
          mb['sectors']['count'] == 31, 'manifest names bank 5 with 15 sectors')
    check(len(b5) == 0xF000 and b5[:0x300] == code and b5[0x7000:0x8000] == b'\xff' * SECTOR and
          b5[0x8000:] == b'\x55' * 0x7000, 'bank 5 file = 60 KB: common copy, sector 0x57000 0xFF, its bytes')
    rows = [l.split('\t')[0] for l in open(os.path.join(ob, 'b5-sectors.tsv')) if not l.startswith('#')]
    check(len(rows) == 31 and rows[16] == '0x50000' and rows[-1] == '0x5E000' and '0x5F000' not in rows,
          'sector list: banks 0 and 5, 0x50000-0x5E000, never 0x5F000')
    img = open(os.path.join(ob, 'b5-1mb.bin'), 'rb').read()
    check(img[0x5F000:0x60000] == b'\xff' * 0x1000 and img[0x50000:0x5F000] == b5,
          '1 MB image: bank 5 at 0x50000, the base\'s HDCP key sector 0x5F000 blanked to 0xFF (design:hdcp)')
    check(img[0x60000:0x61000] == base[0x60000:0x61000], '1 MB image: other base bytes kept')
    check(gate(ob, 'b5').returncode != 0, 'gate without --common-end refuses the bank 5 file')
    g = subprocess.run([sys.executable, GATE, ob, 'b5', '--marker', MARK, '--board', 'pcb800869', '--chip', 'rl6492',
                        '--common-end', '0x6FFF'], capture_output=True, text=True)
    check(g.returncode == 0, 'gate passes a bank 5 image: ' + g.stdout + g.stderr)
    open(os.path.join(ob, 'b5-bank5.bin'), 'wb').write(b5 + b'\xff' * SECTOR)     # a 64 KB bank 5 file
    g = subprocess.run([sys.executable, GATE, ob, 'b5', '--marker', MARK, '--board', 'pcb800869', '--chip', 'rl6492',
                        '--common-end', '0x6FFF'], capture_output=True, text=True)
    check(g.returncode != 0 and 'B9 BANK5' in g.stdout + g.stderr, 'gate fails a 64 KB bank 5 file (would reach 0x5F000)')
    with open(os.path.join(ob, 'b5-sectors.tsv'), 'a') as fh:
        fh.write('0x5F000\t0x1000\t%s\n' % ('0' * 64))
    g = subprocess.run([sys.executable, GATE, ob, 'b5', '--marker', MARK, '--board', 'pcb800869', '--chip', 'rl6492',
                        '--common-end', '0x6FFF'], capture_output=True, text=True)
    check(g.returncode != 0 and 'B10 PROTECT' in g.stdout + g.stderr, 'gate fails a sector list with 0x5F000')
    r, ob = pack(d, 'b5hdcp', {0x0000: code, 0x5F000: b'\x5f' * 0x10}, extra=['--common-end', '0x6FFF'])
    check(r.returncode != 0 and 'protected range follows' in r.stderr and not os.path.exists(ob),
          'pack refuses bank 5 bytes at 0x5F000, nothing written')
    r, ob = pack(d, 'b5top', {0x0000: code, 0x5EFF0: b'\x5e' * 0x20}, extra=['--common-end', '0x6FFF'])
    check(r.returncode != 0 and 'protected range follows' in r.stderr, 'pack refuses bank 5 bytes that run into 0x5F000')

    # 5. the three write sets from a readback of a board that holds another image with the marker
    old = bytearray((i * 13 + 1) & 0xFF for i in range(BANK))
    old[0x7000:0x7002] = b'\x55\xaa'
    rbp = os.path.join(d, 'readback.bin')
    open(rbp, 'wb').write(bytes(old) + b'\xa5' * (0x100000 - BANK))
    r = subprocess.run([sys.executable, STAGES, rbp, os.path.join(out, 'free-bank0.bin'), os.path.join(d, 'jx'),
                        '--jedec', 'EF4014'], capture_output=True, text=True)
    check(r.returncode != 0 and 'JEDEC' in r.stderr and not os.path.exists(os.path.join(d, 'jx')),
          'bm5_stages refuses a flash that is not the ZB25VQ80 (point 19)')
    sd = os.path.join(d, 'stages')
    r = subprocess.run([sys.executable, STAGES, rbp, os.path.join(out, 'free-bank0.bin'), sd, '--jedec', '5E6014'],
                       capture_output=True, text=True)
    check(r.returncode == 0, 'bm5_stages: ' + r.stderr)
    flash = bytearray(old)
    for k, name in enumerate(('set1-unmark', 'set2-body', 'set3-mark')):
        p = os.path.join(sd, name)
        secs = sorted({int(f[7:12], 16) for f in os.listdir(p)})
        if name != 'set2-body':
            check(secs == [0x7000], '%s touches only sector 0x07000 (%s)' % (name, secs))
        check(all(s < BANK for s in secs), '%s stays in bank 0' % name)
        for s in secs:
            orig = open(os.path.join(p, 'sector_%05x_orig.bin' % s), 'rb').read()
            new = open(os.path.join(p, 'sector_%05x_new.bin' % s), 'rb').read()
            check(orig == bytes(flash[s:s + SECTOR]), '%s: orig of 0x%05X = what the flash holds' % (name, s))
            if name != 'set3-mark':
                check(new[0x7000 - s:0x7002 - s] != b'\x55\xaa' if s == 0x7000 else True,
                      '%s: 0x07000 written without the marker' % name)
            flash[s:s + SECTOR] = new
        if name != 'set3-mark':
            check(flash[0x7000:0x7002] == b'\xff\xff', 'after %s the flash has no marker' % name)
    check(bytes(flash) == b0, 'the three sets give the built bank 0')
    # a bank 0 without the marker is refused
    r = subprocess.run([sys.executable, STAGES, rbp, os.path.join(out, 'free-bank0-unmarked.bin'),
                        os.path.join(d, 'stages2')], capture_output=True, text=True)
    check(r.returncode != 0 and not os.path.exists(os.path.join(d, 'stages2')), 'bm5_stages refuses a bank 0 without the marker')
    # a board without a marker: set 1 is empty
    old2 = bytearray(old)
    old2[0x7000:0x7002] = b'\xff\xff'
    open(rbp, 'wb').write(bytes(old2))
    r = subprocess.run([sys.executable, STAGES, rbp, os.path.join(out, 'free-bank0.bin'), os.path.join(d, 'stages3')],
                       capture_output=True, text=True)
    check(r.returncode == 0 and os.listdir(os.path.join(d, 'stages3', 'set1-unmark')) == [],
          'set 1 is empty when the board has no marker')

# 6. B1 (spec/image.md BM1): the marker sector holds only the marker. The packer refuses a linked byte anywhere in it
# (nothing written); the post-pack gate fails a bank 0 with a byte there; bm5_stages refuses such a bank 0 unless it
# is told it restores a bank 0 that is not Silma's
with tempfile.TemporaryDirectory() as d:
    r, out = pack(d, 'insector', {0x0000: code, 0x7100: b'\x12\x34'})
    check(r.returncode != 0 and 'marker sector' in r.stderr and not os.path.exists(os.path.join(out, 'insector-bank0.bin')),
          'packer refuses a linked byte in the marker sector: ' + r.stderr.strip()[-120:])
    r, out = pack(d, 'ok', {0x0000: code})
    check(r.returncode == 0, 'packer: ' + r.stderr)
    b0 = bytearray(open(os.path.join(out, 'ok-bank0.bin'), 'rb').read())
    check(all(x == 0xFF for i, x in enumerate(b0[0x7000:0x8000]) if i >= 2), 'marker sector 0xFF apart from the marker')
    o2 = os.path.join(d, 'ok2')
    shutil.copytree(out, o2)
    for fn in os.listdir(o2):
        if fn.startswith('ok-') and fn.endswith('.bin') and 'unmarked' not in fn:
            p_ = os.path.join(o2, fn)
            bb = bytearray(open(p_, 'rb').read())
            bb[0x7100] = 0x00
            open(p_, 'wb').write(bb)
    g = gate(o2, 'ok')
    check(g.returncode != 0 and 'B8 SECTOR' in g.stdout, 'post-pack gate fails a byte in the marker sector')
    bad = os.path.join(d, 'bad-bank0.bin')
    bb = bytearray(b0)
    bb[0x7100] = 0x00
    open(bad, 'wb').write(bb)
    rbp = os.path.join(d, 'rb.bin')
    open(rbp, 'wb').write(bytes(b0))
    r = subprocess.run([sys.executable, STAGES, rbp, bad, os.path.join(d, 's1')], capture_output=True, text=True)
    check(r.returncode != 0 and not os.path.exists(os.path.join(d, 's1')), 'bm5_stages refuses code in the marker sector')
    r = subprocess.run([sys.executable, STAGES, rbp, bad, os.path.join(d, 's2'), '--allow-sector-code'],
                       capture_output=True, text=True)
    check(r.returncode == 0 and 'WARNING' in r.stdout, 'bm5_stages --allow-sector-code restores it with a warning')

print('%s: test_pack_bootmark (%d failures)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
