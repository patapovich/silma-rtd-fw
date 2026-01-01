#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of the panel's block as tools/gen_panel.py makes it (spec/edp/panel_block.md), for both boards:

- its bytes are the ones the compiler makes of the generated file
- refused() of the generator and the check of the image (svc/svc_panel_data.c, the real code) say the same of planted values and of
  a few thousand random ones: a file that builds never gives a device that stays dark
- the highest display clock in the chip's header is the one of its file in hw/chips/
- the sum of `make ACCEPT_ID=` is the one of the block with that id"""
import os
import random
import re
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
SHIM = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "port/compiler.h"
#include "lib/panel.h"
#define SILMA_KERNEL_KSHARED_H
#include "lib/records.h"
static volatile uint8_t st_pid[PID_SIZE];
static struct panel_profile blk;
static const struct panel_profile *const own = &panel;
#define panel blk
#include "svc/svc_panel_data.c"
int main(void)
{
	fwrite(own, sizeof(*own), 1, stdout);
	while (fread(&blk, sizeof(blk), 1, stdin) == 1)
		putchar(pnl_data_check());
	return 0;
}
'''
CHILD = r'''
import json, os, sys
sys.path.insert(0, os.path.join(sys.argv[1], 'tools'))
import gen_panel as G
root = sys.argv[1]
text = [G.read(os.path.join(root, p)) for p in (G.HEADER, G.FIELDS)]
g = G.start(*text)[0]
data = g.data(text[0])
top = int(G.CHIP_MAX.search(G.read(os.path.join(root, 'chip', G.TARGET.chip, 'chip_cfg.h'))).group(1))
cases = json.load(sys.stdin)
said = []
for case in cases:
    v = dict(g.vals); v.update(case)
    said.append(G.refused(v, top))
json.dump({'fields': g.fields(text[0]), 'vals': {k: v for k, v in g.vals.items() if isinstance(v, int)}, 'data': data.hex(), 'top': top,
           'chip': G.TARGET.chip, 'said': said, 'accept': G.with_id(data, 0x61B03301).hex()}, sys.stdout)
'''
WIDTH = {'uint8_t': 1, 'uint16_t': 2, 'uint32_t': 4}
# the values that the check looks at, with the bounds on both sides of each
EDGES = {'t_vcc_off_min': (0, 499, 500, 5000, 5001), 't_bl_after_video': (0, 49, 50, 5001), 't_video_after_bl_off': (49, 50),
         't_vcc_settle': (0, 5000, 5001), 't_hpd_timeout': (0, 5001), 't_lt_after_hpd': (0, 5001), 't_vcc_after_idle': (0, 5001),
         'lanes': (0, 1, 2, 3, 4, 5, 8), 'link_rate': (0, 6, 7, 10, 20), 'bpc': (0, 5, 6, 7, 8, 9, 10, 12),
         'h_total': (0, 1, 8191, 8192), 'h_active': (0, 1, 8191), 'h_start': (0, 60000), 'v_total': (0, 1, 8191, 8192, 65535),
         'v_active': (0, 1, 8191), 'v_start': (0, 60000), 'freerun_khz.0': (0, 1, 3, 4, 255), 'freerun_khz.1': (0, 87, 97, 98, 255),
         'freerun_khz.2': (0, 167, 168, 255), 'dh_min': (0, 2048, 8191, 8192), 'dv_min_full': (0, 1536, 1537), 'dv_min_win': (0, 1536, 1537),
         'dh_mult': (0, 1, 8), 'tier.0.dclk_min_khz': (0, 24999, 25000, 999999), 'tier.0.dclk_max_khz': (0, 24999, 999999),
         'tier.0.dh_max': (0, 8191, 8192), 'tier.1.dclk_min_khz': (0, 24999, 25000, 999999), 'tier.1.dclk_max_khz': (0, 999999),
         'tier.1.dh_max': (0, 8191, 8192)}
fails = 0


def check(what, ok, got=''):
    global fails
    print('%s  %s%s' % ('PASS' if ok else 'FAIL', what, '' if ok else '\n      ' + str(got).strip()[-900:]))
    fails += 0 if ok else 1


def crc(data):
    c = 0xFFFF
    for b in data:
        c ^= b << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021 if c & 0x8000 else c << 1) & 0xFFFF
    return c


def block(fields, vals, size):
    out = b''
    for name, typ in fields:
        n = size if name == 'size' else crc(out) if name == 'sum' else vals[name]
        out += n.to_bytes(WIDTH[typ], 'little')
    return out


def ask(board, cases):
    import json
    env = dict({k: v for k, v in os.environ.items() if not k.startswith('SILMA_')}, SILMA_BOARD=board)
    r = subprocess.run([sys.executable, '-c', CHILD, ROOT], input=json.dumps(cases), capture_output=True, text=True, env=env, cwd=ROOT)
    if r.returncode:
        sys.exit('test_panel_data: the generator for %s: %s' % (board, r.stderr[-900:]))
    return json.loads(r.stdout)


def clock_of(family):
    """the MHz of the line `display clock` in the chip file of this family"""
    at = os.path.join(ROOT, 'hw', 'chips')
    for name in sorted(os.listdir(at)):
        with open(os.path.join(at, name), encoding='utf-8') as f:
            text = f.read()
        if re.search(r'^family *= *%s$' % family, text, re.M):
            return re.search(r'^display clock *= *up to ([\d.]+) MHz', text, re.M).group(1)
    sys.exit('test_panel_data: no file of hw/chips/ for ' + family)


def cases_for(rng):
    out = [{k: v} for k, vs in EDGES.items() for v in vs]
    names = list(EDGES)
    for _ in range(3000):
        out.append({k: rng.choice(EDGES[k]) if rng.random() < 0.7 else rng.randrange(256 if k in ('lanes', 'link_rate', 'bpc', 'dh_mult') or
                    k.startswith('freerun') else 9000) for k in rng.sample(names, rng.randrange(1, 4))})
    return out


def one(board, chip, tmp):
    cases = cases_for(random.Random(1))
    g = ask(board, cases)
    exe = os.path.join(tmp, board)
    src = exe + '.c'
    with open(src, 'w', encoding='utf-8') as f:
        f.write(SHIM)
    at = 'build/board/' + board
    gcc = ['gcc', '-std=c11', '-Wall', '-Wextra', '-O1', '-I.', '-I' + at, '-Ichip/' + chip, '-o', exe, src, at + '/panel_profile.c', 'lib/work_arena.c']
    r = subprocess.run(gcc, capture_output=True, text=True, cwd=ROOT)
    check('%s: the check of the image compiles' % board, r.returncode == 0, r.stderr)
    if r.returncode:
        return
    size = len(g['data']) // 2
    blocks = [block(g['fields'], {**g['vals'], **c}, size) for c in cases]
    r = subprocess.run([exe], input=bytes.fromhex(g['data']) + b''.join(blocks), capture_output=True)
    own, codes = r.stdout[:size], r.stdout[size:]
    check('%s: the generator counts the bytes the compiler makes' % board, own.hex() == g['data'], own.hex() + '\n      ' + g['data'])
    check('%s: the image takes its own block' % board, codes[:1] == b'\0', codes[:1])
    codes = codes[1:]
    check('%s: an answer for every block' % board, len(codes) == len(cases), len(codes))
    wrong = [(c, code, said) for c, code, said in zip(cases, codes, g['said']) if bool(code) != bool(said)]
    check('%s: %d planted blocks, the image refuses %d, the generator the same ones' % (board, len(cases), sum(map(bool, codes))),
          not wrong, wrong[:3])
    seen = set(codes)
    check('%s: every code of a value came up' % board, {0, 5, 6, 7, 8, 9} <= seen, seen)
    mhz = clock_of(chip)
    check('%s: the highest clock is the one of the file in hw/chips/' % board, g['chip'] == chip and round(float(mhz) * 1000) == g['top'], (mhz, g['top']))
    # make ACCEPT_ID=: the compiler puts the id into the block, the generator reckons the sum for it
    acc = g['accept']
    defs = ['-DSILMA_ACCEPT_ID=0x61B03301UL', '-DSILMA_ACCEPT_SUM=0x%04Xu' % int.from_bytes(bytes.fromhex(acc)[-2:], 'little')]
    r = subprocess.run(gcc + defs, capture_output=True, text=True, cwd=ROOT)
    r = subprocess.run([exe], input=bytes.fromhex(acc), capture_output=True)
    check('%s: with one more id the image has the block of the generator and takes it' % board,
          r.stdout[:size].hex() == acc and '61b03301' in acc and r.stdout[size:] == b'\0', r.stdout[-9:].hex() + ' ' + acc[-16:])


def main():
    with tempfile.TemporaryDirectory(prefix='silma-panel-data-') as tmp:
        one('pcb800869', 'rl6492', tmp)
        one('rtd2556t_97', 'rl6432', tmp)
    print('test_panel_data: %d failures' % fails)
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
