#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""test_first.py SDCC_BIN [PART ...] - the first image (spec/first.md): it builds for each board, and its checks see faults

PART: full-link, first, core, look, link, colour, hold, light, input, show, show-light, learn; none = all of them. Each has its own folder, so they
may run side by side.

  * make first for the RL6492 board and for the RL6432 board: bank 0, sector order, EDID, peek table
  * tools/gates/gate_first.py stops on a made-up write in each way the image could go wrong
  * tools/first_pack.py refuses a link that is not a first image
  * make first CORE=1: the core image, its copies in the banks 1 to 7, and only for a board with a first image only
  * make first LOOK=1: the panel look: its own table, no native write, no way to light the backlight, off before anything else
  * make first LINK=1: the link look: a table of its own, the only DPCD addresses it can write, no picture, no backlight
  * make first COLOUR=1: the colour look: timing and stream are those of the chip's sequences, no backlight, video ends before the display side
  * make first HOLD=1: the colour look that keeps white on for minutes
  * make first LIGHT=1: the only image with the backlight on, with SHOW=1 for the picture of the input
  * make first INPUT=1: the input look: the receiver, the capture and the display side, the panel off
  * make first SHOW=1: the show look: both together, the panel for a picture only, no backlight, code up to 0xA000
  * make first LEARN=1: the learner (spec/learn/README.md): no pin of any board in it, one function that writes a pin it is told of
  * make link: the full firmware of the board with a first image only links, its XDATA fits the chip and it names no pin of the
    first board; make trial: it passes the gates that read this board's facts (never-write rules, start, memory, coverage)
"""
import glob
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
import linkcheck  # noqa: E402

GATE = os.path.join(ROOT, 'tools', 'gates', 'gate_first.py')
BANK = 0x10000
SECTOR = 0x1000
ARENA = 448   # WORK_ARENA_BYTES of lib/work_arena.h
# panel supply, backlight enable, flash /WP, switch of the frame memory, group A supply, hot plug, two LEDs: spec/board/rtd2556t_97_pins.tsv
T_PINS = {0xFE12, 0xFE14, 0xFE19, 0xFE1F, 0xFE20, 0xFE23, 0xFE24, 0xFE25}
T_GATES = ('neverwrite', 'imgcheck', 'image', 'access', 'speccov', 'maskwin', 'memory', 'hdcpguard', 'dbgallow', 'sp_gate', 'xbank')
BOARDS = (('pcb800869', 'rl6492', 0x7000), ('rtd2556t_97', 'rl6432', 0x0000))
PINS = os.path.join('..', '..', 'build', 'board', 'rtd2556t_97', 'first_writes.tsv')     # made, tools/gen_board.py
fails = 0


def defines(rel):
    """{name: value} of the #defines of one plain number in a file"""
    with open(os.path.join(ROOT, rel)) as f:
        return {n: int(v, 0) for n, v in re.findall(r'^#define\s+(\w+)\s+(0x[0-9A-Fa-f]+|\d+)[uUlL]*(?:\s|$)', f.read(), re.M)}


def check(ok, what):
    global fails
    print('%s %s' % ('PASS' if ok else 'FAIL', what))
    fails += not ok


def build(sdcc_bin, board, out, *more):
    env = {k: v for k, v in os.environ.items() if k not in ('MAKEFLAGS', 'MFLAGS', 'MAKELEVEL', 'SILMA_BOARD', 'SILMA_PANEL')}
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


def write_tables(*looks):
    """the tables a first image of the second board may write by: every image's, the pins of the board, then those of its looks"""
    first = os.path.join(ROOT, 'spec', 'first')
    return [os.path.join(first, t) for t in ('writes.tsv', PINS)] + [os.path.join(first, 'writes%s.tsv' % t) for t in looks]


def gate(out, chip, *tables):
    first = os.path.join(ROOT, 'spec', 'first')
    own = [os.path.join(first, 'writes.tsv')] + [os.path.join(ROOT, 'build', 'board', b, 'first_writes.tsv') for b, c, _ in BOARDS if c == chip]
    r = subprocess.run([sys.executable, GATE, out, chip] + list(tables or own), capture_output=True, text=True)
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
    tables = [os.path.join(ROOT, 'spec', 'first', t) for t in ('writes.tsv', PINS, 'writes_core.tsv', 'writes_ctest.tsv')]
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
    tables = [os.path.join(ROOT, 'spec', 'first', t) for t in ('writes.tsv', PINS, 'writes_core.tsv', 'writes_ctest.tsv', 'writes_look.tsv')]
    rc, log = gate(out, 'rl6432', *tables)
    check(rc == 0, 'look: the gate passes with its tables')
    rc, log = gate(out, 'rl6432', *tables[:-1])
    check(rc == 1 and all(x in log for x in ('0xFE12', '0xFE14', '0x9DA4')), 'look: the gate stops without its table')
    for name, addr, old, new in (('the backlight on', '#0xfe14', '#0x01', '#0x00'), ('a native write', '#0x9da4', '#0x90', '#0x80')):
        d = os.path.join(tmp, 'look-fault')
        shutil.copytree(out, d)
        hit = 0
        for f in ('loader_first_aux.asm', 'loader_first_look.asm', 'loader_first_main.asm', 'loader_first_core.asm'):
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
    tables = [os.path.join(ROOT, 'spec', 'first', t) for t in ('writes.tsv', PINS, 'writes_core.tsv', 'writes_ctest.tsv', 'writes_look.tsv', 'writes_link.tsv')]
    rc, log = gate(out, 'rl6432', *tables)
    check(rc == 0, 'link: the gate passes with its tables')
    rc, log = gate(out, 'rl6432', *tables[:-1])
    check(rc == 1 and all(x in log for x in ('0x9DA4', '0x5500', '0x38DD')), 'link: the gate stops without its table')
    text = open(os.path.join(ROOT, 'loader', 'first_link.c')).read()
    body = text.split('void first_link_request(uint8_t rq)')[1].split('\n}\n')[0].split('EDPTX_AUX_CMD_CMD_NATIVE_WR')[1]
    at, high = set(), None
    dpcd = defines(os.path.join('lib', 'dpcd.h'))
    writes = re.findall(r'EDPTX_AUX_ADDR_([ML])_REG, DPCD_ADDR_(MID|LO)\((\w+)\)\)', body)
    for reg, _, name in writes:
        if reg == 'M':
            high = dpcd[name] >> 8
        else:
            at.add((high, dpcd[name] & 0xFF))
    check(len(writes) == body.count('reg_wr(EDPTX_AUX_ADDR_') and all((reg == 'M') == (half == 'MID') for reg, half, _ in writes), 'link: every address of a DPCD write is a name of lib/dpcd.h, each half in its register')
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
    with open(os.path.join(ROOT, 'spec', 'chip', 'rl6492', 'seq', name)) as fh:
        rows = [ln.split('\t') for ln in fh if ln[0] != '#']
    return [(r[2], int(r[4], 16)) for r in rows if r[1] == op]


