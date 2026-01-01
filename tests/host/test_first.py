#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""test_first.py SDCC_BIN - the first image (spec/first.md): it builds for each board, and its checks see faults

  * make first for the RL6492 board and for the RL6432 board: bank 0, sector order, EDID, peek table
  * tools/gates/gate_first.py stops on a made-up write in each way the image could go wrong
  * tools/first_pack.py refuses a link that is not a first image
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import board_spec  # noqa: E402
import first_edid  # noqa: E402
import first_pack  # noqa: E402

GATE = os.path.join(ROOT, 'tools', 'gates', 'gate_first.py')
BANK = 0x10000
SECTOR = 0x1000
BOARDS = (('pcb800869', 'rl6492', 0x7000), ('rtd2556t_97', 'rl6432', 0x0000))
fails = 0


def check(ok, what):
    global fails
    print('%s %s' % ('PASS' if ok else 'FAIL', what))
    fails += not ok


def build(sdcc_bin, board, out):
    env = {k: v for k, v in os.environ.items() if k not in ('MAKEFLAGS', 'MFLAGS', 'MAKELEVEL', 'SILMA_BOARD')}
    r = subprocess.run(['make', '-s', '--no-print-directory', '-C', ROOT, 'first', 'BOARD=' + board, 'FIRST_B=' + out,
                        'SDCC_BIN=' + sdcc_bin], capture_output=True, text=True, env=env)
    return r.returncode, r.stdout + r.stderr


def look(board, chip, last, out):
    img = open(os.path.join(out, 'first-bank0.bin'), 'rb').read()
    man = json.load(open(os.path.join(out, 'manifest.json')))
    order = [int(ln.split('\t')[0], 16) for ln in open(os.path.join(out, 'first-sectors.tsv')) if ln[0] != '#']
    check(len(img) == BANK and img[0] == 0x02, '%s: one bank with a jump at the reset vector' % board)
    check(sorted(order) == list(range(0, BANK, SECTOR)) and order[-1] == last,
          '%s: 16 sectors, 0x%04X last' % (board, order[-1]))
    mark = b'\x55\xAA' if chip == 'rl6492' else b'\xFF\xFF'
    check(img[0x7000:0x7002] == mark and img[0x7002:] == b'\xFF' * (BANK - 0x7002), '%s: %s at 0x7000, the rest '
          'erased' % (board, mark.hex()))
    check(man['chip'] == chip and man['board'] == board, '%s: the manifest names chip and board' % board)
    want = first_edid.make(first_edid.base(os.path.join(ROOT, first_edid.BASE)))
    check(want in img and not any(sum(want[i:i + 128]) & 0xFF for i in (0, 128)), '%s: the EDID is in the image, '
          'checksums good' % board)


