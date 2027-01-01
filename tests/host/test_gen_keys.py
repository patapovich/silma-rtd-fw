#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/gen_keys.py board data: the page of the status lights and its page row are in the menu of a board with LEDs
and not in the menu of a board with 0 LEDs (BOARD_LEDS of board_wiring.h, USER Amendment 10); the other pages and their rows stay the same. The
firmware menu (build/board/<board>/menu_cfg.[ch], spec/keys/README.md "Menu in the firmware") is the first page and the pages
its page rows open, each one drawn by the OSD page stream; a row the OSD cannot show selected or without a consumer (spec/menu/consumers.tsv) is disabled; every item needs a consumer row."""
import copy
import re
import os
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
os.chdir(ROOT)
import gen_keys as K  # noqa: E402


def names(pages):
    return [n for n, _t, _r in pages]


def strip(pages):
    return [(n, t, [{k: v for k, v in d.items() if k != 'slot'} for d in r]) for n, t, r in pages]


def test_board_leds():
    leds = K.osd_design.board_leds(K.menu_board())
    assert leds > 0, leds
    with_led = K.menu_pages()
    assert 'led' in names(with_led) and with_led == K.menu_pages(leds)
    # a board without LEDs: neither the page nor the row that opens it
    no_led = K.menu_pages(0)
    assert 'led' not in names(no_led)
    hub0, hub = (dict((n, r) for n, _t, r in p)['hub'] for p in (no_led, with_led))
    assert [d['label'] for d in hub0] == [d['label'] for d in hub if d.get('page') != 'led'] and len(hub0) == len(hub) - 1
    # the other pages keep their rows; their value slots move down by the LED rows
    assert strip(p for p in no_led if p[0] != 'hub') == strip(p for p in with_led if p[0] not in ('hub', 'led'))
    # its firmware menu: the LED consumers absent, the page numbers no page has
    h, _c = K.menu_cfg_files(K.menu_board(), no_led, K.consumers())
    assert '#define BOARD_MENU_PAGE_LED 0xFFu' in h and '#define MENU_USE_LED_PICTURE MENU_USE_ABSENT' in h, h
    # spec/led_menu.md "Page and rows": defaults = the factory look
    pg = dict((n, r) for n, _t, r in with_led)
    values = lambda rows: [(d['label'], d['choices'][d['init']]) for d in rows if 'slot' in d]
    assert values(pg['led']) == [('Brightness', '100 %'), ('With picture', 'Green'), ('No picture', 'Red')] and pg['led'][-1]['kind'] == 'BACK'
    # the one-LED rule: the colour rows On | Off (a lit default = On), the other rows unchanged
    one = dict((n, r) for n, _t, r in K.menu_pages(1))
    rows = ('With picture', 'No picture')
    rest = lambda page: strip([('s', '', [d for d in page if d['label'] not in rows])])
    assert values(one['led']) == [('Brightness', '100 %'), ('With picture', 'On'), ('No picture', 'On')], one['led']
    assert all(d['choices'] == ['On', 'Off'] for d in one['led'] if d['label'] in rows) and rest(one['led']) == rest(pg['led'])


def own_pages(b):
    """the menu pages of the board @b"""
    return K.menu_pages(K.osd_design.board_leds(b), K.osd_design.board_overs(b))


def test_second_hdmi():
    """the row Input of a board with a second HDMI connector (spec/osd/README.md "Input rows with a second HDMI connector"): in the first page of
    that board's menu only, its choices the select codes of svc/svc.h in their order; every other page keeps its rows"""
    D, board, first = K.osd_design, 'rtd2556t_97', K.menu_board()
    assert D.HDMI2_OVER in D.board_overs(board) and D.board_overs(first) == ()
    plain, two = K.menu_pages(2), K.menu_pages(2, (D.HDMI2_OVER,))
    assert strip(plain[1:]) == strip(two[1:]) and names(two)[0] == 'menu'
    rows, more = plain[0][2], two[0][2]
    new = [d for d in more if d['label'] not in {r['label'] for r in rows}]
    assert [d['label'] for d in new] == ['Input'] and new[0]['choices'] == ['Auto', 'HDMI', 'Mini HDMI'] and new[0]['init'] == 0
    assert [d['label'] for d in more if d is not new[0]] == [d['label'] for d in rows]
    h, _c = K.menu_cfg_files(board, own_pages(board), K.consumers())
    for name, n in (('AUTO', 0), ('HDMI', 1), ('MINI_HDMI', 2)):
        assert '#define MENU_VAL_INPUT_SEL_%s %du' % (name, n) in h, name
    h, _c = K.menu_cfg_files(first, plain, K.consumers())
    assert '#define MENU_USE_INPUT_SEL MENU_USE_ABSENT' in h


