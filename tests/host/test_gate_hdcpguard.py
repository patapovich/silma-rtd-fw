#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/gates/gate_hdcpguard.py on synthetic images and objects: each check fails on its fault and passes
on a clean input. The facsimile values used here are the PUBLIC FACSIMILE values Table A-1 (the gate's
own list); no device key."""
import os, pathlib, sys, tempfile

TOOLS = pathlib.Path(__file__).resolve().parents[2] / 'tools'   # the gate and board_spec
sys.path[:0] = [str(TOOLS / 'gates'), str(TOOLS)]
import gate_hdcpguard as g  # noqa: E402

fails = 0


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


def ihx(mem):
    """Intel hex with extended linear address records of {address: byte}."""
    out, ext = [], None
    for a in sorted(mem):
        if a >> 16 != ext:
            ext = a >> 16
            b = bytes([2, 0, 0, 4, ext >> 8, ext & 0xFF])
            out.append(':' + (b + bytes([(-sum(b)) & 0xFF])).hex().upper())
        b = bytes([1, (a >> 8) & 0xFF, a & 0xFF, 0, mem[a]])
        out.append(':' + (b + bytes([(-sum(b)) & 0xFF])).hex().upper())
    return '\n'.join(out + [':00000001FF']) + '\n'


GOOD_ASM = """_hdcp_stream_block:
\tmov\tdptr,#0xff7b
\tmovx\ta,@dptr
\tmov\tdptr,#0x02c1
\tmovx\t@dptr,a
\tinc\tr6
_hdcp_next_ones:
\tmov\tdptr,#0xff7b
\tmovx\ta,@dptr
\tmov\tr7,a
\tclr\tc
\trrc\ta
\tanl\ta,#0x55
\tmov\tdpl,a
\tret
"""

STORE_ASM = """_ksv_valid:
\tmov\tdptr,#0xff7b
\tmovx\ta,@dptr
\tmov\tdptr,#_ksv_valid_b
\tmovx\t@dptr,a
"""

PUSH_ASM = """_x:
\tmov\tdptr,#0xff7b
\tmovx\ta,@dptr
\tpush\tacc
"""

CALL_ASM = """_y:
\tmov\tdptr,#0xff7b
\tmovx\ta,@dptr
\tlcall\t_log_byte
"""


def asm_errs(text, other=None):
    with tempfile.TemporaryDirectory() as d:
        open(os.path.join(d, 'ip_hdcp_hdcp_rx.asm'), 'w').write(text)
        if other:
            open(os.path.join(d, 'svc_other.asm'), 'w').write(other)
        errs = []
        g.k4_stream(errs, d)
        g.k5_readers(errs, d, {})
        return errs


check(asm_errs(GOOD_ASM) == [], 'K4: stream into the download port and a register count pass: %s' % asm_errs(GOOD_ASM))
check(any('K4' in e for e in asm_errs(STORE_ASM)), 'K4: a read port byte stored in XDATA fails')
check(any('K4' in e for e in asm_errs(PUSH_ASM)), 'K4: a read port byte pushed fails')
check(any('K4' in e for e in asm_errs(CALL_ASM)), 'K4: a call with a read port byte held fails')
check(any('K5' in e for e in asm_errs(GOOD_ASM, '_z:\n\tmov\tdptr,#0xff7b\n')), 'K5: another reader fails')
# review 2026-12-16: the bypasses of the first K4
RET_ASM = "_rd:\n\tmov\tdptr,#0xff7b\n\tmovx\ta,@dptr\n\tmov\tdpl,a\n\tret\n"
COPY_ASM = ("_cp:\n\tmov\tdptr,#0xff7b\n\tmovx\ta,@dptr\n\tmov\tr7,a\n\tmov\tdptr,#0x02c1\n\tmovx\t@dptr,a\n"
            "\tmov\tdptr,#_buf\n\tmov\ta,r7\n\tmovx\t@dptr,a\n")
TWO_ASM = ("_two:\n\tmov\tdptr,#0xff7b\n\tmovx\ta,@dptr\n\tmov\tdptr,#0xff7b\n\tmovx\ta,@dptr\n"
           "\tmov\tdptr,#_buf\n\tmovx\t@dptr,a\n")
DPL_ASM = ("_ix:\n\tmov\tdptr,#0xff7b\n\tmovx\ta,@dptr\n\tmov\tr6,a\n\tmov\tdptr,#0x02c1\n\tmov\tdpl,r6\n"
           "\tmovx\t@dptr,a\n")
TAIL_ASM = ("_t:\n\tmov\tdptr,#0xff7b\n\tmovx\ta,@dptr\n\tmov\tdptr,#0x02c4\n\tmovx\t@dptr,a\n\tljmp\t_end\n"
            "_end:\n\tmov\tdptr,#0xff7c\n\tmov\ta,#0x02\n\tmovx\t@dptr,a\n\tret\n")
TAIL_BAD = TAIL_ASM.replace("\tmov\ta,#0x02\n", "")
for name, text in (('a returned byte', RET_ASM), ('a register copy stored later', COPY_ASM),
                   ('the second of two reads stored', TWO_ASM), ('a byte as the address (mov dpl)', DPL_ASM),
                   ('a jump to code that stores A', TAIL_BAD)):
    check(any('K4' in e for e in asm_errs(text)), 'K4: %s fails' % name)
check(asm_errs(TAIL_ASM) == [], 'K4: a jump to code that loads A first passes: %s' % asm_errs(TAIL_ASM))

RANGES = [(0x5F000, 0x1000)]
with tempfile.TemporaryDirectory() as d:
    p = os.path.join(d, 'a.ihx')
    open(p, 'w').write(ihx({0x0000: 0x02, 0x58000: 0x11}))
    e = []
    g.k1_k2_images(e, RANGES, p, None)
    check(e == [], 'K1/K2: a clean image passes: %s' % e)
    open(p, 'w').write(ihx({0x0000: 0x02, 0x5F800: 0x11}))
    e = []
    g.k1_k2_images(e, RANGES, p, None)
    check(any('K1' in x for x in e), 'K1: a byte linked in the key range fails')
    fac = bytes.fromhex(g.FACSIMILE[2])
    open(p, 'w').write(ihx({0x1000 + i: b for i, b in enumerate(fac[::-1])}))
    e = []
    g.k1_k2_images(e, RANGES, p, None)
    check(any('K2' in x for x in e), 'K2: a facsimile KSV (reversed) in the image fails')
    os.remove(p)
    img = bytearray(b'\xff' * 0x100000)
    open(os.path.join(d, 'x-1mb.bin'), 'wb').write(img)
    e = []
    g.k1_k2_images(e, RANGES, None, d)
    check(e == [], 'K1: a 1 MB image with an erased key range passes: %s' % e)
    img[0x5F123] = 0x00
    open(os.path.join(d, 'x-1mb.bin'), 'wb').write(img)
    e = []
    g.k1_k2_images(e, RANGES, None, d)
    check(any('K1' in x for x in e), 'K1: a 1 MB image with a byte in the key range fails')

with tempfile.TemporaryDirectory() as d:
    os.makedirs(os.path.join(d, 'tests', 'data'))
    open(os.path.join(d, 'tests', 'data', 'hdcp_vec.json'), 'w').write('{"ksv": "%s"}\n' % g.FACSIMILE[0])
    open(os.path.join(d, 'tests', 'data', 'hdcp_ok.tsv'), 'w').write('# SYNTHETIC block\nksv\t0f0f0f0f0f\n')
    open(os.path.join(d, 'tests', 'data', 'hdcp_untagged.tsv'), 'w').write('ksv\t0f0f0f0f0f\n')
    e = []
    g.k2_k3_repo(e, d, ['tests/data/hdcp_vec.json', 'tests/data/hdcp_ok.tsv', 'tests/data/hdcp_untagged.tsv'])
    check(any('K2' in x and 'hdcp_vec.json' in x for x in e), 'K2: a facsimile value in a tracked file fails')
    check(any('K3' in x and 'hdcp_untagged' in x for x in e) and not any('hdcp_ok' in x for x in e),
          'K3: untagged HDCP test data fails, SYNTHETIC passes: %s' % e)

print(('FAIL' if fails else 'PASS') + ': test_gate_hdcpguard (%d failures)' % fails)
sys.exit(1 if fails else 0)