def function(asm, name):
    """its code up to the next function: a call at its end is a jump behind the mark genEndFunction"""
    return re.split(r'\n_\w+:\n', asm.split('\n_%s:' % name)[1])[0]


def idle_wait(name, asm):
    """first_stream_idle(): the idle pattern, then the time the panel wants with it"""
    m = re.search(r'^#define ST_IDLE_MS\s+(\d+)u', open(os.path.join(ROOT, 'loader', 'first_stream.c')).read(), re.M)
    body = function(asm, 'first_stream_idle')
    check(m is not None and int(m.group(1)) >= 40 and body.index('#0x9c01') < body.index('_first_look_wait')
          and '#0x%04x' % int(m.group(1)) in body, name + ': the idle pattern for at least 40 ms')


def colour_look(tmp, sdcc_bin):
    """the colour look: its numbers against the sequences of the other board, its writes, the order at the end"""
    out = os.path.join(tmp, 'colour')
    rc, log = build(sdcc_bin, 'rtd2556t_97', out, 'COLOUR=1')
    check(rc == 0, 'make first COLOUR=1 (rc %d)%s' % (rc, '' if rc == 0 else ': ' + log[-600:]))
    if rc:
        return
    man = json.load(open(os.path.join(out, 'manifest.json')))
    check(all(man.get(k) is True for k in ('look', 'link', 'colour')) and man['name'] == 'first-colour-rtd2556t_97', 'colour: the manifest says so')
    tables = write_tables('_core', '_ctest', '_look', '_link', '_stream', '_colour')
    rc, log = gate(out, 'rl6432', *tables)
    check(rc == 0, 'colour: the gate passes with its tables')
    rc, log = gate(out, 'rl6432', *tables[:-2])
    check(rc == 1 and all(x in log for x in ('0x0028', '0x01BF', '0x9CB7')), 'colour: the gate stops without its tables')
    src = open(os.path.join(out, 'obj', 'loader_first_colour.asm')).read()
    stream = open(os.path.join(out, 'obj', 'loader_first_stream.asm')).read()
    body = re.search(r'^_co_dtg:\n((?:\s*\.db[^\n]*\n)+)', src, re.M).group(1)
    got = [int(v, 16) for v in re.findall(r'#0x([0-9a-f]{2})', body)]
    got = list(zip(got[::2], got[1::2]))
    want = {int(re.search(r'\[(\w+)\]$', t).group(1), 16): v for t, v in seq_rows('display_freerun.tsv', 'PORT')}
    check(len(got) == len(want) and dict(got) == want and got[-1][0] == 1, 'colour: the display timing of the sequence, H total low last')
    rows = {}
    for ln in list(open(tables[5])) + list(open(tables[6])):
        f = ln.split('\t')
        if f[0] == 'rl6432' and re.match(r'^[0-9A-F]{2}$', f[2]):
            rows[f[1]] = int(f[2], 16)
    check(stream.count('#0x9cc9') >= 2 and stream.index('#0x9cc9') < stream.index('#0x9ca9'), 'colour: the framing of the main link on before the stream')
    text = open(os.path.join(ROOT, 'loader', 'first_colour.c')).read()
    num = lambda n: int(re.search(r'^#define CO_%s +(\d+)u' % n, text, re.M).group(1))                                 # noqa: E731
    # the rows that go with the timing have no value in the table: these are the numbers the colour look puts there
    for at, v in ((0x9CAA, num('MVID')), (0x9CB7, num('H_TOTAL')), (0x9CBF, num('V_TOTAL')), (0x9CC1, num('V_START'))):
        rows['P9C:0x%04X' % at], rows['P9C:0x%04X' % (at + 1)] = v >> 8, v & 0xFF
    rows['P9C:0x9CCD'], rows['P9C:0x9CCE'] = num('TU') >> 3, num('TU') & 7
    video = [(t, v) for t, v in seq_rows('video_on.tsv', 'W') if t in rows]
    left = {t for t, _ in seq_rows('video_on.tsv', 'W')} - set(rows)
    check(left == {'P9C:0x9CB6', 'P9C:0x9CF3'} and all(rows[t] == v for t, v in video), 'colour: %d stream registers as in the sequence' % len(video))
    d = os.path.join(tmp, 'colour-fault')
    shutil.copytree(out, d)
    bad, n = re.subn(r'(mov\tdptr,#)0x006a(\n)', r'\g<1>0xfe14\2', src)
    open(os.path.join(d, 'obj', 'loader_first_colour.asm'), 'w').write(bad)
    rc, log = gate(d, 'rl6432', *tables)
    check(n > 0 and rc == 1 and '0xFE14' in log, 'colour: the gate stops on the backlight')
    shutil.rmtree(d)
    text += open(os.path.join(ROOT, 'loader', 'first_stream.c')).read()
    check(not re.search('#0xfe1|#0x102', src + stream) and text.count('PAT_PAT_VIDEO') == 1, 'colour: no pin in its code, video in one place')
    off = src.split('\n_co_off:')[1].split(';	genEndFunction')[0]
    order = [m.group(0) for m in re.finditer(r'_first_stream_idle|#0x0028|#0x01c2', off)]
    order = [x for i, x in enumerate(order) if i == 0 or x != order[i - 1]]
    check(order[:3] == ['_first_stream_idle', '#0x0028', '#0x01c2'], 'colour: idle pattern, then timing and clock off')
    idle_wait('colour', stream)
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
    rc, log = gate(out, 'rl6432', *write_tables('_core', '_ctest', '_look', '_link', '_stream', '_colour'))
    check(rc == 0, 'hold: the gate passes with the tables of the colour look')
    m = re.search(r'^XSEG\s+([0-9A-F]+)\s+([0-9A-F]+) =', open(os.path.join(out, 'first.map')).read(), re.M)
    check(int(m.group(1), 16) + int(m.group(2), 16) <= 0xF400, 'hold: the variables end below the pages the XRAM test tries')


