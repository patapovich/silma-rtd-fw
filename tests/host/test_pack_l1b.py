#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: packing a layout L1b image (spec/update/layout.md UP.R.PACK; tools/pack.py --layout l1b,
tools/gates/gate_bootmark.py --layout l1b, tools/gates/gate_hdcpguard.py --layout l1b) on made-up links:
  * the home bank file = main area + image header at 0x7000 + HICODE (linked at 0x18000); code bank N (linked at bank
    N + 1) gets the common area copy; no boot marker and no bank-0 file without --loader
  * the image header parses (tools/fwpkg.parse_header), names home bank 1 and one row per bank file, and equals the
    header tools/fwpkg.py makes from the same bank files (the installer writes the package's header: same image id);
    `fwpkg.py pack` of the out/ (with and without the loader bank) carries that header, takes its meta from it and
    refuses an option that differs
  * --loader: bank 0 = the loader with its marker, the hand-over bytes compared (UP.B.HAND), the marker sector last
  * code bank 7 (flash bank 8, docs/banking.md "Bank 7") packs as the eighth header row (format.tsv max_banks)
  * the packer refuses (nothing written) bytes above the main area in bank 0, in the low half of bank 1, past bank 8,
    a loader without the marker or with other hand-over bytes, --loader in layout l0
  * --base: both HDCP key places (L0 0x5F000, L1b 0xBF000) are 0xFF in the 1 MB image
  * the post-pack gate passes the outputs and fails each injected fault (header, common copy, stray bank 0, write
    plan, sector list, manifest map, hand-over)
"""
import json, os, shutil, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import fwpkg  # noqa: E402

PACK = os.path.join(ROOT, 'tools', 'pack.py')
GATE = os.path.join(ROOT, 'tools', 'gates', 'gate_bootmark.py')
HDCP = os.path.join(ROOT, 'tools', 'gates', 'gate_hdcpguard.py')
BANK, SECTOR = 0x10000, 0x1000
HAND = bytes([0xF0] + [0x00] * 7)       # MOVX @DPTR,A + 7 x NOP at 0x0078 (UP.B.HAND)
fails = 0


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


def ihx(path, chunks):
    with open(path, 'w') as fh:
        hi = 0
        for addr, data in sorted(chunks.items()):
            for k in range(0, len(data), 16):
                part = data[k:k + 16]
                a = addr + k
                if a >> 16 != hi:
                    hi = a >> 16
                    ext = bytes([2, 0, 0, 4, hi >> 8, hi & 0xFF])
                    fh.write(':%s%02X\n' % (ext.hex().upper(), (-sum(ext)) & 0xFF))
                a &= 0xFFFF
                rec = bytes([len(part), a >> 8, a & 0xFF, 0]) + part
                fh.write(':%s%02X\n' % (rec.hex().upper(), (-sum(rec)) & 0xFF))
        fh.write(':00000001FF\n')


def pack(d, name, chunks, extra=(), layout='l1b'):
    src = os.path.join(d, name + '.ihx')
    ihx(src, chunks)
    noi = os.path.join(d, 'silma.noi')
    open(noi, 'w').write('DEF _silma_boot_marker 0x7000\nDEF _other 0x0100\n')
    out = os.path.join(d, name)
    cmd = [sys.executable, PACK, '--ihx', src, '--out', out, '--name', name, '--build-id', '0x12345678u',
           '--board', 'pcb800869', '--chip', 'rl6492', '--common-end', '0x6FFF', '--extra', noi,
           '--variant', 'board=pcb800869', '--variant', 'debug=0', '--layout', layout] + list(extra)
    return subprocess.run(cmd, capture_output=True, text=True), out


def fwpkg_cli(*args):
    return subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'fwpkg.py')] + list(args), capture_output=True,
                          text=True)


def gate(out, name):
    return subprocess.run([sys.executable, GATE, out, name, '--marker', '0x7000=55AA', '--board', 'pcb800869',
                           '--chip', 'rl6492', '--common-end', '0x6FFF', '--layout', 'l1b'], capture_output=True, text=True)


def rd(out, name, n):
    return open(os.path.join(out, '%s-bank%d.bin' % (name, n)), 'rb').read()


def made_up(seed, n):
    return bytes((i * seed + 11) & 0xFF for i in range(n))


main_area = bytearray(made_up(7, 0x400))
main_area[0x78:0x80] = HAND
LINK = {0x0000: bytes(main_area), 0x18000: made_up(13, 0x300), 0x28000: made_up(5, 0x200), 0x78000: made_up(3, 0x180)}

with tempfile.TemporaryDirectory() as d:
    # 1. no loader
    r, out = pack(d, 'img', LINK)
    check(r.returncode == 0, 'l1b pack: ' + r.stderr)
    files = sorted(f for f in os.listdir(out) if f.endswith('.bin'))
    check(files == ['img-1mb.bin', 'img-bank1.bin', 'img-bank2.bin', 'img-bank7.bin'], 'outputs %s' % files)
    home, b2, b7 = rd(out, 'img', 1), rd(out, 'img', 2), rd(out, 'img', 7)
    check(home[:0x400] == bytes(main_area) and home[0x8000:0x8300] == LINK[0x18000], 'home bank = main area + HICODE')
    check(b2[:0x7000] == home[:0x7000] and b7[:0x7000] == home[:0x7000], 'code banks hold the common area copy')
    check(b2[0x8000:0x8200] == LINK[0x28000] and b7[0x8000:0x8180] == LINK[0x78000], 'code bank bytes at 0x8000')
    check(b2[0x7000:0x8000] == b'\xff' * SECTOR, 'code bank header sector 0xFF')
    h = fwpkg.parse_header(home, 0x7000)
    check(h['home'] == 1 and [x['bank'] for x in h['rows']] == [1, 2, 7] and all(x['end'] == 0xFDFF for x in h['rows']),
          'header rows %s' % h['rows'])
    check(h['build_id'] == bytes.fromhex('12345678') and h['variant'] == 0, 'header build id / variant')
    check(home[0x7000 + h['size']:0x8000] == b'\xff' * (0x1000 - h['size']), 'header sector 0xFF past the header')
    man = json.load(open(os.path.join(out, 'manifest.json')))
    check(man['layout'] == 'l1b' and man['bank0'] is None and man['boot_marker'] is None
          and man['image_header']['id'] == '%08X' % h['id'], 'manifest layout, no bank 0, header id')
    sec = [ln.split('\t')[0] for ln in open(os.path.join(out, 'img-sectors.tsv')) if not ln.startswith('#')]
    check(len(sec) == 48 and sec[0] == '0x10000' and '0x00000' not in sec, 'sector list: banks 1, 2, 7 only')
    img = open(os.path.join(out, 'img-1mb.bin'), 'rb').read()
    check(img[:BANK] == b'\xff' * BANK and img[BANK:2 * BANK] == home and img[7 * BANK:8 * BANK] == b7, '1 MB image')
    g = gate(out, 'img')
    check(g.returncode == 0, 'gate passes the l1b outputs: ' + g.stdout)
    g = subprocess.run([sys.executable, HDCP, ROOT, '--board', 'pcb800869', '--out', out, '--layout', 'l1b'],
                       capture_output=True, text=True)
    check('K1' not in g.stdout, 'hdcpguard K1 l1b: ' + g.stdout[-300:])
    # the package's image header (tools/fwpkg.py from the same bank files) is the live header: same image id
    lay = fwpkg.layout('pcb800869')
    common, banks = fwpkg.image_from_build(out, 'release', lay)
    meta = {'board': lay['board_id'], 'chip': lay['chip_id'], 'variant': 0, 'version': [0, 0, 0, 0],
            'build_id': bytes.fromhex('12345678'), 'settings': 0}
    check(fwpkg.image_header(meta, common, banks) == bytes(home[0x7000:0x7000 + h['size']]),
          'fwpkg header of the bank files = the packed header')
    # code from 0x7000 (UP.P.LOW): the row and the package say so, the gate passes; not in the home bank
    r, low = pack(d, 'low', {**LINK, 0x77F00: made_up(9, 0x100)})
    lh = fwpkg.parse_header(rd(low, 'low', 1), 0x7000) if r.returncode == 0 else {'rows': [], 'id': 0}
    check([(x['bank'], x['start']) for x in lh['rows']] == [(1, 0x8000), (2, 0x8000), (7, 0x7000)], 'rows of code from 0x7000: %s %s' % (
        lh['rows'], r.stderr[-200:]))
    g = gate(low, 'low')
    check(g.returncode == 0, 'gate passes code from 0x7000: ' + g.stdout[-400:])
    lb = os.path.join(low, 'low-bank2.bin')
    raw = bytearray(open(lb, 'rb').read())
    raw[0x7123] = 0
    open(lb, 'wb').write(raw)
    check('0x7123' in gate(low, 'low').stdout, 'gate: a byte at 0x7123 of a bank whose row begins at 0x8000')
    raw[0x7123] = 0xFF
    open(lb, 'wb').write(raw)
    r = fwpkg_cli('pack', os.path.join(d, 'low.slmp'), '--banks', low)
    lp = fwpkg.parse(open(os.path.join(d, 'low.slmp'), 'rb').read(), lay) if r.returncode == 0 else {'image': {'id': None}, 'min_loader': 0}
    check((lp['image']['id'], lp['min_loader']) == (lh['id'], max(fwpkg.F['loader_low'], lay['board_loader'])), 'package of code from 0x7000: %s' % r.stderr[-200:])
    r, _ = pack(d, 'lowhome', {**LINK, 0x17F00: made_up(9, 0x100)})
    check(r.returncode != 0, 'code from 0x7000 in the home bank refused')
    # `fwpkg.py pack` of the l1b out/: meta from the built header, the package carries that header (same image id)
    slmp = os.path.join(d, 'img.slmp')
    r = fwpkg_cli('pack', slmp, '--banks', out)
    check(r.returncode == 0, 'fwpkg pack of an l1b out/: ' + r.stderr[-200:])
    pk = open(slmp, 'rb').read() if r.returncode == 0 else b''
    info = fwpkg.parse(pk, lay) if pk else {'image': {'id': None}}
    check(info['image']['id'] == h['id'], 'package image id = the built header id (%s, %08X)' % (info['image']['id'], h['id']))
    check(pk and fwpkg.unpack(pk, lay)[1][0x7000:0x7000 + h['size']] == home[0x7000:0x7000 + h['size']],
          'the installer writes the built header')
    r = fwpkg_cli('pack', slmp + '2', '--banks', out, '--build-id', '12345678', '--version', '0.0.0.0')
    check(r.returncode == 0, 'fwpkg pack with options equal to the built header: ' + r.stderr[-200:])
    r = fwpkg_cli('pack', slmp + '3', '--banks', out, '--version', '1.2.3.4')
    check(r.returncode != 0 and 'differs from the built image header' in r.stderr and not os.path.exists(slmp + '3'),
          'fwpkg refuses a version other than the built header\'s: ' + r.stderr[-200:])
    r = fwpkg_cli('pack', slmp + '4', '--banks', out, '--bank-map', '1:1,2:2,7:7')
    check(r.returncode == 0, 'fwpkg --bank-map packs from the options (old-link path): ' + r.stderr[-200:])

    # the panel the image is made for: in the manifest, and as its number in the header and in the package
    check(man['panel'] is None and h['panel'] == 0, 'packed without --panel: no name, number 0')
    r, pout = pack(d, 'pnl', LINK, ('--panel', '097l1jy12a'))
    check(r.returncode == 0, 'pack --panel: ' + r.stderr[-200:])
    ph = fwpkg.parse_header(rd(pout, 'pnl', 1), 0x7000)
    pman = json.load(open(os.path.join(pout, 'manifest.json')))
    check((ph['panel'], ph['variant'], pman['panel'], pman['image_header']['panel']) == (1, 0, '097l1jy12a', 1), 'panel 1: %s' % ph)
    r = fwpkg_cli('pack', slmp + '5', '--banks', pout)
    check(r.returncode == 0 and fwpkg.parse(open(slmp + '5', 'rb').read(), lay)['image']['panel'] == 1, 'package for panel 1: ' + r.stderr[-200:])
    r, pout = pack(d, 'nopnl', LINK, ('--panel', 'nosuch'))
    check(r.returncode != 0 and 'no panel file hw/panels/nosuch.conf' in r.stderr and not os.path.exists(os.path.join(pout, 'manifest.json')),
          'an unknown panel: refused: ' + r.stderr[-200:])

    # 2. faults the gate must find
    def faulted(tag, fn, src=out):
        o = os.path.join(d, 'f-' + tag)
        shutil.rmtree(o, ignore_errors=True)
        shutil.copytree(src, o)
        fn(o)
        g = gate(o, 'img')
        check(g.returncode != 0 and tag in g.stdout, 'gate finds %s: %s' % (tag, g.stdout[-200:]))

    def patch(o, fn, off, data):
        p = os.path.join(o, fn)
        b = bytearray(open(p, 'rb').read())
        b[off:off + len(data)] = data
        open(p, 'wb').write(b)

    faulted('B11 HEADER', lambda o: patch(o, 'img-bank1.bin', 0x7008, b'\x09'))
    faulted('B9 BANK2', lambda o: patch(o, 'img-bank2.bin', 0x0100, b'\x00'))
    faulted('B1 MARKER', lambda o: shutil.copy(os.path.join(o, 'img-bank2.bin'), os.path.join(o, 'img-bank0.bin')))

    def plan_drop(o):
        p = os.path.join(o, 'img-writeplan.txt')
        open(p, 'w').write(''.join(ln for ln in open(p) if not ln.startswith('stage\t1')))
    faulted('B6 PLAN', plan_drop)

    def row_drop(o):
        p = os.path.join(o, 'img-sectors.tsv')
        rows = open(p).readlines()
        open(p, 'w').write(''.join(rows[:-1]))
    faulted('B4 SECTORS', row_drop)

    def map_l0(o):
        p = os.path.join(o, 'manifest.json')
        m = json.load(open(p))
        m['flash']['protect'][-1]['start'] = '0x5F000'
        json.dump(m, open(p, 'w'))
    faulted('B10 PROTECT', map_l0)

    # 3. with the loader
    loader = bytearray(made_up(9, BANK))
    loader[0x7000:0x8000] = b'\xff' * SECTOR
    loader[0x7000:0x7002] = b'\x55\xaa'
    loader[0x78:0x80] = HAND
    lp = os.path.join(d, 'loader.bin')
    open(lp, 'wb').write(loader)
    r, out2 = pack(d, 'img', LINK, ['--loader', lp])
    check(r.returncode == 0, 'l1b pack with a loader: ' + r.stderr)
    check(rd(out2, 'img', 0) == bytes(loader), 'bank 0 = the loader')
    unm = open(os.path.join(out2, 'img-bank0-unmarked.bin'), 'rb').read()
    check(unm[0x7000:0x7002] == b'\xff\xff' and unm[0x7002:] == bytes(loader[0x7002:]), 'unmarked loader stage')
    plan = open(os.path.join(out2, 'img-writeplan.txt')).read()
    check(plan.index('stage\t3\tsector 0x17000') < plan.index('stage\t4\tsector 0x07000'),
          'the header sector before the loader marker sector')
    g = gate(out2, 'img')
    check(g.returncode == 0, 'gate passes with the loader: ' + g.stdout)
    faulted('B12 HAND', lambda o: patch(o, 'img-bank0.bin', 0x79, b'\x01') or
            patch(o, 'img-bank0-unmarked.bin', 0x79, b'\x01'), out2)
    common2, banks2 = fwpkg.image_from_build(out2, 'release', lay)
    check([b[0] for b in banks2] == [1, 2, 7], 'fwpkg leaves the loader bank out of the image')
    r = fwpkg_cli('pack', os.path.join(d, 'img-ldr.slmp'), '--banks', out2)
    check(r.returncode == 0 and fwpkg.parse(open(os.path.join(d, 'img-ldr.slmp'), 'rb').read(), lay)['image']['id']
          == h['id'], 'fwpkg pack with the loader bank present: same image id: ' + r.stderr[-200:])

    # 4. refusals, nothing written
    def refused(tag, chunks, extra=(), want='', layout='l1b'):
        r, o = pack(d, 'r-' + tag, chunks, extra, layout)
        check(r.returncode != 0 and want in r.stderr and not os.path.exists(o),
              'packer refuses %s: %s' % (tag, r.stderr.strip()[-160:]))
    refused('hicode-at-0x8000', {**LINK, 0x8000: b'\x01'}, want='main area ends')
    refused('bank1-low', {**LINK, 0x17000: b'\x01'}, want='a code area lies')
    refused('bank9', {**LINK, 0x98000: b'\x01'}, want='no bank of layout L1b')
    bad = bytearray(loader)
    bad[0x7000] = 0xFF
    open(os.path.join(d, 'nomark.bin'), 'wb').write(bad)
    refused('loader-no-marker', LINK, ['--loader', os.path.join(d, 'nomark.bin')], want='boot marker')
    bad = bytearray(loader)
    bad[0x7A] = 0x22
    open(os.path.join(d, 'hand.bin'), 'wb').write(bad)
    refused('loader-hand', LINK, ['--loader', os.path.join(d, 'hand.bin')], want='hand-over bytes')
    refused('loader-l0', {0x0000: bytes(main_area)}, ['--loader', lp], want='--loader belongs', layout='l0')

    # 4b. code bank 7 (layout L1b only) in flash bank 8: every bank of the live slot, eight header rows
    full = {**LINK, **{0x38000 + k * BANK: made_up(20 + k, 0x40) for k in range(4)}}
    full[0x88000] = made_up(31, 0x120)
    r, out8 = pack(d, 'b8', full)
    check(r.returncode == 0, 'l1b pack with code bank 7: ' + r.stderr)
    b8, h8 = rd(out8, 'b8', 8), fwpkg.parse_header(rd(out8, 'b8', 1), 0x7000)
    check(b8[0x8000:0x8120] == full[0x88000] and b8[:0x7000] == rd(out8, 'b8', 1)[:0x7000], 'bank 8 file: code + common copy')
    check([x['bank'] for x in h8['rows']] == [1, 2, 3, 4, 5, 6, 7, 8], 'eight header rows %s' % h8['rows'])
    m8 = json.load(open(os.path.join(out8, 'manifest.json')))
    check(m8['bank8']['file'] == 'b8-bank8.bin', 'manifest bank8')
    g = gate(out8, 'b8')
    check(g.returncode == 0, 'gate passes the bank 8 outputs: ' + g.stdout)

    # 5. a base readback: both key places blank in the 1 MB image
    base = bytearray(made_up(17, 0x100000))
    bp = os.path.join(d, 'base.bin')
    open(bp, 'wb').write(base)
    r, out3 = pack(d, 'b', LINK, ['--base', bp])
    check(r.returncode == 0, 'l1b pack on a base: ' + r.stderr)
    img = open(os.path.join(out3, 'b-1mb.bin'), 'rb').read()
    check(img[0x5F000:0x60000] == b'\xff' * SECTOR and img[0xBF000:0xC0000] == b'\xff' * SECTOR,
          'both key places 0xFF in the 1 MB image')
    check(img[0x90000:0x91000] == bytes(base[0x90000:0x91000]), 'other base bytes kept')

# 6. the link gates' view of an l1b link (tools/gates/layout_view.py): HICODE and code bank N back on their L0 addresses
sys.path.insert(0, os.path.join(ROOT, 'tools', 'gates'))
import layout_view  # noqa: E402
check([layout_view.logical(x, 'l1b') for x in (0x0080, 0x6FFF, 0x18000, 0x1FDFF, 0x28000, 0x7FDFF)] ==
      [0x0080, 0x6FFF, 0x8000, 0xFDFF, 0x18000, 0x6FDFF], 'layout_view.logical l1b')
check(layout_view.logical(0x28000, 'l0') == 0x28000, 'layout_view.logical l0 unchanged')
try:
    layout_view.logical(0x17000, 'l1b')
    check(False, 'layout_view refuses a byte in the low half of the home bank')
except SystemExit:
    pass

print('%s: test_pack_l1b (%d failures)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