def test_memory_page():
    """the page Source of an interlaced input (spec/osd/README.md "Page of an interlaced input"): only in the menu of a board with a
    frame memory, opened by no row, with the first row of the page it stands in for and one value slot for a row of both. That page has
    the rows that work without the memory"""
    D, board, first = K.osd_design, 'rtd2556t_97', K.menu_board()
    assert D.board_memory(board) and not D.board_memory(first) and D.STAND_INS == {'fields': 'colour', 'turn': 'colour'}
    own = (D.MEM_OVER,)
    plain, mem = K.menu_pages(2), K.menu_pages(2, own)
    pg = {n: r for n, _t, r in mem}
    assert strip([p for p in mem[:-2] if p[0] != 'colour']) == strip([p for p in plain if p[0] != 'colour'])
    assert [p[0] for p in mem[-2:]] == ['fields', 'turn'] and K.stream_pages(2, own).index('fields') == len(D.menu_set(2))
    assert [d['label'] for d in pg['colour']] == ['RGB range', 'VRR', 'AMD VRR', 'Back'] and pg['colour'][1:3] == pg['turn'][2:4]
    assert [d['label'] for d in pg['fields']] == ['RGB range', 'Motion start', 'Turn picture', 'Back'] and pg['fields'][1]['choices'] == ['Fast', 'Clean']
    assert [d['label'] for d in pg['turn']] == ['RGB range', 'Turn picture', 'VRR', 'AMD VRR', 'Back'] and pg['turn'][1]['choices'] == ['Off', '180°']
    assert all(d['choices'] == ['Off', 'On'] for d in pg['turn'][2:4])
    assert pg['fields'][0] == pg['turn'][0] == pg['colour'][0] and pg['turn'][1]['slot'] == pg['fields'][2]['slot'] == pg['fields'][1]['slot'] + 1
    assert not any(d.get('page') in D.STAND_INS for r in pg.values() for d in r)
    h, c = K.menu_cfg_files(board, own_pages(board), K.consumers())
    assert re.search(r'#define BOARD_MENU_SLOT_FIELDS_WAY\s+\d+u', h) and 'mr_fields' in c and c.count('SV_FIELDS_WAY,') == 1
    h, c = K.menu_cfg_files(first, plain, K.consumers())
    assert '#define MENU_USE_FIELDS_WAY MENU_USE_ABSENT' in h and 'fields' not in c.lower().replace('fields_way', '')
    # its own row before the other page's, and a shared row with a value of its own
    other = [(n, t, r if n != 'fields' else [r[1], r[0]] + r[2:]) for n, t, r in mem]
    refused('other row first', 'does not have its first row first', lambda: K.menu_cfg_files(board, other, K.consumers()))
    other = [(n, t, r if n != 'turn' else r[:2] + [dict(r[2], slot=r[1]['slot'])] + r[3:]) for n, t, r in mem]
    refused('two values of one row', 'as they are there', lambda: K.menu_cfg_files(board, other, K.consumers()))