def light_code(name, obj):
    """the backlight in the code of an image that has it"""
    on = [f for f, t in obj.items() if re.search(r'mov\tdptr,#0xfe14\n(?:;[^\n]*\n)*\tclr\ta\n(?:;[^\n]*\n)*\tmovx|mov\tdptr,#0xfe14\n(?:;[^\n]*\n)*\tmov\ta,#0x00', t)]
    check(on == ['loader_first_light.asm'], '%s: the backlight comes on in one module (%s)' % (name, on))
    code = obj['loader_first_light.asm']
    a, b = (code.split('\n_%s:' % f)[1].split(';	genEndFunction')[0] for f in ('first_light_on', 'first_light_off'))
    check(a.index('#0xff48') < a.index('#0x1025') < a.index('#0xfe14') and b.index('#0xfe14') < b.index('#0x1025'), '%s: brightness first, the enable last; off the other way' % name)
    check(all('#0xfe14' in obj[f] for f in ('kernel_isr_int2_wdt.asm', 'kernel_bootrec.asm')), '%s: the watchdog and the crash path release it' % name)


def show_light(tmp, sdcc_bin):
    """the show look with the backlight: its own table on top, the light off before the idle pattern, only after a right look at the link"""
    out = os.path.join(tmp, 'show-light')
    rc, log = build(sdcc_bin, 'rtd2556t_97', out, 'SHOW=1', 'LIGHT=1')
    check(rc == 0, 'make first SHOW=1 LIGHT=1 (rc %d)%s' % (rc, '' if rc == 0 else ': ' + log[-600:]))
    if rc:
        return
    man = json.load(open(os.path.join(out, 'manifest.json')))
    check(man.get('light') is True and man.get('show') is True and 'colour' not in man and man['name'] == 'first-show-light-rtd2556t_97'
          and 'backlight off' not in man['kind'], 'show-light: the manifest says so')
    tables = write_tables('_core', '_input', '_look', '_link', '_stream', '_show', '_light')
    check(gate(out, 'rl6432', *tables)[0] == 0, 'show-light: the gate passes with its tables')
    rc, log = gate(out, 'rl6432', *tables[:-1])
    check(rc == 1 and '0xFE14' in log and '0xFF51' in log, 'show-light: the gate stops without the table of the light')
    obj = {f: open(os.path.join(out, 'obj', f)).read() for f in os.listdir(os.path.join(out, 'obj')) if f.endswith('.asm')}
    light_code('show-light', obj)
    idle = function(obj['loader_first_show.asm'], 'first_show_idle')
    off = function(obj['loader_first_show.asm'], 'sh_light_off')
    check('_first_light_off' in off and re.search(r'(?:call|jmp)\t_first_stream_idle\n', idle) is not None
          and idle.index('_sh_light_off') < idle.index('_first_stream_idle'), 'show-light: the light goes before the frames')
    who = sorted(f for f in ('first_show_pass', 'first_show_idle', 'first_show_start', 'sh_video', 'sh_look', 'sh_light')
                 if re.search(r'(?:call|jmp)\t_first_light_on\n', function(obj['loader_first_show.asm'], f)))
    check(who == ['sh_light'], 'show-light: the light comes on in one place (%s)' % who)
    m = re.search(r'^XSEG\s+([0-9A-F]+)\s+([0-9A-F]+) =', open(os.path.join(out, 'first.map')).read(), re.M)
    check(int(m.group(1), 16) + int(m.group(2), 16) <= 0xF400, 'show-light: the variables end below the pages of the status block')


