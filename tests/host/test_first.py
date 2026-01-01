#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""test_first.py SDCC_BIN - the first image (spec/first.md): it builds for each board, and its checks see faults

  * make first for the RL6492 board and for the RL6432 board: bank 0, sector order, EDID, peek table
  * tools/gates/gate_first.py stops on a made-up write in each way the image could go wrong
  * tools/first_pack.py refuses a link that is not a first image
  * make first CORE=1: the core image, its copies in the banks 1 to 7, and only for a board with a first image only
  * make first LOOK=1: the panel look: its own table, no native write, no way to light the backlight, off before anything else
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


def build(sdcc_bin, board, out, *more):
    env = {k: v for k, v in os.environ.items() if k not in ('MAKEFLAGS', 'MFLAGS', 'MAKELEVEL', 'SILMA_BOARD')}
    r = subprocess.run(['make', '-s', '--no-print-directory', '-C', ROOT, 'first', 'BOARD=' + board, 'FIRST_B=' + out,
                        'SDCC_BIN=' + sdcc_bin] + list(more), capture_output=True, text=True, env=env)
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


def gate(out, chip, *tables):
    r = subprocess.run([sys.executable, GATE, out, chip] + list(tables), capture_output=True, text=True)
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


def hot_plug(src):
    """the level of the hot plug pin comes before its function, so the pin starts at it, and both after the EDID"""
    asm = open(os.path.join(src, 'obj', 'loader_first_main.asm')).read()
    at = [asm.find(x) for x in ('lcall\t_first_ddc_init', '#0xfe23', '#0x1033')]
    check(-1 not in at and at == sorted(at) and asm.count('#0xfe23') == asm.count('#0x1033') == 1,
          'the hot plug pin: after the EDID, the level first')


def core(tmp, sdcc_bin):
    """the core image: banks, marks and sums, what its extra table allows, and where its variables end"""
    out = os.path.join(tmp, 'core')
    rc, log = build(sdcc_bin, 'rtd2556t_97', out, 'CORE=1')
    check(rc == 0, 'make first CORE=1 (rc %d)%s' % (rc, '' if rc == 0 else ': ' + log[-600:]))
    if rc:
        return
    img = open(os.path.join(out, 'first-bank0.bin'), 'rb').read() + open(os.path.join(out, 'first-banks.bin'), 'rb').read()
    man = json.load(open(os.path.join(out, 'manifest.json')))
    rows = [ln.split('\t') for ln in open(os.path.join(out, 'first-sectors.tsv')) if ln[0] != '#']
    order = [int(r[0], 16) for r in rows]
    n = first_pack.COPY_END
    copies = [b * BANK + s for b in range(1, first_pack.BANKS) for s in range(0, n, SECTOR)]
    check(len(img) == first_pack.BANKS * BANK and sorted(order) == sorted(copies + list(range(0, BANK, SECTOR))) and order[-1] == 0,
          'core: %d sectors, sector 0 last' % len(order))
    check(all(first_pack.sha(img[a:a + SECTOR]) == r[2].strip() for a, r in zip(order, rows)), 'core: the sums of the sectors')
    at = first_pack.symbol(os.path.join(out, 'first.noi'), '_first_bank_mark')
    one = [img[b * BANK:b * BANK + n] for b in range(first_pack.BANKS)]
    check(all(c[at:at + 2] == bytes([0xB0 + b, 0x4F - b]) and c[:at] + c[at + 2:] == one[0][:at] + one[0][at + 2:]
              for b, c in enumerate(one)), 'core: each bank is bank 0 with its own mark')
    check({sum(c) & 0xFFFF for c in one} == {int(man['code_sum'], 16)}, 'core: every bank has the sum of the manifest')
    text = open(os.path.join(ROOT, 'loader', 'first_core.c')).read()
    nums = {k: int(v, 16) for k, v in re.findall(r'^#define (FC_\w+)\s+(0x[0-9A-F]+|\d+)u', text, re.M) if v.startswith('0x')}
    check(nums['FC_CODE_PAGES'] << 8 == n and re.search(r'^#define FC_BANKS\s+%du' % first_pack.BANKS, text, re.M) is not None,
          'core: the firmware and the packer agree on the copies')
    m = re.search(r'^XSEG\s+([0-9A-F]+)\s+([0-9A-F]+) =', open(os.path.join(out, 'first.map')).read(), re.M)
    top = int(m.group(1), 16) + int(m.group(2), 16)
    check(top <= nums['FC_PAGE_FIRST'] << 8, 'core: the variables end at 0x%04X, below the pages it tries' % top)
    tables = [os.path.join(ROOT, 'spec', 'first', t) for t in ('writes.tsv', 'writes_core.tsv')]
    rc, log = gate(out, 'rl6432', *tables)
    check(rc == 0, 'core: the gate passes with both tables')
    rc, log = gate(out, 'rl6432')
    check(rc == 1 and all(x in log for x in ('MOVX through R0 / R1', '0x01E5-0x01E5 is in no row', '0xFF6C-0xFF6C is in no row')),
          'core: the gate stops without the second table')
    asm = open(os.path.join(out, 'obj', 'loader_first_core.asm')).read().split('_fc_ram_page:')[1].split(';	genEndFunction')[0]
    calls = re.findall(r'\blcall\s+(_fc_\w+)', asm)
    check((calls.count('_fc_rd'), calls.count('_fc_wr')) == (6, 2), 'core: SDCC kept every read of the XRAM test')
    rc, log = build(sdcc_bin, 'pcb800869', os.path.join(tmp, 'no'), 'CORE=1')
    check(rc != 0 and 'a first image only' in log, 'core: refused for a board with full images')