def test_second_board_menu():
    """a second board with a menu of its own (spec/osd/README.md "Page stream of a second board"): its table has its own LED count,
    and both tables come out the same whichever board the tool works for"""
    board, first = 'rtd2556t_97', K.menu_board()
    assert board != first and K.osd_design.board_leds(board) == 2 and 'led' in K.stream_pages(K.osd_design.board_leds(first))
    assert K.stream_pages(0) == [p for p in K.stream_pages(2) if p != 'led']
    made = {}
    for b in (first, board):
        made[b] = K.menu_cfg_files(b, own_pages(b), K.consumers())
        # the table made for the board is of the same menu (every byte of it: gen_keys.py --check)
        with open(os.path.join(ROOT, K.target.made_dir(b), 'menu_cfg.h'), encoding='utf-8') as f:
            page = re.compile(r'#define (BOARD_MENU_(?:PAGE_\w+|PAGES|SLOTS))\s+(\w+)')
            assert page.findall(f.read()) == page.findall(made[b][0]) != [], b
    assert 'mr_led' in made[board][1] and 'mr_led' in made[first][1]
    h, c = K.menu_cfg_files(board, K.menu_pages(0, K.osd_design.board_overs(board)), K.consumers())  # the same board without LEDs
    assert '#define BOARD_MENU_PAGE_LED 0xFFu' in h and 'mr_led' not in c
    old = os.environ.get('SILMA_BOARD')
    try:
        os.environ['SILMA_BOARD'] = board
        assert K.menu_board() == first
        for b in made:
            assert K.menu_cfg_files(b, own_pages(b), K.consumers()) == made[b], b
    finally:
        os.environ.pop('SILMA_BOARD')
        if old is not None:
            os.environ['SILMA_BOARD'] = old


def changed(board, *pairs):
    """the Board of a file of hw/boards/ with other lines: the reader runs on a copy"""
    text = open(os.path.join(ROOT, 'hw', 'boards', board + '.conf'), encoding='utf-8').read()
    for old, new in pairs:
        text, n = re.subn('(?m)' + old, new, text)
        assert n == 1, (board, old, n)
    real = K.values.read

    def read(root, kind, name):
        if (kind, name) != ('board', board):
            return real(root, kind, name)
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, name + '.conf')
            with open(path, 'w', encoding='utf-8') as f:
                f.write(text)
            c = K.silma_conf.read(path, 'board', 'hw/boards/%s.conf' % name)
        for line, msg in K.silma_conf.problems(c):
            raise K.silma_conf.ConfError(c.path, line, msg)
        return c
    K.values.read = read
    try:
        return K.board_of(board, K.keysets())
    finally:
        K.values.read = real


def refused(what, word, make):
    """@make() stops the generator with @word in its message"""
    try:
        make()
    except SystemExit as e:
        assert word in str(e), (what, str(e))
        return
    raise AssertionError('accepted: %s' % (what,))


def test_ladder_mirror():
    # the board option button-direction swaps up and down and nothing else; both settings build
    board = K.menu_board()
    b1 = K.board_of(board, K.keysets())
    b0 = changed(board, ('^default += mirrored', 'default = normal'))
    assert (b0.mirror, b1.mirror) == (False, True)
    names = [k[0] for k in b1.keys]
    line, idle, plain = K.ladder(b0)
    mirr = K.ladder(b1)[2]
    assert (tuple(line), idle) == ((1, None, None), 2)
    assert {w[4]: names[w[2]] for w in plain} == {'press': 'press', 'up': 'up', 'down': 'down'}
    assert {w[4]: names[w[2]] for w in mirr} == {'press': 'press', 'up': 'down', 'down': 'up'}
    assert [(w[0], w[1], w[3]) for w in plain] == [(w[0], w[1], w[3]) for w in mirr] == [(8, 0x1C, 8), (0x20, 0x30, 4), (0x38, 0x48, 4)]
    # the generated .c files of both settings differ only in the mask of the two rows; the .h define below
    h = K.hints(K.keysets())
    _, c0 = K.key_files(b0, h)
    h1, c1 = K.key_files(b1, h)
    diff = [(a, b) for a, b in zip(c0.split('\n'), c1.split('\n')) if a != b]
    assert len(diff) == 2 and all(re.search(r'/\* (up|down) \*/', a) for a, _ in diff), diff
    assert '#define BOARD_KEY_MIRROR 1u' in h1
    # the time of a release: a row of the key set in timing.tsv, else the one of every set
    assert (K.idle_samples('rocker3'), K.idle_samples('buttons5')) == (2, 4)
    # a board without the option has its keys as they were read
    assert not K.board_of('rtd2556t_97', K.keysets()).mirror
    refused('other choices', 'mirrored and normal', lambda: changed(board, ('^choices  = mirrored, normal', 'choices  = other, normal'), ('^default += mirrored', 'default = other')))


