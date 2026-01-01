#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: the trial image of tools/pack.py (docs/porting-guide.md, "The trial image") on made-up links, and the empty
step tables that a stand-in defines (tools/gates/seqsites.py):
  * a build with stand-in files is packed with --trial only, and a chip without a boot marker too
  * a trial image is one file for the emulator with the common area in every bank, and trial.json; no bank file, sector
    list, write plan or manifest, so nothing that a writer takes
  * layout l1b: the loader is bank 0, the image lies in the live slot behind it with its header, and the update package beside
    it carries the same image for this board; no loader, one of another length or with other hand-over bytes is refused
  * a sector the board protects refuses a trial image as it refuses any other
  * a stand-in's table with nothing but the end mark is a table without rows; one with a row is not
"""
import json, os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path[:0] = [os.path.join(ROOT, 'tools'), os.path.join(ROOT, 'tools', 'gates')]
import fwpkg  # noqa: E402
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


rc, err, files = pack(T_BOARD, '--panel', '097l1jy12a', '--trial', '--stand-in', 'b.c', 'a.c')
check(rc == 0 and sorted(files) == ['OFL.txt', 'trial.json', 'x-emulator.bin'], 'a trial image: %s %s' % (sorted(files), err))
if rc == 0:
    img, info = files['x-emulator.bin'], json.loads(files['trial.json'])
    check(len(img) == 0x100000 and img[:0x100] == CODE and img[0x28000:0x28040] == TILES, 'the linked bytes at their places')
    check(img[0x20000:0x27000] == img[:0x7000] and img[0x7000:0x7002] == b'\xff\xff', 'the common area in bank 2, no boot marker')
    check(img[0x10000:0x20000] == b'\xff' * 0x10000, 'a bank the link does not fill stays blank')
    check(info['stand_ins'] == ['a.c', 'b.c'] and info['gates_skipped'] == {'chipcompile': 'not for this build'} and
          info['build_id'] == '0x12345678' and info['banks'] == [0, 2] and
          info['panel'] == '097l1jy12a', 'trial.json: %r' % info)

for what, target, args, word in (
        ('stand-ins without --trial', FIRST, ('--stand-in', 'a.c'), 'stand-in'),
        ('no boot marker without --trial', T_BOARD, (), 'boot marker'),
        ('a marker for a chip without one', T_BOARD, ('--trial', '--marker', '0x7000=55AA'), 'starts without'),
        ('a trial image on a base image', T_BOARD, ('--trial', '--base', PACK), 'base image'),
        ('a trial image of layout l1b without its loader', T_BOARD, ('--trial', '--layout', 'l1b'), 'loader')):
    rc, err, files = pack(target, *args)
    check(rc != 0 and word in err and not files, '%s: refused with %r, nothing written: %s %s' % (what, word, err, sorted(files)))

# the image with the analog input (make trial PARTS=-usb-c,+vga): its port is a test description, marked as a stand-in, so what the Makefile
# hands to --stand-in for that image is never empty and no file for a flash comes out
PORT = 'tests/host/boards/vga_emu/vga_cfg.h'
with open(os.path.join(ROOT, PORT), encoding='utf-8') as fh:
    check('STAND-IN' in fh.read(), PORT + ' is marked as a stand-in')
r = subprocess.run(['make', '-s', '--no-print-directory', '-C', ROOT, 'PARTS=-usb-c,+vga', 'stand-ins'], capture_output=True, text=True)
check(r.returncode == 0 and PORT in r.stdout.split(), 'make PARTS=-usb-c,+vga names the port as a stand-in: %r %s' % (r.stdout, r.stderr[-200:]))
rc, err, files = pack(FIRST, '--stand-in', PORT, '--marker', '0x7000=55AA')
check(rc != 0 and 'stand-in' in err and not files, 'an image with the port is refused for a flash, nothing written: ' + err)

rc, err, files = pack(T_BOARD, '--trial', env={'SILMA_BASE_IMAGE': PACK})
check(rc != 0 and not files, 'a base image from the environment is refused for a trial image too')
rc, err, files = pack(FIRST, '--stand-in')
check(rc == 0 and 'manifest.json' in files and 'x-bank0.bin' in files, 'an empty list of stand-ins changes nothing: ' + err)
rc, err, files = pack(FIRST, '--trial', chunks={0x0000: CODE, 0x5F000: b'\x01'})
check(rc != 0 and not files, 'a byte in the key sector refuses a trial image')

HAND = bytes([0xF0]) + bytes(7)         # the hand-over bytes at 0x0078 (spec/update/boot.md UP.B.HAND)
MAIN = CODE[:0x78] + HAND + CODE[0x80:]
LINK = {0x0000: MAIN, 0x18000: b'\x22' * 48, 0x38000: TILES, 0x88000: b'\x33' * 16}
LOADER = b'\x02\x00\x80' + b'\xff' * 0x75 + HAND + b'\xff' * 0xFF80
with tempfile.TemporaryDirectory() as d:
    def l1b(loader, chunks=LINK):
        at = os.path.join(d, 'loader.bin')
        with open(at, 'wb') as fh:
            fh.write(loader)
        return pack(T_BOARD, '--trial', '--layout', 'l1b', '--loader', at, chunks=chunks)
    rc, err, files = l1b(LOADER)
    check(rc == 0 and sorted(files) == ['OFL.txt', 'trial.json', 'x-emulator.bin', 'x.slmp'], 'a trial image of layout l1b: %s %s' % (sorted(files), err))
    if rc == 0:
        img, info = files['x-emulator.bin'], json.loads(files['trial.json'])
        hdr, lay = fwpkg.parse_header(img[0x10000:0x20000], fwpkg.F['hdr_at']), fwpkg.layout('rtd2556t_97')
        pkg = fwpkg.parse(files['x.slmp'], lay)
        check(img[:0x10000] == LOADER and img[0x10000:0x10100] == MAIN and img[0x18000:0x18030] == LINK[0x18000], 'the loader, the home bank')
        check(img[0x80000:0x80100] == MAIN and img[0x88000:0x88010] == LINK[0x88000] and img[0x90000:] == b'\xff' * 0x70000, 'code bank 7')
        check((hdr['board'], hdr['chip']) == (2, 2) and pkg['image']['id'] == hdr['id'] and info['slmp_id'] == '%08X' % hdr['id'],
              'the package holds the image of the header, for this board')
        check(info['layout'] == 'l1b' and info['banks'] == [0, 1, 3, 8] and info['package']['bytes'] == len(files['x.slmp']), 'trial.json: %r' % info)
    for what, loader, word in (('a short loader', LOADER[:-1], 'expected 65536'),
                               ('other hand-over bytes', LOADER[:0x79] + b'\x01' + LOADER[0x7A:], 'hand-over')):
        rc, err, files = l1b(loader)
        check(rc != 0 and word in err and not files, '%s: refused with %r: %s' % (what, word, err))
    rc, err, files = l1b(LOADER, {**LINK, 0x98000: b'\x01'})
    check(rc != 0 and not files, 'a byte above the live slot refuses a trial image')

with tempfile.TemporaryDirectory() as d:
    os.makedirs(os.path.join(d, 'ip', 'x'))
    with open(os.path.join(d, 'ip', 'x', 'x_new.c'), 'w') as fh:
        fh.write('SEQ_CODE const uint8_t seq_x_off[] = { SEQ_OP_END };\n'
                 'SEQ_CODE const uint8_t seq_x_on[] = { SEQ_OP_W, 0x01, 0x02, SEQ_OP_END };\n')
    check(seqsites.empty(d) == {'x_off'}, 'only a table with nothing but the end mark is empty: %s' % seqsites.empty(d))
print('%s: test_pack_trial (%d failures)' % ('FAIL' if fails else 'PASS', fails))
sys.exit(1 if fails else 0)
