#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: the trial image of tools/pack.py (docs/porting-guide.md, "The trial image") on made-up links, and the empty
step tables that a stand-in defines (tools/gates/seqsites.py):
  * a build with stand-in files is packed with --trial only, and a chip without a boot marker too
  * a trial image is one file for the emulator with the common area in every bank, and trial.json; no bank file, sector
    list, write plan or manifest, so nothing that a writer takes
  * a sector the board protects refuses a trial image as it refuses any other
  * a stand-in's table with nothing but the end mark is a table without rows; one with a row is not
"""
import json, os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [os.path.join(ROOT, 'tools', 'gates')]
import seqsites  # noqa: E402

PACK = os.path.join(ROOT, 'tools', 'pack.py')
CODE = bytes([0x02, 0x01, 0x00]) + bytes(range(3, 256))
TILES = b'\x5a' * 64
T_BOARD = ('--chip', 'rl6432', '--board', 'rtd2556t_97')
FIRST = ('--chip', 'rl6492', '--board', 'pcb800869')
fails = 0


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


def ihx(path, chunks):
    """chunks: {address: up to 65535 bytes of one bank} -> Intel HEX"""
    with open(path, 'w') as fh:
        for addr, data in sorted(chunks.items()):
            recs = [bytes([2, 0, 0, 4, addr >> 24, (addr >> 16) & 0xFF])]
            for k in range(0, len(data), 16):
                a = (addr + k) & 0xFFFF
                recs.append(bytes([len(data[k:k + 16]), a >> 8, a & 0xFF, 0]) + data[k:k + 16])
            for rec in recs:
                fh.write(':%s%02X\n' % (rec.hex().upper(), -sum(rec) & 0xFF))
        fh.write(':00000001FF\n')


def pack(target, *args, chunks=None, env=None):
    """-> (exit status, messages, {file name: bytes} of the output folder)"""
    with tempfile.TemporaryDirectory() as d:
        src, out, skipped = (os.path.join(d, n) for n in ('a.ihx', 'out', 'skipped.tsv'))
        ihx(src, chunks or {0x0000: CODE, 0x28000: TILES})
        with open(skipped, 'w') as fh:
            fh.write('chipcompile\tnot for this build\n')
        r = subprocess.run([sys.executable, PACK, '--ihx', src, '--out', out, '--name', 'x', '--build-id', '0x12345678u',
                            '--common-end', '0x6FFF', '--skipped', skipped, '--variant', 'debug=0', *target, *args],
                           capture_output=True, text=True, env=dict(os.environ, **(env or {})))
        files = {}
        for n in os.listdir(out) if os.path.isdir(out) else ():
            with open(os.path.join(out, n), 'rb') as fh:
                files[n] = fh.read()
        return r.returncode, r.stderr, files


rc, err, files = pack(T_BOARD, '--trial', '--stand-in', 'b.c', 'a.c')
check(rc == 0 and sorted(files) == ['OFL.txt', 'trial.json', 'x-emulator.bin'], 'a trial image: %s %s' % (sorted(files), err))
if rc == 0:
    img, info = files['x-emulator.bin'], json.loads(files['trial.json'])
    check(len(img) == 0x100000 and img[:0x100] == CODE and img[0x28000:0x28040] == TILES, 'the linked bytes at their places')
    check(img[0x20000:0x27000] == img[:0x7000] and img[0x7000:0x7002] == b'\xff\xff', 'the common area in bank 2, no boot marker')
    check(img[0x10000:0x20000] == b'\xff' * 0x10000, 'a bank the link does not fill stays blank')
    check(info['stand_ins'] == ['a.c', 'b.c'] and info['gates_skipped'] == {'chipcompile': 'not for this build'} and
          info['build_id'] == '0x12345678' and info['banks'] == [0, 2], 'trial.json: %r' % info)

for what, target, args, word in (
        ('stand-ins without --trial', FIRST, ('--stand-in', 'a.c'), 'stand-in'),
        ('no boot marker without --trial', T_BOARD, (), 'boot marker'),
        ('a marker for a chip without one', T_BOARD, ('--trial', '--marker', '0x7000=55AA'), 'starts without'),
        ('a trial image on a base image', T_BOARD, ('--trial', '--base', PACK), 'base image'),
        ('a trial image of layout l1b', FIRST, ('--trial', '--layout', 'l1b'), 'layout l0')):
    rc, err, files = pack(target, *args)
    check(rc != 0 and word in err and not files, '%s: refused with %r, nothing written: %s %s' % (what, word, err, sorted(files)))
rc, err, files = pack(T_BOARD, '--trial', env={'SILMA_BASE_IMAGE': PACK})
check(rc != 0 and not files, 'a base image from the environment is refused for a trial image too')
rc, err, files = pack(FIRST, '--stand-in')
check(rc == 0 and 'manifest.json' in files and 'x-bank0.bin' in files, 'an empty list of stand-ins changes nothing: ' + err)
rc, err, files = pack(FIRST, '--trial', chunks={0x0000: CODE, 0x5F000: b'\x01'})
check(rc != 0 and not files, 'a byte in the key sector refuses a trial image')

with tempfile.TemporaryDirectory() as d:
    os.makedirs(os.path.join(d, 'ip', 'x'))
    with open(os.path.join(d, 'ip', 'x', 'x_new.c'), 'w') as fh:
        fh.write('SEQ_CODE const uint8_t seq_x_off[] = { SEQ_OP_END };\n'
                 'SEQ_CODE const uint8_t seq_x_on[] = { SEQ_OP_W, 0x01, 0x02, SEQ_OP_END };\n')
    check(seqsites.empty(d) == {'x_off'}, 'only a table with nothing but the end mark is empty: %s' % seqsites.empty(d))
print('%s: test_pack_trial (%d failures)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
