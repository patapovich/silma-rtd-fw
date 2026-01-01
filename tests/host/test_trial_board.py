#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: tools/trial_board.py (docs/porting-guide.md, "The trial image") on a made-up trial image of rtd2556t_97, and
the board's trial table:
  * the files of a first image come out: every sector of the code banks but the free ones, sector 0 last, sums that fit
  * a stand-in or a skipped gate without a row, a byte in a free sector or above the banks, another build id, another
    board's EDID, a changed image and a board without the table are refused, and nothing is written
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
import first_edid  # noqa: E402
import trial_board  # noqa: E402

BOARD, BUILD = 'rtd2556t_97', 0x12345678
EDID_AT, BUILD_AT = 0x2000, 0x2200
FREE = (0x2F000, 0x5F000)
MAY = trial_board.table(os.path.join(ROOT, 'spec', 'board', BOARD + '_trial.tsv'))
BASE = first_edid.base(os.path.join(ROOT, first_edid.BASE))
OWN = first_edid.make(BASE, *first_edid.FULL[BOARD])
fails = 0


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


def run(change=None, edid=OWN, chunks=(), late=b''):
    """-> (exit status, messages, {file name: bytes}); change(trial.json) edits the record, late is written after the sums"""
    img = bytearray(b'\xff' * 0x100000)
    img[:3] = b'\x02\x01\x00'
    img[EDID_AT:EDID_AT + len(edid)] = edid
    img[BUILD_AT:BUILD_AT + 4] = BUILD.to_bytes(4, 'big')
    img[0x18000:0x18010] = bytes(range(16))
    for at, data in chunks:
        img[at:at + len(data)] = data
    info = {'name': 'x', 'board': BOARD, 'chip': 'rl6432', 'build_id': '0x%08X' % BUILD, 'variant': {'debug': '0'},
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
    check(man['trial'] is True and man['chip'] == 'rl6432' and man['build_id'] == '0x%08X' % BUILD and man['boot_marker'] is None and
          man['bank0']['sha256'] == hashlib.sha256(files['first-bank0.bin']).hexdigest() and
          man['banks']['sha256'] == hashlib.sha256(files['first-banks.bin']).hexdigest(), 'manifest.json: %r' % man)
    check(bytes.fromhex(files['edid.hex'].decode()) == OWN and 'first.noi' in files, 'edid.hex and the symbols')

for what, word, kw in (
        ('a stand-in without a row', 'board/pcb800869/edid_bytes.c', dict(change=lambda i: i['stand_ins'].append('board/pcb800869/edid_bytes.c'))),
        ('a skipped gate without a word on boards', 'neverwrite', dict(change=lambda i: i['gates_skipped'].update(neverwrite='why'))),
        ('a byte in a free sector', 'free sector 0x2F000', dict(chunks=[(0x2FFFF, b'\x00')])),
        ('a byte above the code banks', 'above the code banks', dict(chunks=[(0x80000, b'\x00')])),
        ('no jump at the reset vector', 'reset vector', dict(chunks=[(0, b'\x00')])),
        ('another build id', 'build id', dict(change=lambda i: i.update(build_id='0x12345679'))),
        ('a build without an id', 'build id', dict(change=lambda i: i.update(build_id='0x00000000'), chunks=[(BUILD_AT, bytes(4))])),
        ('the EDID of the first board', 'EDID', dict(edid=BASE)),
        ('the EDID of a first image', 'EDID', dict(edid=first_edid.make(BASE))),
        ('an image changed after it was packed', 'trial.json', dict(late=b'\x00')),
        ('a chip with a boot marker', 'boot marker', dict(change=lambda i: i.update(chip='rl6492'))),
        ('a board without a trial table', 'nobody has said', dict(change=lambda i: i.update(board='pcb800869')))):
    rc, err, files = run(**kw)
    check(rc != 0 and word in err and not files, '%s: refused with %r, nothing written: %s %s' % (what, word, err, sorted(files)))

check({int(x, 16) for x in MAY['free']} == set(FREE), 'the free sectors of the board')
r = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'first_edid.py'), '--full', '--check'], capture_output=True, text=True)
check(r.returncode == 0, 'the EDID table of the full firmware: ' + r.stderr)
ids = [e[8:12] for e in (OWN, BASE, first_edid.make(BASE))]
check(len(set(ids)) == 3 and all(sum(OWN[i:i + 128]) & 0xFF == 0 for i in (0, 128)), 'an EDID of its own, good sums')
print('%s: test_trial_board (%d failures)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
