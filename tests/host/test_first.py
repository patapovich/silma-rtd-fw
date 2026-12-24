#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""test_first.py SDCC_BIN - the first image (spec/first.md): it builds for each board, and its checks see faults

  * make first for the RL6492 board and for the RL6432 board: bank 0, sector order, EDID, peek table
  * tools/gates/gate_first.py stops on a made-up write in each way the image could go wrong
  * tools/first_pack.py refuses a link that is not a first image
  * make first CORE=1: the core image, its copies in the banks 1 to 7, and only for a board with a first image only
  * make first LOOK=1: the panel look: its own table, no native write, no way to light the backlight, off before anything else
  * make first LINK=1: the link look: a table of its own, the only DPCD addresses it can write, no picture, no backlight
  * make first COLOUR=1: the colour look: timing and stream are those of spec/seq, no backlight, video ends before the display side
  * make first HOLD=1: the colour look that keeps white on for minutes
  * make first LIGHT=1: the only image with the backlight on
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
    tables = [os.path.join(ROOT, 'spec', 'first', t) for t in ('writes.tsv', 'writes_core.tsv', 'writes_ctest.tsv')]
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
    tables = [os.path.join(ROOT, 'spec', 'first', t) for t in ('writes.tsv', 'writes_core.tsv', 'writes_ctest.tsv', 'writes_look.tsv')]
    rc, log = gate(out, 'rl6432', *tables)
    check(rc == 0, 'look: the gate passes with its tables')
    rc, log = gate(out, 'rl6432', *tables[:-1])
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


DPCD_WRITES = {(6, 0), (1, 0), (1, 1), (1, 2), (1, 3), (1, 7), (1, 0x0A)}         # 600, 100, 101, 102-106, 103-106, 107, 10A


def link_look(tmp, sdcc_bin):
    """the link look: which DPCD bytes it can write, and no row for a picture or the backlight"""
    out = os.path.join(tmp, 'link')
    rc, log = build(sdcc_bin, 'rtd2556t_97', out, 'LINK=1')
    check(rc == 0, 'make first LINK=1 (rc %d)%s' % (rc, '' if rc == 0 else ': ' + log[-600:]))
    if rc:
        return
    man = json.load(open(os.path.join(out, 'manifest.json')))
    check(man.get('look') is True and man.get('link') is True and man['name'] == 'first-link-rtd2556t_97', 'link: the manifest says so')
    tables = [os.path.join(ROOT, 'spec', 'first', t) for t in ('writes.tsv', 'writes_core.tsv', 'writes_ctest.tsv', 'writes_look.tsv', 'writes_link.tsv')]
    rc, log = gate(out, 'rl6432', *tables)
    check(rc == 0, 'link: the gate passes with its tables')
    rc, log = gate(out, 'rl6432', *tables[:-1])
    check(rc == 1 and all(x in log for x in ('0x9DA4', '0x5500', '0x38DD')), 'link: the gate stops without its table')
    text = open(os.path.join(ROOT, 'loader', 'first_link.c')).read()
    body = text.split('void first_link_request(uint8_t rq)')[1].split('\n}\n')[0].split('EDPTX_AUX_CMD_CMD_NATIVE_WR')[1]
    at, high = set(), None
    for reg, v in re.findall(r'EDPTX_AUX_ADDR_([ML])_REG, (0x[0-9A-F]+)u', body):
        if reg == 'M':
            high = int(v, 16)
        else:
            at.add((high, int(v, 16)))
    check(at == DPCD_WRITES and text.count('CMD_NATIVE_WR') == 1, 'link: DPCD writes go to 100-107, 10A and 600 only')
    check('PAT_VIDEO' not in text and 'gpio_panel_bl' not in text, 'link: no picture, no backlight in its code')
    for f, addr, old, new in (('link', '0xfe14', None, None), ('look', '0xfe14', '0x01', '0x00'), ('link', '0x3883', '0x23', '0x32'),
                              ('link', '0x9da5', '0x01', '0x03')):
        d = os.path.join(tmp, 'link-fault')
        shutil.copytree(out, d)
        p = os.path.join(d, 'obj', 'loader_first_%s.asm' % f)
        src = open(p).read()
        if old is None:                          # the lane order goes to the backlight pin instead
            bad, n = re.subn(r'(mov\tdptr,#)0x3883(\n(?:;[^\n]*\n)*\tmov\ta,#0x23)', r'\g<1>0xfe14\2', src)
        else:
            bad, n = re.subn(r'(mov\tdptr,#%s\n(?:;[^\n]*\n)*\tmov\ta,#)%s' % (addr, old), r'\g<1>' + new, src)
        open(p, 'w').write(bad)
        rc, log = gate(d, 'rl6432', *tables)
        check(n > 0 and rc == 1 and '0x' + addr[2:].upper() in log, 'link: the gate stops on %s in first_%s' % (addr, f))
        shutil.rmtree(d)
    m = re.search(r'^XSEG\s+([0-9A-F]+)\s+([0-9A-F]+) =', open(os.path.join(out, 'first.map')).read(), re.M)
    check(int(m.group(1), 16) + int(m.group(2), 16) <= 0xF400, 'link: the variables end below the pages the XRAM test tries')
    asm = open(os.path.join(out, 'obj', 'loader_first_look.asm')).read().split('_first_look_off:')[1].split(';	genEndFunction')[0]
    order = [m.group(0) for m in re.finditer(r'#0xfe14|_first_link_off|#0xfe12', asm)]
    check(order == ['#0xfe14', '_first_link_off', '#0xfe12'], 'link: off in the order backlight, transmitter, supply')