def test_two_lines():
    # spec/keys/README.md "Keys on two lines": the windows are codes line << 5 | sample >> 3, so the same sample on the two
    # lines gives two keys; one line keeps plain samples and has no second line in its header
    b = K.board_of('rtd2556t_97', K.keysets())
    line, idle, wins = K.ladder(b)
    assert (tuple(line), idle) == ((0, 1, 0xE8), 4), (line, idle)
    names = [k[0] for k in b.keys]
    got = {w[4]: (w[0], w[1], names[w[2]]) for w in wins}
    assert got == {'exit': (0x00, 0x01, 'exit'), 'menu': (0x08, 0x0B, 'menu'), 'up': (0x10, 0x12, 'up'),
                   'down': (0x19, 0x1B, 'down'), 'power': (0x39, 0x3B, 'power')}, got
    with open(os.path.join(ROOT, 'lib', 'key_scan.h')) as f:
        assert '((line) << 5) | (uint8_t)((sample) >> 3)' in f.read()
    for board, second in (('rtd2556t_97', True), (K.menu_board(), False)):
        with open(os.path.join(ROOT, K.target.made_dir(board), 'keys_cfg.h')) as f:
            text = f.read()
        assert ('#define BOARD_KEY_ADC_LINE2 1u' in text) == ('#define BOARD_KEY_ADC_IDLE ' in text) == second, board
        assert ('#define BOARD_KEY_POWER 1u' in text) == second, board
    # svc/power_key.h: a POWER key in the set that the ladder has no window for is none
    assert K.power_key(b.keys, wins) and not K.power_key(b.keys, [w for w in wins if w[4] != 'power'])
    # readings no image can be made from
    for old, new, word in (
            ('^power = buttons 2,', 'power = buttons 3,', 'buttons 3'), ('^idle  = .*$', '', 'needs a value for "idle"'),
            ('^menu  = .*$', '', 'needs a value for "menu"'), ('^idle  = buttons, 232', 'idle = buttons, 236', 'a multiple of 8'),
            ('^idle  = buttons, 232 .. 255', 'idle = buttons, 232 .. 250', 'up to 255'), ('^idle  = buttons,', 'idle = buttons 2,', 'read first'),
            ('^down  = buttons, 200 .. 216', 'down = buttons, 200 .. 232', 'no button'), ('^up    = buttons, 128', 'up = buttons, 88', 'the two ranges meet'),
            ('^menu  = (.*)$', r'menu = \1\nmenux = buttons, 160 .. 184', 'no button of the key set'), ('^exit  = buttons, 0 .. 8', 'exit = buttons, 0 .. 300', '0 to 255'),
            ('^buttons             = P3.4', 'buttons = P2.4', 'no pin of the key converter')):
        refused((old, new), word, lambda old=old, new=new: K.ladder(changed('rtd2556t_97', (old, new))))


