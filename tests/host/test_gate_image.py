#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/gates/gate_image.py rules BANK5 and BANKS (docs/banking.md "Bank 5", spec/image.md BK5) on
made-up linker outputs and the real budget.toml: code bank 5 bytes inside [areas] bank5_start..bank5_end pass;
a byte in the board's HDCP key sector 0x5F000 (hw/boards/pcb800869.conf, never written), a byte below
bank5_start, a bank 6 byte outside bank6_start..bank6_end and a byte at 0x80000 and up (above code bank 7,
"Bank 7") fail; a bank 5 that holds more bytes than its budget fails; an image
without bank 5 bytes says so and passes. Rule CODE: a release image is measured whole, all banks together and without the
menu's pictures, against the number of its board; a DEBUG image by its bytes in bank 0. Rule DATA: IDATA (ISEG) inside budget [idata] start..0xFF passes, ISEG
in the stack (from 0x80) or past 0xFF fails."""
import binascii, os, subprocess, sys, tempfile, tomllib

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GATE = os.path.join(ROOT, 'tools', 'gates', 'gate_image.py')
BUDGET = os.path.join(ROOT, 'budget.toml')
fails = 0


def ihx(addrs):
    """Intel HEX of one byte at each address of @addrs (type 04 records for the upper 16 address bits): 0x00, or the values of a dict"""
    data = addrs if isinstance(addrs, dict) else {}
    out, upper = [], None
    for a in sorted(addrs):
        if a >> 16 != upper:
            upper = a >> 16
            rec = bytes([2, 0, 0, 4, upper >> 8, upper & 0xFF])
            out.append(':' + (rec + bytes([-sum(rec) & 0xFF])).hex().upper())
        rec = bytes([1, (a >> 8) & 0xFF, a & 0xFF, 0, data.get(a, 0)])
        out.append(':' + (rec + bytes([-sum(rec) & 0xFF])).hex().upper())
    return '\n'.join(out + [':00000001FF']) + '\n'


def area_map(areas):
    out = []
    for nm, (a, s, fl) in areas.items():
        out += ['Area                                    Addr        Size        Decimal Bytes (Attributes)',
                '--------------------------------        ----        ----        ------- ----- ------------',
                '%-32s    %08X    %08X =    %8d. bytes (%s)' % (nm, a, s, s, fl), '']
    return '\n'.join(out)


def run(addrs, areas=None, layout=None, xram=None, marker=None, first=0x00, noi='', debug='0', board='pcb800869', rels=None):
    """gate_image over a map of @areas (default empty) and an image that holds a byte at each of @addrs plus a small
    bank 0, whose first byte is @first; @rels = the linked modules {name: text of its .rel}"""
    with tempfile.TemporaryDirectory() as d:
        open(os.path.join(d, 'img.map'), 'w').write(area_map(areas or {}))
        with open(os.path.join(d, 'img.noi'), 'w') as fh:
            fh.write(noi)
        rec = bytes([1, 0, 0, 0, first])
        with open(os.path.join(d, 'img.ihx'), 'w') as fh:
            fh.write(':%s%02X\n' % (rec.hex().upper(), -sum(rec) & 0xFF) + ihx({**dict.fromkeys(range(0x0001, 0x0100), 0), **(addrs if isinstance(addrs, dict) else dict.fromkeys(addrs, 0))}))
        obj = os.path.join(d, 'obj')
        os.mkdir(obj)
        for name, text in (rels or {}).items():
            with open(os.path.join(obj, name + '.rel'), 'w') as fh:
                fh.write(text)
        p = subprocess.run([sys.executable, GATE, d, 'img', BUDGET, '--debug', debug, '--lab', '0', '--board', board, '--obj', obj,
                            '--report', os.path.join(d, 'r.txt')] + (['--layout', layout] if layout else []) +
                           (['--xram', xram] if xram else []) + (['--marker', marker] if marker else []),
                           capture_output=True, text=True)
        rep = open(os.path.join(d, 'r.txt')).read() if os.path.exists(os.path.join(d, 'r.txt')) else p.stderr
        return p.returncode, rep


def check(cond, what):
    global fails
    if not cond:
        fails += 1
        print('FAIL', what)


def fails_of(rep, tag):
    return [l for l in rep.splitlines() if l.startswith('FAIL ' + tag)]


rc, rep = run([0x58000, 0x58001, 0x5EFFF])
check(rc == 0 and not fails_of(rep, '') and 'INFO BANK5    0x58000-0x5EFFF, 3 bytes' in rep,
      'bank 5 bytes from bank5_start up to 0x5EFFF pass: %r' % rep)
rc, rep = run([])
check(rc == 0 and 'no bank 5 bytes in this image' in rep, 'an image without bank 5 bytes passes: %r' % rep)
rc, rep = run([0x58000, 0x5F000])
check(rc == 1 and len(fails_of(rep, 'BANK5')) == 1 and '1 byte(s) outside 0x58000-0x5EFFF (first at 0x5F000)' in rep,
      'a byte in the HDCP key sector 0x5F000 fails BANK5: %r' % rep)
rc, rep = run([0x5FFFF])
check(rc == 1 and len(fails_of(rep, 'BANK5')) == 1 and 'outside 0x58000-0x5EFFF (first at 0x5FFFF)' in rep,
      'the last byte below 0x60000 fails: %r' % rep)
rc, rep = run([0x57FFF])
check(rc == 1 and len(fails_of(rep, 'BANK5')) == 1 and 'outside 0x58000-0x5EFFF (first at 0x57FFF)' in rep,
      'a byte below bank5_start fails: %r' % rep)
rc, rep = run([0x58000, 0x60000])
check(rc == 1 and fails_of(rep, 'BANK6') and 'outside 0x68000-0x6FDFF (first at 0x60000)' in rep
      and not fails_of(rep, 'BANK5'), 'a byte at 0x60000 (bank 6, below bank6_start) fails BANK6, not BANK5: %r' % rep)
rc, rep = run([0x58000, 0x68000])
check(rc == 0 and not fails_of(rep, 'BANK6'), 'bank 5 and bank 6 bytes inside their areas pass: %r' % rep)
rc, rep = run([0x58000, 0x80000])
check(rc == 1 and fails_of(rep, 'BANKS') and 'above code bank 7 (first at 0x80000)' in rep
      and not fails_of(rep, 'BANK5'), 'a byte at 0x80000 fails BANKS, not BANK5: %r' % rep)
# code bank 7 (docs/banking.md "Bank 7"): flash bank 7 in layout l0, flash bank 8 in l1b (measured on the l0 address)
rc, rep = run([0x78000, 0x7FDFF])
check(rc == 0 and 'INFO BANK7    0x78000-0x7FDFF, 2 bytes' in rep, 'l0: code bank 7 bytes in flash bank 7 pass: %r' % rep)
rc, rep = run([0x58000, 0x70000])
check(rc == 1 and fails_of(rep, 'BANK7') and 'outside 0x78000-0x7FDFF (first at 0x70000)' in rep,
      'l0: a byte below bank7_start fails BANK7: %r' % rep)
rc, rep = run([0x88000, 0x8FDFF], layout='l1b')
check(rc == 0 and 'INFO BANK7    0x78000-0x7FDFF, 2 bytes' in rep, 'l1b: code bank 7 bytes in flash bank 8 pass: %r' % rep)
# layout l1b: every code bank may begin at 0x7000 and is whole, bank 5 included (UP.R.LOW); layout l0 has neither
rc, rep = run([0x87000, 0x67000, 0x6FDFF], layout='l1b')
check(rc == 0 and '0x77000' in rep and '0x5FDFF' in rep, 'l1b: code banks from 0x7000, bank 5 to 0xFDFF: %r' % rep)
rc, rep = run([0x86FFF], layout='l1b')
check(rc == 1 and 'outside 0x77000-0x7FDFF' in rep, 'l1b: a byte below 0x7000 fails: %r' % rep)
rc, rep = run([0x77000])
check(rc == 1 and 'outside 0x78000-0x7FDFF' in rep, 'l0: code at 0x7000 of a bank fails: %r' % rep)
rc, rep = run([0x98000], layout='l1b')
check(rc == 1 and fails_of(rep, 'BANKS') and 'above code bank 7 (first at 0x88000)' in rep,
      'l1b: a byte in flash bank 9 fails BANKS: %r' % rep)
rc, rep = run(range(0x58000, 0x5F000))
check(rc == 0 and 'WARN BANK5' in rep and 'above 85 % of the bank 5 budget 28672' in rep,
      'a full bank 5 (28672 bytes) passes with the 85 %% warning: %r' % rep)
rc, rep = run(range(0x58000, 0x5F001))
check(rc == 1 and 'exceed the bank 5 budget of 28672' in rep and 'first at 0x5F000' in rep,
      'one byte past a full bank 5 fails the budget and the area: %r' % rep)
# CODE: the whole release image against the number of its board; 256 bytes of every image here are the small bank 0
with open(BUDGET, 'rb') as fh:
    BUD = tomllib.load(fh)
LIMIT, BELOW = BUD['image']['limit_bytes']['pcb800869'], BUD['image']['warn_below_bytes']
BANKS = [a for n in (1, 2, 3, 4, 6, 7) for a in range(n * 0x10000 + 0x8000, n * 0x10000 + 0xFE00)] + list(range(0x58000, 0x5F000)) + \
    list(range(0x8000, 0xFE00))
TILES = {'ip_osd_osd_tiles': 'A CSEG size 0 flags 0 addr 0\nA BANK2 size 3E8 flags 0 addr 0\n', 'ip_osd_osd_bar': 'A BANK5 size 7D0 flags 0 addr 0\n'}
for what, n, kw, want, say in (
        ('one byte under the warning', LIMIT - BELOW, {}, 0, None), ('in the last bytes', LIMIT - BELOW + 1, {}, 0, 'WARN CODE     %d bytes is less than' % (LIMIT - BELOW + 1)),
        ('at the limit', LIMIT, {}, 0, 'WARN CODE'), ('past it', LIMIT + 1, {}, 1, 'FAIL CODE     %d bytes exceed the whole release image' % (LIMIT + 1)),
        ('the pictures are not code', LIMIT + 1, {'rels': TILES}, 0, '%d bytes of code and 1000 of the menu' % (LIMIT - 999)),
        ('a board without a number', LIMIT + 1, {'board': 'other'}, 0, 'has no row for the board other'),
        ('a DEBUG image', LIMIT + 1, {'debug': '1'}, 0, 'of DEBUG bank 0 budget')):
    # (a DEBUG image fills the banks and leaves bank 0 small)
    rc, rep = run([a for a in BANKS if a > 0xFFFF][:n - 256] if 'debug' in kw else BANKS[:n - 256], **kw)
    code = [ln for ln in rep.splitlines() if ln[5:9] == 'CODE' and ln[:4] in ('WARN', 'FAIL')]
    check(rc == want and (say in rep if say else not code), 'whole image, %s: rc %d %r' % (what, rc, [ln for ln in rep.splitlines() if 'CODE' in ln]))
rc, rep = run(range(0x100, BUD['code']['milestone_debug_bytes'] + 1), debug='1')
check(rc == 1 and 'exceed the DEBUG bank 0 budget' in rep, 'a DEBUG image past its number in bank 0: %r' % rep)
# DATA: IDATA above the stack
rc, rep = run([], {'DSEG': (0x08, 0x40, 'REL,CON'), 'ISEG': (0xE8, 0x07, 'REL,CON')})
check(rc == 0 and not fails_of(rep, 'DATA') and 'IDATA 7 bytes' in rep, 'ISEG at 0xE8 passes: %r' % rep)
rc, rep = run([], {'ISEG': (0x80, 0x02, 'REL,CON')})
check(rc == 1 and len(fails_of(rep, 'DATA')) == 1 and 'not inside budget [idata]' in rep,
      'ISEG in the stack fails DATA: %r' % rep)
rc, rep = run([], {'ISEG': (0xE8, 0x19, 'REL,CON')})
check(rc == 1 and len(fails_of(rep, 'DATA')) == 1, 'ISEG past 0xFF fails DATA: %r' % rep)
# XRAM: the chip's linker window (--xram)
for xram, size, want in ((None, 0x1500, 0), (None, 0x1501, 1), ('0xE800:0xF6FF', 0xF00, 0), ('0xE800:0xF6FF', 0xF01, 1)):
    rc, rep = run([], {'XSEG': (0xE800, size, 'REL,CON,XDATA')}, xram=xram)
    check(rc == want and len(fails_of(rep, 'XRAM')) == want, 'XSEG of %d bytes in the window %s: %r' % (size, xram, rep))
rc, rep = run([], {'XSEG': (0xE800, 0x10, 'REL,CON,XDATA')}, xram='0xE900:0xF6FF')
check(rc == 1 and 'expected 0xE900' in rep, 'XSEG below the window fails XRAM: %r' % rep)
# the shared frames (tools/frame_overlay.py) lie right behind XSEG and count
for at, size, say in ((0xEC00, 0xB00, None), (0xEC00, 0xB01, 'PSEG + XSEG + XFRAME 3841 bytes, limit 3840'), (0xEC10, 0x40, 'expected 0xEC00')):
    rc, rep = run([], {'XSEG': (0xE800, 0x400, 'REL,CON,XDATA'), 'XFRAME': (at, size, 'REL,OVR,XDATA')}, xram='0xE800:0xF6FF')
    check(rc == (say is not None) and (say or 'XFRAME 0xEC00 + 2816 bytes') in rep, 'XFRAME of %d bytes at 0x%04X: %r' % (size, at, rep))
# a chip that starts without a boot marker: address 0 holds a jump and nothing reserves the marker's place
rc, rep = run([], marker='none', first=0x02)
check(rc == 0 and 'INFO BOOTMARK none' in rep, 'no marker, a jump at 0 passes: %r' % rep)
rc, rep = run([], marker='none', first=0x00)
check(rc == 1 and 'no jump at address 0' in rep, 'no marker and no jump at 0 fails: %r' % rep)
rc, rep = run([], marker='none', first=0x02, noi='DEF _silma_boot_marker 0x7000\n')
check(rc == 1 and '_silma_boot_marker is linked' in rep, 'the reserve symbol without a marker fails: %r' % rep)
# PANEL: the data of the panel at the end of the common area
body = b'SP\x01\x10' + bytes(range(10))
block = dict(enumerate(body + binascii.crc_hqx(body, 0xFFFF).to_bytes(2, 'little'), 0x6F00))
NOI = 'DEF _panel 0x6F00\n'
rc, rep = run(block, noi=NOI)
check(rc == 0 and 'INFO PANEL    0x6F00-0x6F0F' in rep, 'a good block passes: %r' % rep)
for what, mem, noi, word in (('a changed byte', {**block, 0x6F08: 0x55}, NOI, 'no good head'),
                             ('no head', {**block, 0x6F00: 0xFF}, NOI, 'no good head'),
                             ('a hole', {k: v for k, v in block.items() if k != 0x6F05}, NOI, 'no good head'),
                             ('a byte behind it', {**block, 0x6F80: 1}, NOI, 'linked behind the block'),
                             ('another place', block, 'DEF _panel 0x6E00\n', 'start at 0x6E00')):
    rc, rep = run(mem, noi=noi)
    check(rc == 1 and len(fails_of(rep, 'PANEL')) == 1 and word in rep, 'the panel\'s block, %s: %r' % (what, rep))
rc, rep = run([], noi='DEF _panel 0xDC00\n')
check(rc == 0 and 'INFO PANEL    no data' in rep, 'a panel in RAM (the learner) passes: %r' % rep)
print('test_gate_image: %s' % ('FAIL' if fails else 'PASS'))
sys.exit(1 if fails else 0)