def light(tmp, sdcc_bin):
    """the light look: the backlight only with its own table, brightness before the enable, released on every way out"""
    out = os.path.join(tmp, 'light')
    rc, log = build(sdcc_bin, 'rtd2556t_97', out, 'LIGHT=1')
    check(rc == 0, 'make first LIGHT=1 (rc %d)%s' % (rc, '' if rc == 0 else ': ' + log[-600:]))
    if rc:
        return
    man = json.load(open(os.path.join(out, 'manifest.json')))
    check(man.get('light') is True and man['name'] == 'first-light-rtd2556t_97' and 'backlight off' not in man['kind'], 'light: the manifest says so')
    tables = write_tables('_core', '_ctest', '_look', '_link', '_stream', '_colour', '_light')
    check(gate(out, 'rl6432', *tables)[0] == 0, 'light: the gate passes with its table')
    rc, log = gate(out, 'rl6432', *tables[:-1])
    check(rc == 1 and '0xFE14' in log and '0xFF51' in log, 'light: the gate stops without its table')
    obj = {f: open(os.path.join(out, 'obj', f)).read() for f in os.listdir(os.path.join(out, 'obj')) if f.endswith('.asm')}
    light_code('light', obj)
    m =re.search(r'^XSEG\s+([0-9A-F]+)\s+([0-9A-F]+) =', open(os.path.join(out, 'first.map')).read(), re.M)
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
    pages = re.search(r'^#elif FIRST_INPUT_IMAGE\n#define FC_CODE_PAGES (0x[0-9A-F]+)u', text, re.M)
    banks = open(os.path.join(out, 'first-banks.bin'), 'rb').read()
    n = int(man['banks']['copy_end'], 16)
    check(pages is not None and int(pages.group(1), 16) << 8 == n == first_pack.COPY_END_INPUT and int(man['code_top'], 16) < n
          and sum(banks[:n]) & 0xFFFF == int(man['code_sum'], 16), 'input: the firmware and the packer agree on the longer copies')
    tables = write_tables('_core', '_input', '_drop')
    check(gate(out, 'rl6432', *tables)[0] == 0, 'input: the gate passes with its tables')
    rc, log = gate(out, 'rl6432', *tables[:-2])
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
    stages = open(os.path.join(out, 'obj', 'loader_first_stages.asm')).read()
    both = [re.findall(r'mov\tdptr,#0x([0-9a-f]{4})', stages.split('\n_first_stages_%s:' % f)[1].split(';	genEndFunction')[0]) for f in ('start', 'off')]
    want = '009c 11a1 25a0 12a0 14a1 14c0 07c7 07cc 07d0 07e0 09a1 09b0 09d0 0062 0067 3400 07f0 0060 0061'.split()
    check(sorted(set(both[0])) == sorted(set(both[1])) == sorted(want), 'input: every switch of a colour stage is read once a start and written, no other register (%s)' % both)
    check(re.search(r'[al]call\t_first_stages_off', part('first_scale_set')) and part('first_scale_set').index('_first_stages_off') < part('first_scale_set').index('_sc_scale')
          and 'jmp\t_first_stages_start' in scale.split('\n_first_scale_start:')[1].split('\n_')[0], 'input: the colour stages are out of the way before the scaler is set')
    check(re.search(r'#define SC_BENT +0x10u', open(os.path.join(ROOT, 'loader', 'first_scale.c')).read()) and '_sc_bent' in part('first_scale_judge'), "input: a picture of the panel's size that comes out changed is noticed")
    check(part('sc_buffer').index('#0x05cf') < part('sc_buffer').index('#0x05d0'), 'input: the line buffer applies its settings when all are there')
    buf = part('sc_buffer')
    check(buf.count('#0x05f2') == 2 and buf.index('#0x0022') < buf.index('#0x05f2') < buf.index('_sc_window') and buf.rindex('_sc_window') < buf.rindex('#0x05f2') < buf.index('#0x05bc'),
          "input: the line buffer's self-test is held in reset, its clock on, and over before the settings")
    check(part('sc_scale').index('#0x0032') < part('sc_scale').index('_sc_up') < part('sc_scale').index('_sc_axis'), 'input: every entry of the scale-up port is cleared, the scale-up off, before the factors')
    c_of = lambda f: open(os.path.join(ROOT, 'loader', f)).read()                                                       # noqa: E731
    check('reg_wr(SCALER_SU_CTRL_REG, REG_FIELDS_OFF);' in c_of('first_scale.c').split('static void sc_scale(')[1].split('sc_up(')[0]
          and 'reg_wr(SCALER_CAP_ODD_CTRL_REG, REG_FIELDS_OFF);' in c_of('first_rxcap.c').split('static void cp_search(')[1].split('SCALER_CAP_INPUT_CTRL_REG')[0],
          'input: the field bits of the scale-up and of the capture are cleared, not kept as they come up')
    check([f for f in re.findall(r'\n_(\w+):\n', scale) if '#0x0028' in part(f)] == ['first_scale_show'] and '_first_scale_show' in body('di_judge')
          and all('_first_scale_show' not in body(f) for f in ('di_step', 'di_round', 'di_timing', 'di_sync')), 'input: the picture only after a round that was right')
    check(re.search(r'^#define DI_BEFORE +8u', open(os.path.join(ROOT, 'loader', 'first_display.c')).read(), re.M) is not None, 'input: eight rounds before it, as spec/first.md says')
    coef = subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'gen_coef.py'), '--check'], capture_output=True, text=True, env=dict(os.environ, SILMA_BOARD='rtd2556t_97'))
    check(coef.returncode == 0, 'input: the coefficients of the chip are fresh: ' + coef.stdout + coef.stderr)
    check(not set(re.findall(r'\n(_isr_ct_\w+|_core_test_\w+):', src + disp)) and not os.path.exists(os.path.join(out, 'obj', 'ip_core_core_test_dbg.asm')), 'input: no core test in the image')
    pins = {m for m in regs if m[:2] in ('10', '39', 'fe')}
    check(pins == {'1022', '1024', '1030', '1033', '3900', 'fe12', 'fe14', 'fe20', 'fe23'}, 'input: no other pin than group A, the panel off and the hot plug (%s)' % sorted(pins))
    check(not regs & {'71%02x' % i for i in range(0xC0, 0xC9)}, 'input: no key register')
    rows = dict(ln.split('\t')[1:3] for t in tables[2:] for ln in open(t) if ln.startswith('rl6432'))
    check(rows['MCU:0xFE12'] == rows['MCU:0xFE14'] == '01' and rows['MCU:0xFE23'] == '01', 'input: the table lets the panel and the backlight be written off only')
    order = [phy.index('lcall\t_' + f) if 'lcall\t_' + f in phy else phy.index('acall\t_' + f) for f in ('rp_common', 'rp_rate', 'rp_adapt', 'rp_offset', 'rp_run_analog', 'rp_run')]
    check(order == sorted(order), 'input: the parts of the PHY lock in their order')
    text = open(os.path.join(ROOT, 'loader', 'first_rxphy.c')).read()
    check('#define RP_CMU_TOP     7409u' in text and '#define FIRST_RXPHY_TOP 10742u' in open(os.path.join(ROOT, 'loader', 'first_input.h')).read(), 'input: the edges of the two ways of the clock recovery')
    wait = [int(re.search(r'#define RP_COUNT_%s +(\d+)u' % n, text).group(1)) for n in ('US', 'TRIES')]
    slow = 1024e3 / (888 * 26.984)                                    # us a lane count takes at the lowest clock of the detector's window
    check(wait[0] * (wait[1] - 1) >= 1.2 * slow and 'hal_delay_us(RP_COUNT_US)' in text and 'lcall\t_hal_delay_5us' in phy,
          'input: the lane counter is waited for %d us, a count takes up to %.0f us' % (wait[0] * (wait[1] - 1), slow))
    index = re.search(r'^rl6432\tP71:0x71C9\t([0-9A-F ]+)\t', open(tables[3]).read(), re.M).group(1).split()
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
    spec = re.findall(r'^\| up to ([0-9.]+) MHz \| (\d+) \| ([0-9A-F ]+) \|$', open(os.path.join(ROOT, 'spec', 'first.md')).read(), re.M)
    val = dict(defines(os.path.join('loader', 'first_input.h')), **dict(defines(os.path.join('loader', 'first_rxphy.c')), **defines(os.path.join('chip', 'rl6432', 'rxphy_rows.h'))))
    order = re.findall(r'RXPHY_##row##_(\w+)', text['rxphy'].split('#define RP_BAND(top, row)')[1].split('}')[0])
    code = [(str(val[top]), ' '.join('%02X' % val['RXPHY_%s_%s' % (row, n)] for n in order)) for top, row in re.findall(r'\bRP_BAND\((\w+), (FROM\d+)\)', text['rxphy'])]
    check(len(code) == 8 and code == [(top, vals) for _, top, vals in spec], 'input: the bands are the rows of spec/first.md')
    check(all(abs(float(mhz) / 0.027 - int(top)) < 2 for mhz, top, _ in spec), 'input: the edge of a band is the count of its clock')
    irq = irq.split('\n_isr_exint0:')[1].split(';	genEndFunction')[0]
    check('call' not in irq and 'clr\t_EX0' in irq, 'input: the INT0 handler calls nothing and closes INT0')
    m = re.search(r'^XSEG\s+([0-9A-F]+)\s+([0-9A-F]+) =', open(os.path.join(out, 'first.map')).read(), re.M)
    check(int(m.group(1), 16) + int(m.group(2), 16) <= 0xF400, 'input: the variables end below the pages the XRAM test tries')
    r = subprocess.run(['make', '-s', '-C', ROOT, 'first', 'BOARD=rtd2556t_97', 'INPUT=1', 'LOOK=1'], capture_output=True, text=True)
    check(r.returncode != 0 and 'not together' in r.stderr, 'input: not together with the panel look')


