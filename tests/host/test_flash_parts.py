#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: the table of SPI flash parts (tools/gen_flash_parts.py, spec/flash/README.md "Flash parts").

  * the committed parts.tsv equals a fresh merge of the hand-written tables, and carries the licence and author lines
  * the part of every board's flash map is in the table, with the map's size
  * the numbers Silma writes a board's part with (write.tsv: piece, unlock bits; sector and page) agree with the row of its part
  * the reader of the part list: IDs of every command, erase blocks, status bits, and it stops at a name it does not know
  * the merge: a status row reaches every part with the ID, an own part that the list has too is refused
"""
import os, re, shutil, subprocess, sys, tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import board_spec  # noqa: E402
import gen_flash_parts as g  # noqa: E402
import target  # noqa: E402

GEN = os.path.join(ROOT, 'tools', 'gen_flash_parts.py')
fails = 0


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


def stops(call):
    try:
        call()
    except SystemExit as e:
        return str(e)
    return None


def run(root):
    return subprocess.run([sys.executable, GEN, '--check', '--root', root], capture_output=True, text=True)


def committed_table():
    r = run(ROOT)
    check(r.returncode == 0, 'the committed table is fresh: ' + r.stderr)
    text = open(os.path.join(ROOT, g.PARTS)).read()
    check(text.startswith('# SPDX-License-Identifier: GPL-2.0-or-later\n# SPDX-FileCopyrightText: 20'), 'licence and author lines')
    check(g.PIN in text and 'flashrom' in text, 'the source and its commit are named')
    rows = board_spec._rows(os.path.join(ROOT, g.PARTS), 'parts')[1]
    check(len([r for r in rows if r['origin'] == 'flashrom']) > 500, 'the whole part list')
    for r in rows:
        check(re.fullmatch(r'-|[0-9A-F]{2,8}|[0-9A-F]{6}\.\.[0-9A-F]{4}', r['id']) and len(r['id'].replace('.', '')) % 2 == (r['id'] == '-'),
              'ID form of %s %s' % (r['name'], r['id']))
    with tempfile.TemporaryDirectory() as d:
        shutil.copytree(os.path.join(ROOT, 'spec', 'flash'), os.path.join(d, 'spec', 'flash'))
        p = os.path.join(d, g.STATUS)
        t = open(p).read()
        open(p, 'w').write(t.replace('5E6014\t90:5E13\t20\t02\tFC', '5E6014\t90:5E13\t20\t02\t9C'))
        r = run(d)
        check(r.returncode != 0 and 'stale' in r.stderr, 'a changed status row makes the table stale')


def boards():
    for board in target.boards(ROOT):
        size, jedec = board_spec.flash(ROOT, board)
        hit = g.find(ROOT, jedec)
        check(hit and all(r['size_kb'] == str(size // 1024) for r in hit), '%s: part %s with %d bytes' % (board, jedec, size))
        check(board_spec.part(ROOT, jedec)['name'] in [r['name'] for r in hit], board + ': the row the tools take')
        w = {n: int(r['value'], 0) for n, r in board_spec.write_rows(ROOT, jedec).items()}
        for r in hit:
            check('20:%s' % g.size_text(board_spec.SECTOR) in r['erase'].split(), board + ': the 4 KB erase')
            check(int(r['page']) == 256 and 256 % w['piece_bytes'] == 0, board + ': whole pieces in a page')
            bits = dict(x.split('=') for x in r['sr_bits'].split())
            protect = sum(1 << int(b.split('.')[1]) for k in ('bp', 'tb', 'sec') for b in bits[k].split(','))
            check(all(v & ~protect == 0 for n, v in w.items() if n.endswith('unlock_sr1')), board + ': the unlock bytes hold protect bits only')


def part(**kw):
    c = {'vendor': '"V"', 'name': '"P"', 'bustype': 'BUS_SPI', 'manufacture_id': '0xEF', 'model_id': '0x4014',
         'total_size': '( 2 * 1024 )', 'page_size': '256', 'probe': 'PROBE_SPI_RDID', 'feature_bits': 'FEATURE_WRSR_WREN'}
    c.update(kw)
    return g.row(c)


def reader():
    rd = g.Reader(g.tokens('{ .a = B | C, .n = { {4 * 1024, 2}, { 1 , 2 }, }, .s = "x, {y}", }, { 0 }'))
    check(rd.value() == {'a': 'B | C', 'n': [['4 * 1024', '2'], ['1', '2']], 's': '"x, {y}"'}, 'initialiser')
    check(g.number('(2 * 1024) << 1') == 4096 and stops(lambda: g.number('FOO + 1')), 'numbers only')
    check(part()['id'] == 'EF4014' and part()['size_kb'] == '2048', 'a plain part')
    for want, kw in (('7F9D7D', dict(manufacture_id='0x7F9D', model_id='0x7D')),
                     ('7F372010', dict(probe='PROBE_SPI_RDID4', manufacture_id='0x7F37', model_id='0x2010')),
                     ('010219..0080', dict(probe='PROBE_SPI_BIG_SPANSION', manufacture_id='0x01', model_id='0x02190080')),
                     ('BF43', dict(probe='PROBE_SPI_REMS', manufacture_id='0xBF', model_id='0x43')),
                     ('05', dict(probe='PROBE_SPI_RES1', manufacture_id='0', model_id='0x05'))):
        check(part(**kw)['id'] == want, 'ID %s, got %s' % (want, part(**kw)['id']))
    check(part(bustype='BUS_LPC') is None and part(total_size='0') is None and g.row(['0']) is None, 'no SPI part')
    er = [{'eraseblocks': [['4 * 1024', '512']], 'block_erase': 'SPI_BLOCK_ERASE_20'},
          {'eraseblocks': [['2 * ( 1024 * 1024 )', '1']], 'block_erase': 'SPI_BLOCK_ERASE_C7'},
          {'eraseblocks': [['8 * 1024', '2'], ['16 * 1024', '1']], 'block_erase': 'SPI_BLOCK_ERASE_D8'}]
    check(part(block_erasers=er)['erase'] == '20:4K C7:chip D8:2x8K+1x16K=32K', 'erase blocks: ' + part(block_erasers=er)['erase'])
    sr = {'srp': ['STATUS1', '7', 'RW'], 'bp': [['STATUS1', '2', 'RW'], ['STATUS1', '3', 'RW']], 'tb': ['CONFIG', '3', 'OTP']}
    check(part(reg_bits=sr)['sr_bits'] == 'srp=1.7 bp=1.2,1.3 tb=C.3otp', 'status bits: ' + part(reg_bits=sr)['sr_bits'])
    r = part(feature_bits='FEATURE_WRSR_EWSR | FEATURE_WRSR_WREN | FEATURE_WRSR2 | FEATURE_OTP')
    check((r['sr_we'], r['sr_write'], r['features']) == ('06/50', '01 31', 'OTP'), 'features')
    for kw in (dict(feature_bits='FEATURE_NEW'), dict(probe='PROBE_SPI_NEW'),
               dict(block_erasers=[{'eraseblocks': [['1', '1']], 'block_erase': 'SPI_ERASE_NEW'}]),
               dict(reg_bits={'new': ['STATUS1', '1', 'RW']}), dict(reg_bits={'tb': ['STATUS9', '1', 'RW']})):
        check(stops(lambda: part(**kw)), 'an unknown name stops the generator: %s' % kw)


def merging():
    two = [part(), part(name='"Q"')]
    st = dict(id_op='9F', id='EF4014', id2='90:EF13', erase_op='20', sr1_open='02', sr1_lock='FC')
    rows = g.merge(two, [], [st, dict(st, sr1_lock='BC'), dict(st, id='010203')])
    check([(r['name'], r['sr1_lock']) for r in rows] == [('P', 'FC|BC'), ('Q', 'FC|BC'), ('-', 'FC')], 'status by ID: %s' % rows)
    check(stops(lambda: g.merge(two, [two[0]], [])), 'an own part that the list has too')
    check(stops(lambda: g.merge(two, [], [dict(st, sr1_open='2')])), 'a malformed status byte')


committed_table()
boards()
reader()
merging()
print('test_flash_parts: %s' % ('%d FAIL' % fails if fails else 'PASS'))
sys.exit(1 if fails else 0)
