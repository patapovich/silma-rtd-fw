#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: tools/trial_board.py (docs/porting-guide.md, "The trial image") on a made-up trial image of rtd2556t_97, and
the board's trial table:
  * the files of a first image come out: every sector of the code banks but the free ones, sector 0 last, sums that fit
  * a stand-in or a skipped gate without a row, a byte in a free sector or above the banks, another build id, another
    board's EDID, a changed image and a board without the table are refused, and nothing is written
  * layout l1b: every range the image and its updates write, the image header and sector 0 last, the package with it
  * the committed EDID table of the full firmware is the generated one and is no other image's
"""
import hashlib
import json
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [os.path.join(ROOT, 'tools')]
import edid_values  # noqa: E402
import first_edid  # noqa: E402
import target  # noqa: E402
import trial_board  # noqa: E402

BOARD, BUILD = 'rtd2556t_97', 0x12345678
EDID_AT, BUILD_AT = 0x2000, 0x2200
FREE = (0x2F000, 0x5F000)
MAY = trial_board.table(os.path.join(ROOT, 'spec', 'chip', target.chip_of(ROOT, BOARD), 'trial.tsv'))
BASE = first_edid.base(os.path.join(ROOT, first_edid.BASE))
OWN = first_edid.own(target.load(ROOT, BOARD))
MEM = first_edid.own(target.load(ROOT, BOARD), 1)      # an image that uses the frame memory: with the interlaced formats and 70 to 75 Hz
fails = 0


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


def run(change=None, edid=OWN, chunks=(), late=b'', pkg=None):
    """-> (exit status, messages, {file name: bytes}); change(trial.json) edits the record, late is written after the sums"""
    img = bytearray(b'\xff' * 0x100000)
    img[:3] = b'\x02\x01\x00'
    img[EDID_AT:EDID_AT + len(edid)] = edid
    img[BUILD_AT:BUILD_AT + 4] = BUILD.to_bytes(4, 'big')
    img[0x18000:0x18010] = bytes(range(16))
    for at, data in chunks:
        img[at:at + len(data)] = data
    info = {'name': 'x', 'board': BOARD, 'panel': '097l1jy12a', 'chip': 'rl6432', 'build_id': '0x%08X' % BUILD, 'variant': {'debug': '0'},
            'emulator': {'file': 'x-emulator.bin', 'sha256': hashlib.sha256(img).hexdigest()},
            'stand_ins': sorted(MAY['stand-in']), 'gates_skipped': {'chipcompile': 'why; on a board: no harm'},
            'extras': {'silma.noi': {}}, 'licences': {}}
    if change:
        change(info)
    with tempfile.TemporaryDirectory() as d:
        src, out = os.path.join(d, 'trial'), os.path.join(d, 'out')
        os.mkdir(src)
        with open(os.path.join(src, 'x-emulator.bin'), 'wb') as fh:
            fh.write(bytes(img) + late)
        if pkg is not None:
            with open(os.path.join(src, 'x.slmp'), 'wb') as fh:
                fh.write(pkg)
        with open(os.path.join(src, 'trial.json'), 'w') as fh:
            json.dump(info, fh)
        with open(os.path.join(src, 'silma.noi'), 'w') as fh:
            fh.write('DEF _board_edid 0x%X\nDEF _silma_build_id 0x%X\n' % (EDID_AT, BUILD_AT))
        r = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'trial_board.py'), src, out], capture_output=True, text=True)
        files = {}
        for n in os.listdir(out) if os.path.isdir(out) else ():
            with open(os.path.join(out, n), 'rb') as fh:
                files[n] = fh.read()
        return r.returncode, r.stderr, files


rc, err, files = run()
check(rc == 0, 'an allowed trial image: ' + err)
if rc == 0:
    man = json.loads(files['manifest.json'])
    flash = files['first-bank0.bin'] + files['first-banks.bin']
    rows = [ln.split('\t') for ln in files['first-sectors.tsv'].decode().splitlines() if not ln.startswith('#')]
    at = [int(r[0], 16) for r in rows]
    check(len(flash) == 0x80000 and sorted(at + list(FREE)) == list(range(0, 0x80000, 0x1000)) and at[-1] == 0,
          'every sector but the free ones, sector 0 last')
    check(all(int(r[1], 16) == 0x1000 and hashlib.sha256(flash[a:a + 0x1000]).hexdigest() == r[2] for a, r in zip(at, rows)), 'sector sums')
    check(man['trial'] is True and man['chip'] == 'rl6432' and man['panel'] == '097l1jy12a' and man['build_id'] == '0x%08X' % BUILD and man['boot_marker'] is None and
          man['bank0']['sha256'] == hashlib.sha256(files['first-bank0.bin']).hexdigest() and
          man['banks']['sha256'] == hashlib.sha256(files['first-banks.bin']).hexdigest(), 'manifest.json: %r' % man)
    check(bytes.fromhex(files['edid.hex'].decode()) == OWN and 'first.noi' in files, 'edid.hex and the symbols')

PKG = b'a package'
L1B = {'layout': 'l1b', 'home_bank': 1, 'slmp_id': '00000001', 'loader_sha256': '0' * 64,
       'package': {'file': 'x.slmp', 'sha256': hashlib.sha256(PKG).hexdigest(), 'bytes': len(PKG)}}
UP = 0x10000                    # layout l1b: the linked main area lies behind the loader


def run_l1b(late=(), pkg=PKG):
    at = [(UP + EDID_AT, OWN), (UP + BUILD_AT, BUILD.to_bytes(4, 'big')), (0x17000, b'header'), (0x88000, b'\x01'),
          (EDID_AT, b'\xff' * len(OWN)), (BUILD_AT, b'\xff' * 4)]
    return run(change=lambda i: i.update(L1B), chunks=at + list(late), pkg=pkg)


rc, err, files = run_l1b()
check(rc == 0, 'an allowed trial image of layout l1b: ' + err)
if rc == 0:
    man = json.loads(files['manifest.json'])
    at = [int(ln.split('\t')[0], 16) for ln in files['first-sectors.tsv'].decode().splitlines() if not ln.startswith('#')]
    check(sorted(at) == list(range(0, 0xBB000, 0x1000)) + list(range(0xC0000, 0xFE000, 0x1000)) and at[-2:] == [0x17000, 0],
          'layout l1b: loader, live slot, staging and log, not the settings and the factory data; the header and then sector 0 last')
    check(files['first.slmp'] == PKG and man['layout'] == 'l1b' and man['package']['file'] == 'first.slmp' and
          len(files['first-banks.bin']) == 0xEE000, 'layout l1b: the package goes with it: %r' % man)
for what, word, kw in (('a byte above the live slot', 'above the code banks', dict(late=[(0x90000, b'\x00')])),
                       ('another package', 'package', dict(pkg=b'another'))):
    rc, err, files = run_l1b(**kw)
    check(rc != 0 and word in err and not files, 'layout l1b, %s: refused with %r, nothing written: %s %s' % (what, word, err, sorted(files)))

for what, word, kw in (
        ('a stand-in without a row', 'build/board/pcb800869/edid_bytes.c', dict(change=lambda i: i['stand_ins'].append('build/board/pcb800869/edid_bytes.c'))),
        ('a skipped gate without a word on boards', 'neverwrite', dict(change=lambda i: i['gates_skipped'].update(neverwrite='why'))),
        ('a byte in a free sector', 'free sector 0x2F000', dict(chunks=[(0x2FFFF, b'\x00')])),
        ('a byte above the code banks', 'above the code banks', dict(chunks=[(0x80000, b'\x00')])),
        ('no jump at the reset vector', 'reset vector', dict(chunks=[(0, b'\x00')])),
        ('another build id', 'build id', dict(change=lambda i: i.update(build_id='0x12345679'))),
        ('a build without an id', 'build id', dict(change=lambda i: i.update(build_id='0x00000000'), chunks=[(BUILD_AT, bytes(4))])),
        ('the EDID of the first board', 'EDID', dict(edid=BASE)),
        ('the EDID of an image with the frame memory', 'EDID', dict(edid=MEM)),
        ('an image with the frame memory and the EDID of one without', 'EDID', dict(change=lambda i: i['variant'].update(mem='1'))),
        ('the EDID of a first image', 'EDID', dict(edid=first_edid.make(BASE))),
        ('an image changed after it was packed', 'trial.json', dict(late=b'\x00')),
        ('a chip with a boot marker', 'boot marker', dict(change=lambda i: i.update(chip='rl6492')))):
    rc, err, files = run(**kw)
    check(rc != 0 and word in err and not files, '%s: refused with %r, nothing written: %s %s' % (what, word, err, sorted(files)))

check({int(x, 16) for x in MAY['free']} == set(FREE), 'the free sectors of the chip')
try:
    trial_board.table(os.path.join(ROOT, 'spec', 'chip', 'rl6492', 'trial.tsv'))
    check(False, 'a chip without a trial table is refused')
except SystemExit as e:
    check('nobody has said' in str(e), 'a chip without a trial table: refused with a reason: %s' % e)
rc, err, files = run(change=lambda i: i['variant'].update(mem='1'), edid=MEM)
check(rc == 0, 'an image with the frame memory: ' + err)
r = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'first_edid.py'), '--full', '--check'], capture_output=True, text=True)
check(r.returncode == 0, 'the EDID table of the full firmware: ' + r.stderr)
ids = [e[8:12] for e in (OWN, BASE, first_edid.make(BASE))]
check(len(set(ids)) == 3 and all(sum(e[i:i + 128]) & 0xFF == 0 for i in (0, 128) for e in (OWN, MEM)), 'an EDID of its own, good sums')


def vics(e):
    """the formats of the video data block, the first block of the extension"""
    return list(e[133:133 + (e[132] & 0x1F)]) if e[132] >> 5 == 2 else []


FAST = {0x23: 0x8C, 0x24: 0xC7}         # established timings of 70 to 75 Hz (VESA-EEDID bits; spec/video/dmt_timings.tsv)
fast = [i for i in range(127) if MEM[i] != OWN[i]]
check(fast == [0x23, 0x24, 0x30, 0x31, 0x60] and all(MEM[i] == OWN[i] | b for i, b in FAST.items()) and MEM[0x30:0x32] == bytes((0x71, 0x4F)) and
      (OWN[0x60], MEM[0x60]) == (65, 76), 'the frame memory adds the timings of 70 to 75 Hz to the base block and nothing else: %s' % fast)
check(vics(MEM) == vics(OWN) + [5, 20, 6, 7, 21, 22] and not {5, 6, 7, 20, 21, 22} & set(vics(OWN)),
      'the frame memory adds the six interlaced formats to the video data block: %s, %s' % (vics(OWN), vics(MEM)))


def table_of(monitors, rows='product\tmonitor\tCHOICE\t-\nname\tmonitor\tCHOICE\t-\nhdmi_options\tmonitor\tCHOICE\t-\nhdmi_max_tmds_5mhz\tmonitor\tCHOICE\t-\nweek\t0\tCHOICE\t-\n'):
    """what tools/edid_values.py says to a list and the product codes of the boards: the rows of the board `own` or the refusal"""
    with tempfile.TemporaryDirectory() as d:
        os.makedirs(os.path.join(d, 'spec'))
        for path, text in ((edid_values.SPEC, 'path\tvalue\tsource\tmeaning\n' + rows), (edid_values.MONITORS, 'board\tproduct\tname\tmax_tmds_5mhz\thdmi_options\twhy\n' + monitors)):
            with open(os.path.join(d, path), 'w', encoding='utf-8') as f:
                f.write(text)
        try:
            return edid_values.board_rows(d, 'own')
        except SystemExit as e:
            return str(e)


OWN_ROW, OTHER = 'own\t2\tMine\t50\t0x10\t-\n', 'other\t1\tTheirs\t45\t0x00\t-\n'
check(table_of(OTHER + OWN_ROW) == {'product': '2', 'name': 'str:Mine', 'hdmi_options': '0x10', 'hdmi_max_tmds_5mhz': '50', 'week': '0'}, 'its own product code, name and TMDS limit in the list')
for b, own in edid_values.monitors(ROOT).items():      # a depth the receiver refuses must not be offered (design:hdmi-deep)
    with open(os.path.join(ROOT, 'chip', target.chip_of(ROOT, b), 'chip_cfg.h'), encoding='utf-8') as fh:
        deep = '#define CHIP_RX_DEEP 1\n' in fh.read()
    check(int(own['hdmi_options'], 0) == (0x30 if deep else 0), '%s offers 30 and 36 bits a pixel exactly when its chip takes them' % b)
for what, word, args in (
        ('a board without a row', 'no row for the board own', (OTHER,)),
        ('a product code twice', 'twice', (OWN_ROW + OTHER.replace('\t1\t', '\t0x2\t'),)),
        ('a board twice', 'twice', (OWN_ROW + OWN_ROW.replace('\t2\t', '\t3\t'),)),
        ('a list with a product code of its own', 'say monitor', (OWN_ROW, 'product\t1\tCHOICE\t-\nname\tmonitor\tCHOICE\t-\nhdmi_options\tmonitor\tCHOICE\t-\nhdmi_max_tmds_5mhz\tmonitor\tCHOICE\t-\n')),
        ('another row that says monitor', 'say monitor', (OWN_ROW, 'product\tmonitor\tCHOICE\t-\nname\tmonitor\tCHOICE\t-\nhdmi_options\tmonitor\tCHOICE\t-\nhdmi_max_tmds_5mhz\tmonitor\tCHOICE\t-\nweek\tmonitor\tCHOICE\t-\n')),
        ('a row twice', 'duplicate', (OWN_ROW, 'product\tmonitor\tCHOICE\t-\n' * 2))):
    got = table_of(*args)
    check(isinstance(got, str) and word in got, 'EDID table, %s: refused with %r: %s' % (what, word, got))
print('%s: test_trial_board (%d failures)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