def seq_rows(name, op):
    """target -> value of the rows of a sequence table with one op"""
    with open(os.path.join(ROOT, 'spec', 'seq', name)) as fh:
        rows = [ln.split('\t') for ln in fh if ln[0] != '#']
    return [(r[2], int(r[4], 16)) for r in rows if r[1] == op]


def colour_look(tmp, sdcc_bin):
    """the colour look: its numbers against the sequences of the other board, its writes, the order at the end"""
    out = os.path.join(tmp, 'colour')
    rc, log = build(sdcc_bin, 'rtd2556t_97', out, 'COLOUR=1')
    check(rc == 0, 'make first COLOUR=1 (rc %d)%s' % (rc, '' if rc == 0 else ': ' + log[-600:]))
    if rc:
        return
    man = json.load(open(os.path.join(out, 'manifest.json')))
    check(all(man.get(k) is True for k in ('look', 'link', 'colour')) and man['name'] == 'first-colour-rtd2556t_97', 'colour: the manifest says so')
    tables = [os.path.join(ROOT, 'spec', 'first', 'writes%s.tsv' % t) for t in ('', '_core', '_ctest', '_look', '_link', '_colour')]
    rc, log = gate(out, 'rl6432', *tables)
    check(rc == 0, 'colour: the gate passes with its tables')
    rc, log = gate(out, 'rl6432', *tables[:-1])
    check(rc == 1 and all(x in log for x in ('0x0028', '0x01BF', '0x9CB7')), 'colour: the gate stops without its table')
    src = open(os.path.join(out, 'obj', 'loader_first_colour.asm')).read()
    body = re.search(r'^_co_dtg:\n((?:\s*\.db[^\n]*\n)+)', src, re.M).group(1)
    got = [int(v, 16) for v in re.findall(r'#0x([0-9a-f]{2})', body)]
    got = list(zip(got[::2], got[1::2]))
    want = {int(re.search(r'\[(\w+)\]$', t).group(1), 16): v for t, v in seq_rows('display_freerun.tsv', 'PORT')}
    check(len(got) == len(want) and dict(got) == want and got[-1][0] == 1, 'colour: the display timing of the sequence, H total low last')
    rows = {}
    for ln in open(tables[5]):
        f = ln.split('\t')
        if f[0] == 'rl6432' and re.match(r'^[0-9A-F]{2}$', f[2]):
            rows[f[1]] = int(f[2], 16)
    check(src.count('#0x9cc9') >= 2 and src.index('#0x9cc9') < src.index('#0x9ca9'), 'colour: the framing of the main link on before the stream')
    video = [(t, v) for t, v in seq_rows('video_on.tsv', 'W') if t in rows]
    check(len(video) >= 30 and all(rows[t] == v for t, v in video), 'colour: %d stream registers as in the sequence' % len(video))
    d = os.path.join(tmp, 'colour-fault')
    shutil.copytree(out, d)
    bad, n = re.subn(r'(mov\tdptr,#)0x006a(\n)', r'\g<1>0xfe14\2', src)
    open(os.path.join(d, 'obj', 'loader_first_colour.asm'), 'w').write(bad)
    rc, log = gate(d, 'rl6432', *tables)
    check(n > 0 and rc == 1 and '0xFE14' in log, 'colour: the gate stops on the backlight')
    shutil.rmtree(d)
    text = open(os.path.join(ROOT, 'loader', 'first_colour.c')).read()
    check('#0xfe1' not in src and '#0x102' not in src and text.count('PAT_PAT_VIDEO') == 1, 'colour: no pin in its code, video in one place')
    off = src.split('\n_co_off:')[1].split(';	genEndFunction')[0]
    order = [m.group(0) for m in re.finditer(r'#0x9c01|_first_look_wait\b(?!_)|#0x0028|#0x01c2', off)]
    order = [x for i, x in enumerate(order) if i == 0 or x != order[i - 1]]
    check(order[:4] == ['#0x9c01', '_first_look_wait', '#0x0028', '#0x01c2'], 'colour: idle pattern, wait, then timing and clock off')
    m = re.search(r'^#define CO_IDLE_MS\s+(\d+)u', text, re.M)
    check(m is not None and int(m.group(1)) >= 40, 'colour: the idle pattern for at least 40 ms')
    m = re.search(r'^XSEG\s+([0-9A-F]+)\s+([0-9A-F]+) =', open(os.path.join(out, 'first.map')).read(), re.M)
    check(int(m.group(1), 16) + int(m.group(2), 16) <= 0xF400, 'colour: the variables end below the pages the XRAM test tries')