def show_look(tmp, sdcc_bin):
    """the show look: the input look with panel and link, code up to 0xA000 in every bank; the panel for a picture only, no backlight, no
    hot plug let go, the idle pattern before the display clock goes"""
    out = os.path.join(tmp, 'show')
    rc, log = build(sdcc_bin, 'rtd2556t_97', out, 'SHOW=1')
    check(rc == 0, 'make first SHOW=1 (rc %d)%s' % (rc, '' if rc == 0 else ': ' + log[-600:]))
    if rc:
        return
    man = json.load(open(os.path.join(out, 'manifest.json')))
    check(all(man.get(k) is True for k in ('show', 'input', 'look', 'link')) and 'colour' not in man and man['name'] == 'first-show-rtd2556t_97'
          and 'backlight off' in man['kind'], 'show: the manifest says so')
    text = open(os.path.join(ROOT, 'loader', 'first_core.c')).read()
    pages = re.search(r'^#if FIRST_SHOW_IMAGE\n#define FC_CODE_PAGES (0x[0-9A-F]+)u', text, re.M)
    end = re.search(r'^FIRST_END +:= (0xA000)$', open(os.path.join(ROOT, 'Makefile')).read(), re.M)
    n = int(man['banks']['copy_end'], 16)
    banks = open(os.path.join(out, 'first-banks.bin'), 'rb').read()
    rows = [ln.split('\t') for ln in open(os.path.join(out, 'first-sectors.tsv')) if ln[0] != '#']
    order = [int(r[0], 16) for r in rows]
    copies = [b * BANK + s for b in range(1, first_pack.BANKS) for s in range(0, n, SECTOR)]
    check(pages is not None and end is not None and int(pages.group(1), 16) << 8 == int(end.group(1), 16) == n == first_pack.END_SHOW == first_pack.code_end(True)
          and 0x7000 <= int(man['code_top'], 16) < n, 'show: firmware, link and packer agree on the end of the code')
    check(sorted(order) == sorted(copies + list(range(0, BANK, SECTOR))) and order[-1] == 0, 'show: %d sectors, sector 0 last' % len(order))
    check(all(sum(banks[b * BANK:b * BANK + n]) & 0xFFFF == int(man['code_sum'], 16) and set(banks[b * BANK + n:(b + 1) * BANK]) == {0xFF}
              for b in range(first_pack.BANKS - 1)), 'show: every copy has the sum of the manifest, nothing above it')
    tables = write_tables('_core', '_input', '_look', '_link', '_stream', '_show')
    check(gate(out, 'rl6432', *tables)[0] == 0, 'show: the gate passes with its tables')
    rc, log = gate(out, 'rl6432', *[t for t in tables if not t.endswith('_stream.tsv')])
    check(rc == 1 and '0x9CB7' in log, 'show: the gate stops without the table of the stream')
    asm = {f[:-4]: open(os.path.join(out, 'obj', f)).read() for f in os.listdir(os.path.join(out, 'obj')) if f.endswith('.asm')}
    body = lambda m, f: function(asm[m], f)                          # noqa: E731
    lit =r'mov\tdptr,#0xfe14\n(?:;[^\n]*\n)*\t(?:clr\ta|mov\ta,#0x(?!01)[0-9a-f]{2})\n'
    check(any('#0xfe14' in t for t in asm.values()) and not any(re.search(lit, t) for t in asm.values()), 'show: the backlight enable is never written on')
    check('loader_first_rxdrop' not in asm and 'loader_first_colour' not in asm and not any('\tlcall\t_gpio_hotplug_hide' in t for t in asm.values()),
          'show: no hot plug let go, no colour look')
    check(asm['loader_first_main'].count('#0xfe23') == 1 and not any('#0xfe23' in t for f, t in asm.items() if f != 'loader_first_main'), 'show: the hot plug pin in one place')
    start = [f for f, t in asm.items() if re.search(r'(?:call|jmp)\t_first_look\n', t)]
    check(start == ['loader_first_show'], 'show: the panel is started in one place (%s)' % start)
    text = open(os.path.join(ROOT, 'loader', 'first_show.c')).read().split('void first_show_pass(bool picture)')[1]
    check(re.search(r'else if \(picture\) \{.*sh_panel\(\);.*sh_video\(\);\n\t\}', text, re.S) is not None and text.count('sh_panel') == 1, 'show: panel and frames only with a picture')
    clear = body('loader_first_display', 'di_begin')
    clear = clear if '_first_show_idle' in clear else body('loader_first_display', 'di_clear')
    check('_first_show_idle' in clear and clear.index('_first_show_idle') < clear.index('_di_off'), 'show: the idle pattern before the display side goes off')
    calls = {f for f in re.findall(r'\n_(di_\w+|first_display_\w+):\n', asm['loader_first_display']) if re.search(r'(?:call|jmp)\t_di_off\n', body('loader_first_display', f))}
    check(calls and calls <= {'di_begin', 'di_clear', 'di_lost'},'show: the display side goes off in no other place (%s)' % sorted(calls))
    idle_wait('show', asm['loader_first_stream'])
    m = re.search(r'^XSEG\s+([0-9A-F]+)\s+([0-9A-F]+) =', open(os.path.join(out, 'first.map')).read(), re.M)
    check(int(m.group(1), 16) + int(m.group(2), 16) <= 0xF400, 'show: the variables end below the pages of the status block')
    r = subprocess.run(['make', '-s', '-C', ROOT, 'first', 'BOARD=rtd2556t_97', 'SHOW=1', 'COLOUR=1'], capture_output=True, text=True)
    check(r.returncode != 0 and 'not together' in r.stderr, 'show: not together with the colour look')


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
    marked = board_spec.boot(ROOT, 'rl6492')
    for what, chunks, bt, show, bad in (('a plain link', [jump, (0x80, b'\x80\xFE')], boot, False, False),
                                        ('a byte at 0x7000', [jump, (0x7000, b'\x00')], boot, False, True),
                                        ('a byte at 0x7000 of the show look', [jump, (0x7000, b'\x00')], boot, True, False),
                                        ('a byte at 0xA000 of the show look', [jump, (0xA000, b'\x00')], boot, True, True),
                                        ('a show look for a chip with a boot marker', [jump, (0x80, b'\x80\xFE')], marked, True, True),
                                        ('no jump at the reset vector', [(0x80, b'\x80\xFE')], boot, False, True)):
        ihx(p, chunks)
        try:
            first_pack.pack(p, bt, first_pack.code_end(show))
            refused = False
        except SystemExit:
            refused = True
        check(refused == bad, 'first_pack %s %s' % ('refuses' if bad else 'takes', what))