def gate(out, chip):
    r = subprocess.run([sys.executable, GATE, out, chip], capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def fault(tmp, src, chip, what, module, code, expect):
    """the gate on a copy of the build with CODE put at the start of a function of one module"""
    d = os.path.join(tmp, 'fault')
    shutil.rmtree(d, ignore_errors=True)
    shutil.copytree(src, d)
    p = os.path.join(d, 'obj', module + '.asm')
    text = open(p).read()
    new = re.sub(r'^(_\w+:\n)', lambda m: m.group(1) + code, text, count=0, flags=re.M)
    check(new != text, '%s: the fault is in' % what)
    open(p, 'w').write(new)
    rc, log = gate(d, chip)
    check(rc == 1 and expect in log, 'the gate stops on %s%s' % (what, '' if expect in log else ': ' + log[-300:]))


def movx(addr, value):
    return '\tmov\tdptr,#0x%04x\n\tmov\ta,#0x%02x\n\tmovx\t@dptr,a\n' % (addr, value)


def gate_faults(tmp, src):
    m = 'loader_first_main'
    for what, code, expect in (
            ('a pin register', movx(0x1031, 0x01), '0x1031-0x1031 is in no row'),
            ('a pin latch', movx(0xFE21, 0x01), '0xFE21-0xFE21 is in no row'),
            ('a flash command', movx(0xFF60, 0x01), '0xFF60-0xFF60 is in no row'),
            ('the channel of the programming slave', movx(0xFFE0, 0x00), '0xFFE0-0xFFE0 is in no row'),
            ('the programming slave switched off', movx(0xFF2E, 0x10), 'not a value of the row'),
            ('MOVX through R0', '\tmovx\t@r0,a\n', 'MOVX through R0 / R1'),
            ('a write to an address it cannot work out', '\tmov\tdpl,r2\n\tmov\tdph,r3\n\tmovx\t@dptr,a\n',
             'the address is not known'),
            ('a port bit', '\tclr\t0xb7\n', 'port 0xB7 written'),
            ('a port register', '\tmov\t0x90,#0x00\n', 'port 0x90 written')):
        fault(tmp, src, 'rl6432', what, m, code, expect)
    d = os.path.join(tmp, 'lib')
    shutil.copytree(src, d)
    p = os.path.join(d, 'first.map')
    text = open(p).read().replace('[ _divulong.rel ]', '[ _memcpy.rel ]')
    open(p, 'w').write(text)
    rc, log = gate(d, 'rl6432')
    check(rc == 1 and 'library module _memcpy' in log and 'LIB:_divulong' in log, 'the gate stops on another library '
          'module and on a row without a use')


def ihx(path, chunks):
    with open(path, 'w') as fh:
        for addr, data in chunks:
            for i in range(0, len(data), 16):
                part = data[i:i + 16]
                raw = bytes([len(part), (addr + i) >> 8, (addr + i) & 0xFF, 0]) + part
                fh.write(':%s%02X\n' % (raw.hex().upper(), -sum(raw) & 0xFF))
        fh.write(':00000001FF\n')


def id_fault(tmp, src):
    """an image compiled with another build id than the sources have now"""
    d = os.path.join(tmp, 'id')
    shutil.copytree(src, d)
    man = json.load(open(os.path.join(d, 'manifest.json')))
    for what, bid, bad in (('its own build id', man['build_id'], False),
                           ('another build id', '0x%08X' % (int(man['build_id'], 16) ^ 1), True)):
        r = subprocess.run([sys.executable, first_pack.__file__, d, 'rtd2556t_97', 'rl6432', bid], capture_output=True,
                           text=True)
        check((r.returncode != 0 and 'holds build id' in r.stderr) if bad else r.returncode == 0,
              'first_pack %s an image with %s' % ('refuses' if bad else 'takes', what))


def pack_faults(tmp):
    p = os.path.join(tmp, 'x.ihx')
    boot = board_spec.boot(ROOT, 'rl6432')
    jump = (0, b'\x02\x00\x80')
    for what, chunks, bad in (('a plain link', [jump, (0x80, b'\x80\xFE')], False),
                              ('a byte at 0x7000', [jump, (0x7000, b'\x00')], True),
                              ('no jump at the reset vector', [(0x80, b'\x80\xFE')], True)):
        ihx(p, chunks)
        try:
            first_pack.pack(p, boot)
            refused = False
        except SystemExit:
            refused = True
        check(refused == bad, 'first_pack %s %s' % ('refuses' if bad else 'takes', what))


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    tmp = tempfile.mkdtemp(prefix='test_first_')
    try:
        for board, chip, last in BOARDS:
            out = os.path.join(tmp, board)
            rc, log = build(sys.argv[1], board, out)
            check(rc == 0, 'make first BOARD=%s (rc %d)%s' % (board, rc, '' if rc == 0 else ': ' + log[-600:]))
            if rc == 0:
                look(board, chip, last, out)
        if not fails:
            gate_faults(tmp, os.path.join(tmp, 'rtd2556t_97'))
            id_fault(tmp, os.path.join(tmp, 'rtd2556t_97'))
        pack_faults(tmp)
        r = subprocess.run(['make', '-s', '-C', ROOT, 'BOARD=rtd2556t_97'], capture_output=True, text=True)
        check(r.returncode != 0 and 'a first image only' in r.stderr, 'a full image for the board without its files is refused')
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    main()
    print('%s: test_first (%d failures)' % ('FAIL' if fails else 'PASS', fails))
    sys.exit(1 if fails else 0)