def hold(tmp, sdcc_bin):
    """the colour look that keeps white on: no other write than the colour look's, room for its variables"""
    out = os.path.join(tmp, 'hold')
    rc, log = build(sdcc_bin, 'rtd2556t_97', out, 'HOLD=1')
    check(rc == 0, 'make first HOLD=1 (rc %d)%s' % (rc, '' if rc == 0 else ': ' + log[-600:]))
    if rc:
        return
    man = json.load(open(os.path.join(out, 'manifest.json')))
    check(man.get('hold') is True and man.get('colour') is True and man['name'] == 'first-hold-rtd2556t_97', 'hold: the manifest says so')
    rc, log = gate(out, 'rl6432', *[os.path.join(ROOT, 'spec', 'first', 'writes%s.tsv' % t) for t in ('', '_core', '_ctest', '_look', '_link', '_colour')])
    check(rc == 0, 'hold: the gate passes with the tables of the colour look')
    m = re.search(r'^XSEG\s+([0-9A-F]+)\s+([0-9A-F]+) =', open(os.path.join(out, 'first.map')).read(), re.M)
    check(int(m.group(1), 16) + int(m.group(2), 16) <= 0xF400, 'hold: the variables end below the pages the XRAM test tries')


def light(tmp, sdcc_bin):
    """the light look: the backlight only with its own table, brightness before the enable, released on every way out"""
    out = os.path.join(tmp, 'light')
    rc, log = build(sdcc_bin, 'rtd2556t_97', out, 'LIGHT=1')
    check(rc == 0, 'make first LIGHT=1 (rc %d)%s' % (rc, '' if rc == 0 else ': ' + log[-600:]))
    if rc:
        return
    man = json.load(open(os.path.join(out, 'manifest.json')))
    check(man.get('light') is True and man['name'] == 'first-light-rtd2556t_97' and 'backlight off' not in man['kind'], 'light: the manifest says so')
    tables = [os.path.join(ROOT, 'spec', 'first', 'writes%s.tsv' % t) for t in ('', '_core', '_ctest', '_look', '_link', '_colour', '_light')]
    check(gate(out, 'rl6432', *tables)[0] == 0, 'light: the gate passes with its table')
    rc, log = gate(out, 'rl6432', *tables[:-1])
    check(rc == 1 and '0xFE14' in log and '0xFF51' in log, 'light: the gate stops without its table')
    obj = {f: open(os.path.join(out, 'obj', f)).read() for f in os.listdir(os.path.join(out, 'obj')) if f.endswith('.asm')}
    on = [f for f, t in obj.items() if re.search(r'mov\tdptr,#0xfe14\n(?:;[^\n]*\n)*\tclr\ta\n(?:;[^\n]*\n)*\tmovx|mov\tdptr,#0xfe14\n(?:;[^\n]*\n)*\tmov\ta,#0x00', t)]
    check(on == ['loader_first_colour.asm'], 'light: the backlight comes on in one module (%s)' % on)
    code = obj['loader_first_colour.asm']
    a, b = (code.split('\n_%s:' % f)[1].split(';	genEndFunction')[0] for f in ('co_light_on', 'co_light_off'))
    check(a.index('#0xff48') < a.index('#0x1025') < a.index('#0xfe14') and b.index('#0xfe14') < b.index('#0x1025'), 'light: brightness first, the enable last; off the other way')
    check(all('#0xfe14' in obj[f] for f in ('kernel_isr_int2_wdt.asm', 'kernel_bootrec.asm')), 'light: the watchdog and the crash path release it')
    m = re.search(r'^XSEG\s+([0-9A-F]+)\s+([0-9A-F]+) =', open(os.path.join(out, 'first.map')).read(), re.M)
    check(int(m.group(1), 16) + int(m.group(2), 16) <= 0xF400, 'light: the variables end below the pages the XRAM test tries')