def test_ladder_parts():
    # spec/keys/README.md "Another ladder on the same board": every window holds what its key gives with resistors 5 % off.
    # The reach against a sum of its own: every level of the sample, both resistors at every corner
    V = K.values
    for nominal in range(0, 0xF0, 8):
        seen = set()
        for tenth in range(80):
            v = nominal + tenth / 10
            for up in (0.95, 1.0, 1.05):
                for down in (0.95, 1.0, 1.05):
                    seen.add(int(256 * v * up / (v * up + (256 - v) * down)) // 8 * 8)
        assert V.key_reach(nominal) == (min(seen), max(seen)), (hex(nominal), V.key_reach(nominal), sorted(seen))
    assert V.key_reach(0x40) == (0x38, 0x48) and V.key_reach(0) == (0, 8)
    # a window one code short on either side
    for board, old, new in (('pcb800869', '^down  = buttons, 56 .. 72', 'down = buttons, 64 .. 72'), ('pcb800869', '^down  = buttons, 56 .. 72', 'down = buttons, 56 .. 71'),
                            ('pcb800869', '^press = buttons, 8 .. 28', 'press = buttons, 16 .. 28'), ('rtd2556t_97', '^up    = buttons, 128 .. 144', 'up = buttons, 128 .. 143'),
                            ('rtd2556t_97', '^power = buttons 2, 200 .. 216', 'power = buttons 2, 208 .. 216')):
        refused((board, new), '5 % off', lambda board=board, old=old, new=new: K.ladder(changed(board, (old, new))))


def test_reset_mask():
    # spec/keys/README.md "Settings reset at power-on": the reset key of the key set as a mask; one ladder line gives one
    # window at a time, so a set with two such keys is refused; none in the set or no window = no reset hold
    for board, mask in (('pcb800869', 0x04), ('rtd2556t_97', 0x02)):
        b = K.board_of(board, K.keysets())
        wins = K.ladder(b)[2]
        assert K.reset_mask(b.keyset, b.keys, wins) == mask, board
        assert K.reset_mask(b.keyset, b.keys, [w for w in wins if 1 << w[2] != mask]) == 0
        assert K.reset_mask(b.keyset, [k[:5] + (False,) for k in b.keys], wins) == 0
        refused('two reset keys', 'one key', lambda b=b, wins=wins: K.reset_mask(b.keyset, [k[:5] + (True,) for k in b.keys], wins))
        with open(os.path.join(ROOT, K.target.made_dir(board), 'keys_cfg.h')) as f:
            assert '#define BOARD_KEY_RESET_MASK 0x%02Xu' % mask in f.read()


def enabled(pages):
    return {(n, d['label']) for n, _t, r in pages for d in r if d['kind'] != 'LINE' and not d['disabled']
            and not d.get('fw_off')}


def test_fw_pages():
    pages, cons = K.menu_pages(), K.consumers()
    # the first page and the pages its page rows open, in the order they are opened
    fw, info = K.fw_pages(pages, cons, K.stream_pages())
    tree = ['menu', 'picture', 'hub', 'details', 'white', 'colour', 'osd', 'led', 'settings', 'system']
    assert names(fw) == tree and 'no row opens' not in info['note'], (names(fw), info['note'])
    # selectable = every item with a select record (BL-185 item 3: a page with a `selected` row, items not disabled)
    # and a consumer; every page has its way out as its last item: Exit on the first, Back on the others
    sel = {(n, d['label']) for n, _t, r in pages if n in tree and any(d.get('state') == 'selected' for d in r)
           for d in r if d['kind'] != 'LINE' and d.get('state') != 'disabled'}
    assert enabled(fw) == {k for k in sel if cons.get(k) != '-'}, enabled(fw)
    assert {n for n, _l in enabled(fw)} == set(tree), enabled(fw)
    for n, _t, r in fw:
        assert r[-1]['kind'] == ('EXIT' if n == 'menu' else 'BACK') and 'slot' not in r[-1], (n, r[-1])
    # a page row leads to the page with its label as the title
    title = {n: t for n, t, _r in pages}
    doors = [d for _n, _t, r in fw for d in r if d['kind'] == 'PAGE']
    assert len(doors) == len(tree) - 1 and all(title[d['page']] == d['label'] for d in doors), doors
    # a page the menu opens but the OSD does not draw stops the build
    try:
        K.fw_pages(pages, cons, [n for n in K.stream_pages() if n != 'settings'])
    except SystemExit as e:
        assert 'settings' in str(e), e
    else:
        raise AssertionError('fw_pages accepted a page the OSD does not draw')
    # the generated files keep every value slot of every page (start value and consumer), also of left-out pages
    board = K.menu_board()
    h, c = K.menu_cfg_files(board, pages, cons)
    assert '#define BOARD_MENU_PAGES 10u' in h and '#define BOARD_MENU_SLOTS %du' % len(
        {d['slot'] for _n, _t, r in pages for d in r if 'slot' in d}) in h
    for n, _t, r in pages:
        for d in r:
            if 'slot' in d:
                assert '/* %s/%s */' % (n, d['label']) in c, (n, d['label'])
    # an item without a consumer row stops the build
    short = dict(cons)
    short.pop(('led', 'With picture'))
    try:
        K.menu_cfg_files(board, pages, short)
    except SystemExit as e:
        assert 'led/With picture' in str(e), e
    else:
        raise AssertionError('menu_cfg_files accepted an item without a consumer row')
    # a quick card row without a consumer would leave the whole menu off (lib/osd_menu refuses it): refused
    noq = dict(cons)
    noq[('menu', 'Brightness')] = '-'
    try:
        K.menu_cfg_files(board, pages, noq)
    except SystemExit as e:
        assert 'quick card row' in str(e) or 'selectable row' in str(e), e
    else:
        raise AssertionError('menu_cfg_files accepted a disabled quick card row')


def test_audio_menu():
    # the menu of the images with the audio output (spec/osd/menu_audio.tsv, spec/osd/README.md "Audio page"): the row
    # Volume of the first page, the page row of the page Settings that opens the page Sound, whose two setting rows have
    # a slot and a consumer and whose Back row has none; the rows HDR, VRR and AMD VRR of the page Source come with it;
    # the other rows keep their order of slots; the other menus call the consumers absent
    board, cons, keep = K.menu_board(), K.consumers(), K.MENU_INPUTS
    base = K.menu_pages()
    h0, _c0 = K.menu_cfg_files(board, base, cons)
    try:
        K.MENU_INPUTS = 'audio'
        pages = K.menu_pages()
        fw, info = K.fw_pages(pages, cons, K.stream_pages())
        h, c = K.menu_cfg_files(board, pages, cons)
        # without a consumer the row is a disabled one, never a silent key
        off = dict(cons)
        off[('audio', 'Mute')] = '-'
        assert ('audio', 'Mute') not in enabled(K.fw_pages(pages, off, K.stream_pages())[0])
    finally:
        K.MENU_INPUTS = keep
    assert set(names(fw)) == set(names(base)) - {'quick', 'signal', 'nosig', 'refused'} | {'audio'}, (names(fw), info)
    by = dict((n, r) for n, _t, r in fw)
    row = [d for d in by['hub'] if d['label'] == 'Sound']
    assert len(row) == 1 and (row[0]['kind'], row[0]['page']) == ('PAGE', 'audio') and 'slot' not in row[0], row
    assert [(d['label'], d['kind'], 'slot' in d) for d in by['audio']] == [
        ('Output', 'ENUM', True), ('Mute', 'ENUM', True), ('Back', 'BACK', False)], by['audio']
    assert [d['kind'] for d in by['menu'] if d['label'] == 'Volume'] == ['NUMBER'] and ('menu', 'Volume') in enabled(fw)
    assert {k for k in enabled(fw) if k[0] == 'audio'} == {('audio', n) for n in ('Output', 'Mute', 'Back')}
    was = {(n, d['label']): d['slot'] for n, _t, r in base for d in r if 'slot' in d}
    now = {(n, d['label']): d['slot'] for n, _t, r in pages for d in r if 'slot' in d}
    new = {('colour', 'HDR'), ('colour', 'VRR'), ('colour', 'AMD VRR'), ('menu', 'Volume'), ('audio', 'Output'),
           ('audio', 'Mute')}
    assert set(now) - set(was) == new and new <= enabled(fw), (was, now)
    assert [k for k in sorted(now, key=now.get) if k not in new] == sorted(was, key=was.get), (was, now)
    assert sorted(set(now.values())) == list(range(len(set(now.values())))), now
    assert '#define BOARD_MENU_PAGES 11u' in h and '{ .kind = MENU_ROW_BACK, .disabled = false }' in c
    for name in ('', '_VOLUME', '_MUTE'):
        assert re.search(r'#define MENU_USE_AUDIO%s\s+MENU_USE_ABSENT\n' % name, h0), name
        assert re.search(r'#define MENU_USE_AUDIO%s\s+\d+u\n' % name, h), name
    for name in ('HDR', 'VRR', 'FREESYNC'):
        assert re.search(r'#define MENU_USE_%s\s+MENU_USE_ABSENT\n' % name, h0), name
        assert re.search(r'#define MENU_USE_%s\s+\d+u\n' % name, h), name


def test_vga_menu():
    # the menus of the images with the analog input (spec/osd/README.md "Rows of the analog input"): the page vga has two
    # action rows, four numbers and a range row with the slot of the page Source; no row opens it, and the row Input
    # names the input last, so its choice is the select code
    board, cons, keep = K.menu_board(), K.consumers(), K.MENU_INPUTS
    try:
        for inputs, last in (('vga', 2), ('vga_mute', 2), ('dp_vga', 3)):
            K.MENU_INPUTS = inputs
            pages = K.menu_pages()
            by = dict((n, r) for n, _t, r in pages)
            assert [(d['label'], d['kind']) for d in by['vga']] == [
                ('Auto adjust', 'ACTION'), ('Auto colour', 'ACTION'), ('Left / right', 'NUMBER'), ('Up / down', 'NUMBER'),
                ('Clock', 'NUMBER'), ('Phase', 'NUMBER'), ('RGB range', 'ENUM'), ('Back', 'BACK')], (inputs, by['vga'])
            slots = [d['slot'] for d in by['vga'][:6]]
            assert slots == list(range(slots[0], slots[0] + 6)), (inputs, slots)
            assert by['vga'][6]['slot'] == [d for d in by['colour'] if d['label'] == 'RGB range'][0]['slot'], inputs
            assert not [d for r in by.values() for d in r if d.get('page') == 'vga'], inputs
            assert [d['max'] for d in by['menu'] if d['label'] == 'Input'] == [last], (inputs, by['menu'])
            h, c = K.menu_cfg_files(board, pages, cons)
            assert 'MENU_ROW_ACTION' in c and 'BOARD_MENU_SLOT_VGA_AUTO' in h, inputs
    finally:
        K.MENU_INPUTS = keep


def test_confirm_row():
    # vkind confirm (spec/keys/README.md "Confirm row"): row kind CONFIRM, values 0 (idle) .. 1 (asked), start idle,
    # its own value slot; any other form stops the build
    pages = K.menu_pages()
    rst = next(d for n, _t, r in pages for d in r if (n, d['label']) == ('settings', 'Reset all settings'))
    assert rst['kind'] == 'CONFIRM' and rst['max'] == 1 and rst['init'] == 0 and 'slot' in rst, rst
    for key, use in ((('settings', 'Reset all settings'), 'settings_reset'), (('picture', 'Reset picture'), 'picture_reset'),
                     (('white', 'Reset white balance'), 'white_reset')):
        assert K.consumers()[key] == use, key
    assert '.kind = MENU_ROW_CONFIRM, .slot = %du, .max = 1u, .step = 1u' % rst['slot'] in K.pages_h(pages)
    real = K.menu_rows
    good = real()
    for bad in ({'choices': 'Press OK|Press again|Again'}, {'choices': 'Press OK'}, {'value': 'Press again'}):
        rows = copy.deepcopy(good)
        next(r for r in rows if r['label'] == 'Reset all settings').update(bad)
        K.menu_rows = lambda leds=None, own=(), rows=rows: rows
        try:
            K.menu_pages()
        except SystemExit as e:
            assert 'confirm row' in str(e), e
        else:
            raise AssertionError('menu_pages accepted a confirm row %r' % bad)
        finally:
            K.menu_rows = real


def main():
    test_board_leds()
    test_memory_page()
    test_second_hdmi()
    test_fw_pages()
    test_second_board_menu()
    test_ladder_mirror()
    test_two_lines()
    test_ladder_parts()
    test_reset_mask()
    test_audio_menu()
    test_vga_menu()
    test_confirm_row()
    print('test_gen_keys: ok')


if __name__ == '__main__':
    main()