def first(tmp, sdcc_bin):
    """the plain first image of each board, the gate and the packer with faults"""
    for board, chip, last in BOARDS:
        out = os.path.join(tmp, board)
        rc, log = build(sdcc_bin, board, out)
        check(rc == 0, 'make first BOARD=%s (rc %d)%s' % (board, rc, '' if rc == 0 else ': ' + log[-600:]))
        if rc == 0:
            look(board, chip, last, out)
    if not fails:
        gate_faults(tmp, os.path.join(tmp, 'rtd2556t_97'))
        hot_plug(os.path.join(tmp, 'rtd2556t_97'))
        id_fault(tmp, os.path.join(tmp, 'rtd2556t_97'))
    pack_faults(tmp)
    r = subprocess.run(['make', '-s', '-C', ROOT, 'BOARD=rtd2556t_97'], capture_output=True, text=True)
    check(r.returncode != 0 and 'a first image only' in r.stderr, 'a full image for the board without its files is refused')


def full_link(tmp, sdcc_bin):
    """make link: the full firmware of the board that has a first image only, release and DEBUG"""
    window = board_spec.xram_link(ROOT, 'rl6432')
    for debug in '01':
        what = 'make link BOARD=rtd2556t_97 DEBUG=' + debug
        b = os.path.join(ROOT, 'build', 'rtd2556t_97' + ('-debug' if debug == '1' else ''))
        r = subprocess.run(['make', '-s', '-C', ROOT, 'link', 'BOARD=rtd2556t_97', 'DEBUG=' + debug, 'SDCC_BIN=' + sdcc_bin],
                           capture_output=True, text=True)
        check(r.returncode == 0, '%s (rc %d)%s' % (what, r.returncode, '' if r.returncode == 0 else ': ' + r.stderr[-600:]))
        if r.returncode:
            continue
        xdata = [a for n, a in linkcheck.areas(os.path.join(b, 'link', 'silma.map')).items()
                 if a[1] and 'REL' in a[2] and 'XDATA' in a[2]]
        check(xdata and all(window[0] <= a and a + s - 1 <= window[1] for a, s, _ in xdata), what + ': XDATA inside the window')
        with open(os.path.join(b, 'link', 'silma.noi')) as fh:
            syms = {ln.split()[1]: int(ln.split()[2], 0) for ln in fh if ln.startswith('DEF ')}
        with open(os.path.join(b, 'link', 'silma.map')) as fh:       # its data names only: a code address may be the same number
            data = {m[2]: int(m[1], 16) for m in (re.match(r'D:\s+([0-9A-F]{8})\s+(\S+)', ln) for ln in fh) if m}
        arena = data.get('_work_arena', 0)
        inside = [n for n, a in data.items() if n != '_work_arena' and arena <= a < arena + ARENA and n.startswith('_')]
        check(window[0] <= arena and arena + ARENA - 1 <= window[1] and not inside, what + ': the work arena inside the window, alone at its place %s' % inside)
        check('_silma_boot_marker' not in syms, what + ': no boot marker')
        pins = set()
        for path in glob.glob(os.path.join(b, 'obj', '*.lst')):
            with open(path, errors='replace') as fh:
                pins |= {int(m, 16) for m in re.findall(r'\bmov\s+dptr,#0x(FE[0-4][0-9A-F])\b', fh.read(), re.I)}
        check(pins == T_PINS, what + ': no port pin but this board\'s: %s' % sorted(map(hex, pins ^ T_PINS)))
        check(not os.path.exists(os.path.join(b, 'out')), what + ': no packed image')
        trial_gates(debug, sdcc_bin)