def input_look(tmp, sdcc_bin):
    """the input look: only the receiver's registers with their own table, power group A first, terminations last and before the hot plug,
    the panel held off; the PHY lock with the rows of spec/first.md, then the MAC and the measure, in that order; INT0 for the clock
    detector alone, the hot plug let go; no register of the keys"""
    out = os.path.join(tmp, 'input')
    rc, log = build(sdcc_bin, 'rtd2556t_97', out, 'INPUT=1')
    check(rc == 0, 'make first INPUT=1 (rc %d)%s' % (rc, '' if rc == 0 else ': ' + log[-600:]))
    if rc:
        return
    man = json.load(open(os.path.join(out, 'manifest.json')))
    check(man.get('input') is True and 'look' not in man and man['name'] == 'first-input-rtd2556t_97', 'input: the manifest says so')
    text = open(os.path.join(ROOT, 'loader', 'first_core.c')).read()
    pages = re.search(r'^#if FIRST_INPUT_IMAGE\n#define FC_CODE_PAGES (0x[0-9A-F]+)u', text, re.M)
    banks = open(os.path.join(out, 'first-banks.bin'), 'rb').read()
    n = int(man['banks']['copy_end'], 16)
    check(pages is not None and int(pages.group(1), 16) << 8 == n == first_pack.COPY_END_INPUT and int(man['code_top'], 16) < n
          and sum(banks[:n]) & 0xFFFF == int(man['code_sum'], 16), 'input: the firmware and the packer agree on the longer copies')
    tables = [os.path.join(ROOT, 'spec', 'first', 'writes%s.tsv' % t) for t in ('', '_core', '_input')]
    check(gate(out, 'rl6432', *tables)[0] == 0, 'input: the gate passes with its table')
    rc, log = gate(out, 'rl6432', *tables[:-1])
    check(rc == 1 and all(x in log for x in ('0x7A18', '0x71E6', '0x8006', '0x71A6', '0x3002', '0x3600', '0x0014', '0x01BF', '0x3040')), 'input: the gate stops without its table')
    src = open(os.path.join(out, 'obj', 'loader_first_input.asm')).read()
    phy = open(os.path.join(out, 'obj', 'loader_first_rxphy.asm')).read()
    mac = open(os.path.join(out, 'obj', 'loader_first_rxmac.asm')).read()
    irq = open(os.path.join(out, 'obj', 'loader_first_rxirq.asm')).read()
    drop = open(os.path.join(out, 'obj', 'loader_first_rxdrop.asm')).read()
    cap = open(os.path.join(out, 'obj', 'loader_first_rxcap.asm')).read()
    disp = open(os.path.join(out, 'obj', 'loader_first_display.asm')).read()
    scale = open(os.path.join(out, 'obj', 'loader_first_scale.asm')).read()
    regs = set(re.findall(r'mov\tdptr,#0x([0-9a-f]{4})', src + phy + mac + irq + drop + cap + disp + scale)) - {'ffff'}            # FFFF: no address, the count of a lane without a clock
    pages = {m[:2] for m in regs}
    check(pages <= {'00', '01', '05', '10', '30', '31', '36', '39', '6f', '71', '7a', '7b', '80', 'fe', 'ff'} and {m for m in regs if m[:2] == 'ff'} == {'ffb8'}, 'input: no other page than the receiver, its supply, the capture, the display side and what it reads (%s)' % sorted(pages))
    regs = set(re.findall(r'mov\tdptr,#0x([0-9a-f]{4})', cap))
    check({m[:2] for m in regs} == {'00', '31', '36', '71'} and {m for m in regs if m[:2] in ('31', '71')} == {'3100', '31c0', '71a3', '71a4', '71a5'},
          'input: the capture touches its window, the search, its path and the two CRCs only; P31.0C stays as it comes up (%s)' % sorted(regs))
    regs |= set(re.findall(r'mov\tdptr,#0x([0-9a-f]{4})', src + phy + mac + irq + drop + disp + scale)) - {'ffff'}
    own = set(re.findall(r'mov\tdptr,#0x([0-9a-f]{4})', disp))
    check({m[:2] for m in own} == {'00', '01', '30', '36'} and not own & {'00%02x' % i for i in range(0x10, 0x20)}, 'input: the display side touches its clock, its timing, the two lengths and its CRC, nothing of the capture (%s)' % sorted(own))
    body = lambda f: disp.split('\n_%s:' % f)[1].split(';	genEndFunction')[0]                                       # noqa: E731
    check(body('di_timing').rindex('_di_word') < body('di_timing').index('#0x0028'), 'input: the whole timing is there before the display runs')
    check(body('di_sync').index('#0x0041') < body('di_sync').index('#0x000c') < body('di_sync').index('#0x0028'), 'input: delay, watchdog off, then frame sync')
    check('_di_sync' in body('di_judge') and all('_di_sync' not in body(f) for f in ('di_step', 'di_round', 'di_timing')), 'input: frame sync only after a round with the right length')
    own = set(re.findall(r'mov\tdptr,#0x([0-9a-f]{4})', scale))
    check({m for m in own if m[:2] == '05'} == {'05' + r for r in 'b7 b8 b9 bc bd be bf cd ce cf d0 f2'.split()}
          and {m for m in own if m[:2] != '05'} == {'0002', '0003', '0022', '0028', '0030', '0031', '0032', '0033', '0034', '0035', '0036', '0037', '3601', '3602', '3603'},
          'input: the picture touches the scale-up, the line buffer, their flags and P00.28 (%s)' % sorted(own))
    part = lambda f: scale.split('\n_%s:' % f)[1].split(';	genEndFunction')[0]                                      # noqa: E731
    check(part('sc_buffer').index('#0x05cf') < part('sc_buffer').index('#0x05d0'), 'input: the line buffer applies its settings when all are there')
    check([f for f in re.findall(r'\n_(\w+):\n', scale) if '#0x0028' in part(f)] == ['first_scale_show'] and '_first_scale_show' in body('di_judge')
          and all('_first_scale_show' not in body(f) for f in ('di_step', 'di_round', 'di_timing', 'di_sync')), 'input: the picture only after a round that was right')
    check(re.search(r'^#define DI_BEFORE +8u', open(os.path.join(ROOT, 'loader', 'first_display.c')).read(), re.M) is not None, 'input: eight rounds before it, as spec/first.md says')
    coef = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'gen_coef.py'), '--check'], capture_output=True, text=True, env=dict(os.environ, SILMA_BOARD='rtd2556t_97'))
    check(coef.returncode == 0, 'input: the coefficients of the chip are fresh: ' + coef.stdout + coef.stderr)
    check(not set(re.findall(r'\n(_isr_ct_\w+|_core_test_\w+):', src + disp)) and not os.path.exists(os.path.join(out, 'obj', 'ip_core_core_test_dbg.asm')), 'input: no core test in the image')
    pins = {m for m in regs if m[:2] in ('10', '39', 'fe')}
    check(pins == {'1022', '1024', '1030', '1033', '3900', 'fe12', 'fe14', 'fe20', 'fe23'}, 'input: no other pin than group A, the panel off and the hot plug (%s)' % sorted(pins))
    check(not regs & {'71%02x' % i for i in range(0xC0, 0xC9)}, 'input: no key register')
    rows = dict(ln.split('\t')[1:3] for ln in open(tables[2]) if ln.startswith('rl6432'))
    check(rows['MCU:0xFE12'] == rows['MCU:0xFE14'] == '01' and rows['MCU:0xFE23'] == '01', 'input: the table lets the panel and the backlight be written off only')
    order = [phy.index('lcall\t_' + f) if 'lcall\t_' + f in phy else phy.index('acall\t_' + f) for f in ('rp_common', 'rp_rate', 'rp_adapt', 'rp_offset', 'rp_run_analog', 'rp_run')]
    check(order == sorted(order), 'input: the parts of the PHY lock in their order')
    text = open(os.path.join(ROOT, 'loader', 'first_rxphy.c')).read()
    check('#define RP_CMU_TOP     7409u' in text and '#define FIRST_RXPHY_TOP 10742u' in open(os.path.join(ROOT, 'loader', 'first_input.h')).read(), 'input: the edges of the two ways of the clock recovery')
    wait = [int(re.search(r'#define RP_COUNT_%s +(\d+)u' % n, text).group(1)) for n in ('US', 'TRIES')]
    slow = 1024e3 / (888 * 26.984)                                    # us a lane count takes at the lowest clock of the detector's window
    check(wait[0] * (wait[1] - 1) >= 1.2 * slow and 'hal_delay_us(RP_COUNT_US)' in text and 'lcall\t_hal_delay_5us' in phy,
          'input: the lane counter is waited for %d us, a count takes up to %.0f us' % (wait[0] * (wait[1] - 1), slow))
    index = re.search(r'^rl6432\tP71:0x71C9\t([0-9A-F ]+)\t', open(tables[2]).read(), re.M).group(1).split()
    check(index == '00 02 28 29 30 31 32 41 43 44 45 46 47 60 80'.split(), 'input: the indexes behind the port are the ones named, each by its value')
    run = mac.split('\n_first_rxmac_pass:')[1].split(';	genEndFunction')[0]
    order = [re.search(r'[la]call\t_' + f, run).start() for f in ('rm_mac_init', 'rm_out_on', 'rm_measure_set', 'rm_look')]
    check(order == sorted(order), 'input: MAC, its outputs, the measure stopped, the looks')
    start = src.split('\n_first_input_start:')[1].split(';	genEndFunction')[0]
    check(start.index('_in_group_on') < start.index('_in_phy_on') < start.index('_in_detector_on') < start.index('#0x7a18'), 'input: terminations after the detector runs')
    text = open(os.path.join(ROOT, 'loader', 'first_main.c')).read()
    check(text.index('first_input_start();') < text.index('gpio_hotplug_show();'), 'input: terminations before the hot plug')
    text = {f: open(os.path.join(ROOT, 'loader', 'first_%s.c' % f)).read() for f in ('main', 'input', 'rxphy', 'rxmac', 'rxirq', 'rxdrop', 'rxcap')}
    on = {(f, n) for f, t in text.items() for n in re.findall(r'(\w+_IRQ_EN), 1u', t)}
    check(on == {('rxirq', 'HDMIRX_DET_STABLE_IRQ_STABLE_IRQ_EN'), ('rxirq', 'HDMIRX_DET_CTRL_UNSTABLE_IRQ_EN')}, 'input: the two interrupts of the clock detector, no other (%s)' % sorted(on))
    check([f for f, t in text.items() if 'EX0 = 1' in t] == ['rxirq'], 'input: INT0 opened in one place')
    rows = re.findall(r'^\t\{ (\w+), ([^}]+) \},$', text['rxphy'], re.M)
    spec = re.findall(r'^\| up to ([0-9.]+) MHz \| (\d+) \| ([0-9A-F ]+) \|$', open(os.path.join(ROOT, 'spec', 'first.md')).read(), re.M)
    code = [(top.rstrip('u') if top[0].isdigit() else {'RP_CMU_TOP': '7409', 'FIRST_RXPHY_TOP': '10742'}[top], ' '.join('%02X' % int(v.strip().rstrip('u'), 0) for v in vals.split(','))) for top, vals in rows]
    check(len(code) == 8 and code == [(top, vals) for _, top, vals in spec], 'input: the bands are the rows of spec/first.md')
    check(all(abs(float(mhz) / 0.027 - int(top)) < 2 for mhz, top, _ in spec), 'input: the edge of a band is the count of its clock')
    irq = irq.split('\n_isr_exint0:')[1].split(';	genEndFunction')[0]
    check('call' not in irq and 'clr\t_EX0' in irq, 'input: the INT0 handler calls nothing and closes INT0')
    m = re.search(r'^XSEG\s+([0-9A-F]+)\s+([0-9A-F]+) =', open(os.path.join(out, 'first.map')).read(), re.M)
    check(int(m.group(1), 16) + int(m.group(2), 16) <= 0xF400, 'input: the variables end below the pages the XRAM test tries')
    r = subprocess.run(['make', '-s', '-C', ROOT, 'first', 'BOARD=rtd2556t_97', 'INPUT=1', 'LOOK=1'], capture_output=True, text=True)
    check(r.returncode != 0 and 'not together' in r.stderr, 'input: not together with the panel look')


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
        link_look(tmp, sys.argv[1])
        colour_look(tmp, sys.argv[1])
        hold(tmp, sys.argv[1])
        light(tmp, sys.argv[1])
        input_look(tmp, sys.argv[1])
        r = subprocess.run(['make', '-s', '-C', ROOT, 'BOARD=rtd2556t_97'], capture_output=True, text=True)
        check(r.returncode != 0 and 'a first image only' in r.stderr, 'a full image for the board without its files is refused')
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    main()
    print('%s: test_first (%d failures)' % ('FAIL' if fails else 'PASS', fails))
    sys.exit(1 if fails else 0)