def panel_look(tmp, sdcc_bin):
    """the panel look: what it may write is in its own table, and neither the backlight nor a DPCD write is"""
    out = os.path.join(tmp, 'look')
    rc, log = build(sdcc_bin, 'rtd2556t_97', out, 'LOOK=1')
    check(rc == 0, 'make first LOOK=1 (rc %d)%s' % (rc, '' if rc == 0 else ': ' + log[-600:]))
    if rc:
        return
    man = json.load(open(os.path.join(out, 'manifest.json')))
    check(man.get('look') is True and man['name'] == 'first-look-rtd2556t_97', 'look: the manifest says so')
    tables = [os.path.join(ROOT, 'spec', 'first', t) for t in ('writes.tsv', 'writes_core.tsv', 'writes_look.tsv')]
    rc, log = gate(out, 'rl6432', *tables)
    check(rc == 0, 'look: the gate passes with the three tables')
    rc, log = gate(out, 'rl6432', *tables[:2])
    check(rc == 1 and all(x in log for x in ('0xFE12', '0xFE14', '0x9DA4')), 'look: the gate stops without its table')
    for name, addr, old, new in (('the backlight on', '#0xfe14', '#0x01', '#0x00'), ('a native write', '#0x9da4', '#0x90', '#0x80')):
        d = os.path.join(tmp, 'look-fault')
        shutil.copytree(out, d)
        hit = 0
        for f in ('loader_first_look.asm', 'loader_first_main.asm', 'loader_first_core.asm'):
            p = os.path.join(d, 'obj', f)
            text, n = re.subn(r'(mov\tdptr,%s\n(?:;[^\n]*\n)*\tmov\ta,)%s' % (addr, old), r'\g<1>' + new, open(p).read())
            open(p, 'w').write(text)
            hit += n
        rc, log = gate(d, 'rl6432', *tables)
        check(hit > 0 and rc == 1 and addr[1:].upper().replace('0XF', '0xF').replace('0X9', '0x9') in log, 'look: the gate stops on %s' % name)
        shutil.rmtree(d)
    m = re.search(r'^XSEG\s+([0-9A-F]+)\s+([0-9A-F]+) =', open(os.path.join(out, 'first.map')).read(), re.M)
    check(int(m.group(1), 16) + int(m.group(2), 16) <= 0xF400, 'look: the variables end below the pages the XRAM test tries')
    asm = open(os.path.join(out, 'obj', 'loader_first_main.asm')).read().split('_silma_main:')[1]
    calls = re.findall(r'\blcall\s+(\w+)', asm)
    check('_first_look_off' in calls and calls.index('_first_look_off') < calls.index('_status_init'),
          'look: backlight and supply off before the status')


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
            hot_plug(os.path.join(tmp, 'rtd2556t_97'))
            id_fault(tmp, os.path.join(tmp, 'rtd2556t_97'))
        pack_faults(tmp)
        core(tmp, sys.argv[1])
        panel_look(tmp, sys.argv[1])
        r = subprocess.run(['make', '-s', '-C', ROOT, 'BOARD=rtd2556t_97'], capture_output=True, text=True)
        check(r.returncode != 0 and 'a first image only' in r.stderr, 'a full image for the board without its files is refused')
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    main()
    print('%s: test_first (%d failures)' % ('FAIL' if fails else 'PASS', fails))
    sys.exit(1 if fails else 0)