def trial_gates(debug, sdcc_bin):
    """make trial: the gates that read this board's own facts (the source gates run with every build of the first board)"""
    what = 'make trial BOARD=rtd2556t_97 DEBUG=' + debug
    r = subprocess.run(['make', '-s', '-C', ROOT, 'trial', 'BOARD=rtd2556t_97', 'DEBUG=' + debug, 'SDCC_BIN=' + sdcc_bin],
                       capture_output=True, text=True, env=dict(os.environ, SILMA_GATES_ONLY=' '.join(T_GATES)))
    res = dict(re.findall(r'^  (\w+) +(PASS|FAIL) ', r.stdout, re.M))
    check(set(res) == {'threads', *T_GATES} and set(res.values()) == {'PASS'}, '%s: gates %s%s' % (
        what, res, '' if 'FAIL' not in r.stdout else '\n' + r.stdout[-3000:]))


def learn(tmp, sdcc_bin):
    """the learner: no pin of a board, one function that writes a pin it is told of, and nothing else moves one"""
    out = os.path.join(tmp, 'learn')
    rc, log = build(sdcc_bin, 'pcb800869', out, 'LEARN=1')
    check(rc == 0, 'make first LEARN=1 (rc %d)%s' % (rc, '' if rc == 0 else ': ' + log[-600:]))
    if rc:
        return
    look('pcb800869', 'rl6492', 0x7000, out)
    man = json.load(open(os.path.join(out, 'manifest.json')))
    check(man.get('learn') is True and man['name'] == 'first-learn-pcb800869', 'learn: the manifest says so')
    rows = open(os.path.join(ROOT, 'spec', 'learn', 'writes.tsv')).read()
    tables = [os.path.join(ROOT, 'spec', 'first', 'writes.tsv'), os.path.join(ROOT, 'spec', 'learn', 'writes.tsv')]
    check(gate(out, 'rl6492', *tables)[0] == 0, 'learn: the gate passes with its table')
    rc, log = gate(out, 'rl6492', tables[0])
    check(rc == 1 and all(x in log for x in ('_pin_put', 'port 0xB0 written', '0x9DA4', 'step table seq_aux_phy')),
          'learn: the gate stops without its table')
    # the pins the image names itself: those of the eDP port, the regulator of power group A and the lines of the key converter
    # (as its inputs only), none of the board
    own = {0x1000 + n for n in list(range(0x20, 0x2A)) + [0x36, 0x37, 0x38, 0x3A, 0x3B, 0x3C, 0x3D]}
    named = {int(a, 16) for ln in rows.split('\n') for a in re.findall(r'P10:(0x10[0-9A-F]{2})', ln)}
    check(named <= own and 'MCU:0xFE07' in rows and rows.count('MCU:0xFE') == 1, 'learn: its table names the pins of the chip only')
    m = 'loader_learn_panel'
    for what, code, expect in (('a pin of a board', movx(0x1031, 0x01), '0x1031-0x1031 is in no row'),
                               ('the latch of a pin', movx(0xFE21, 0x01), '0xFE21-0xFE21 is in no row'),
                               ('a lane pin as an output', movx(0x1020, 0x01), 'not a value of the row'),
                               ('a button line as an output', movx(0x103B, 0x01), 'not a value of the row'),
                               ('a panel address no request has', movx(0x9DA6, 0x60), 'not a value of the row'),
                               ('a panel address block no request has', movx(0x9DA5, 0x03), 'not a value of the row'),
                               ('a panel command no request has', movx(0x9DA4, 0x00), 'not a value of the row'),
                               ('a pin by its number elsewhere', '\tmov\tdpl,r2\n\tmov\tdph,#0x10\n\tmovx\t@dptr,a\n', '0x1000-0x10FF is in no row'),
                               ('a port register', '\torl\t0x90,a\n', 'port 0x90 written')):
        d = os.path.join(tmp, 'learn-fault')
        shutil.rmtree(d, ignore_errors=True)
        shutil.copytree(out, d)
        p = os.path.join(d, 'obj', m + '.asm')
        text = open(p).read()
        new = re.sub(r'^(_learn_ask:\n)', lambda x: x.group(1) + code, text, flags=re.M)
        open(p, 'w').write(new)
        rc, log = gate(d, 'rl6492', *tables)
        check(new != text and rc == 1 and expect in log, 'learn: the gate stops on %s' % what)
        shutil.rmtree(d)
    asm = open(os.path.join(out, 'obj', 'loader_first_main.asm')).read().split('_silma_main:')[1]
    calls = re.findall(r'\blcall\s+(\w+)', asm)
    check(calls.index('_learn_restore') < calls.index('_status_init'), 'learn: the pins of a table before anything else')
    # the native write to the panel: one function of the whole image has it, and its addresses are constants
    wr = []
    for f in sorted(n for n in os.listdir(os.path.join(out, 'obj')) if n.endswith('.asm')):
        fn, last = '', ['', '']
        for ln in (x.split(';')[0].strip().lower() for x in open(os.path.join(out, 'obj', f))):
            fn = ln[:-1] if re.match(r'_\w+:$', ln) else fn
            if ln.startswith('movx\t@dptr,a') and '0x9da4' in last[0] and last[1].endswith('#0x80'):
                wr.append((f, fn))
            if ln.startswith('mov\tdptr,'):
                last[0] = ln
            elif ln.startswith('mov\ta,'):
                last[1] = ln
    check(wr == [('loader_learn_link.asm', '_first_link_request')], 'learn: native writes only in first_link_request(): %r' % wr)
    put = open(os.path.join(ROOT, 'loader', 'learn_pins.c')).read()
    check(put.count('reg_wr(') == 2 and put.count('static void pin_put') == 1, 'learn: two register writes, both in pin_put()')
    rc, log = build(sdcc_bin, 'rtd2556t_97', os.path.join(tmp, 'no'), 'LEARN=1')
    check(rc != 0 and 'only the RTD2556VD' in log, 'learn: refused for another chip')


PARTS = {'full-link': full_link, 'first': first, 'core': core, 'look': panel_look, 'link': link_look, 'colour': colour_look, 'hold': hold, 'light': light,
         'input': input_look, 'show': show_look, 'show-light': show_light, 'learn': learn}


def main():
    if len(sys.argv) < 2 or set(sys.argv[2:]) - set(PARTS):
        sys.exit(__doc__)
    tmp = tempfile.mkdtemp(prefix='test_first_')
    try:
        for name in sys.argv[2:] or PARTS:
            PARTS[name](tmp, sys.argv[1])
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == '__main__':
    main()
    print('%s: test_first (%d failures)' % ('FAIL' if fails else 'PASS', fails))
    sys.exit(1 if fails else 0)
