#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/gen_keys.py board data: the pages of the status lights and their page row are in the menu of a board with LEDs
and not in the menu of a board with 0 LEDs (BOARD_LEDS of board_wiring.h, USER Amendment 10); the other pages and their rows stay the same. The
firmware menu (board/<board>/menu_cfg.[ch], spec/keys/README.md "Menu in the firmware") is the first page and the pages
its page rows open, each one drawn by the OSD page stream; a row the OSD cannot show selected or without a consumer (spec/menu/consumers.tsv) is disabled; every item needs a consumer row."""
import copy
import re
import os
import sys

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
    led_pages = K.osd_design.LED_PAGES
    assert led_pages == ('led', 'look0', 'look1', 'look2')
    assert set(led_pages) < set(names(with_led)) and with_led == K.menu_pages(leds)
    # a board without LEDs: neither the pages nor the row that opens them
    no_led = K.menu_pages(0)
    assert not set(led_pages) & set(names(no_led))
    hub0, hub = (dict((n, r) for n, _t, r in p)['hub'] for p in (no_led, with_led))
    assert [d['label'] for d in hub0] == [d['label'] for d in hub if d.get('page') != 'led'] and len(hub0) == len(hub) - 1
    # the other pages keep their rows; their value slots move down by the LED rows
    assert strip(p for p in no_led if p[0] != 'hub') == strip(p for p in with_led if p[0] not in ('hub',) + led_pages)
    # its firmware menu: the LED consumers absent, the page numbers no page has
    h, _c = K.menu_cfg_files(K.menu_board(), no_led, K.consumers())
    assert '#define BOARD_MENU_PAGE_LED 0xFFu' in h and '#define MENU_USE_LED_COLOUR MENU_USE_ABSENT' in h, h
    assert all('#define BOARD_MENU_PAGE_LOOK%d 0xFFu' % i in h for i in range(3)), h
    # spec/led_menu.md "Page and rows": defaults = the factory look
    pg = dict((n, r) for n, _t, r in with_led)
    values = lambda rows: [(d['label'], d['choices'][d['init']]) for d in rows if 'slot' in d]
    assert values(pg['led']) == [('Lit', 'Always'), ('Swap red / green', 'Off')] and pg['led'][-1]['kind'] == 'BACK'
    assert [d['page'] for d in pg['led'] if d['kind'] == 'PAGE'] == list(led_pages[1:])
    for page, colour in zip(led_pages[1:], ('Green', 'Red', 'Red')):
        assert values(pg[page]) == [('Colour', colour), ('Style', 'Steady'), ('Level', '100 %')], page
        # one value slot for the same row of the three pages: only one of them is ever open
        assert [d.get('slot') for d in pg[page]] == [d.get('slot') for d in pg['look0']], page
    # the one-LED rule: Colour On | Off (a lit default = On), no Swap row, the other rows unchanged
    one = dict((n, r) for n, _t, r in K.menu_pages(1))
    rest = lambda rows: strip([('s', '', [d for d in rows if d['label'] not in ('Colour', 'Swap red / green')])])
    assert rest(one['led']) == rest(pg['led']) and len(one['led']) == len(pg['led']) - 1
    for page in led_pages[1:]:
        assert values(one[page])[0] == ('Colour', 'On') and one[page][0]['choices'] == ['On', 'Off'], page
        assert rest(one[page]) == rest(pg[page]), page


def test_second_board_menu():
    """a second board with a menu of its own (spec/osd/README.md "Page stream of a second board"): its table has its own LED count,
    and both tables come out the same whichever board the tool works for"""
    board, first = 'rtd2556t_97', K.menu_board()
    assert board != first and K.osd_design.board_leds(board) == 2 and 'led' in K.stream_pages(K.osd_design.board_leds(first))
    assert K.stream_pages(0) == [p for p in K.stream_pages(2) if p not in K.osd_design.LED_PAGES]
    made = {}
    for b in (first, board):
        made[b] = K.menu_cfg_files(b, K.menu_pages(K.osd_design.board_leds(b)), K.consumers())
        # the committed table is of the same menu (every byte of it: gen_keys.py --check)
        with open(os.path.join('board', b, 'menu_cfg.h'), encoding='utf-8') as f:
            page = re.compile(r'#define (BOARD_MENU_(?:PAGE_\w+|PAGES|SLOTS))\s+(\w+)')
            assert page.findall(f.read()) == page.findall(made[b][0]) != [], b
    assert 'mr_led' in made[board][1] and 'mr_led' in made[first][1]
    h, c = K.menu_cfg_files(board, K.menu_pages(0), K.consumers())  # the same board without LEDs
    assert '#define BOARD_MENU_PAGE_LED 0xFFu' in h and 'mr_led' not in c
    old = os.environ.get('SILMA_BOARD')
    try:
        os.environ['SILMA_BOARD'] = board
        assert K.menu_board() == first
        for b in made:
            assert K.menu_cfg_files(b, K.menu_pages(K.osd_design.board_leds(b)), K.consumers()) == made[b], b
    finally:
        os.environ.pop('SILMA_BOARD')
        if old is not None:
            os.environ['SILMA_BOARD'] = old


def test_ladder_mirror():
    # the board option mirror swaps the keys of the two side rows and nothing else; both settings build
    board = K.menu_board()
    br = [r for r in K.rows(K.BOARDS) if r['board'] == board][0]
    ks = K.keysets()[br['keyset']]
    names = [k[0] for k in ks]
    lad0 = K.ladder(board, ks, 'no')
    lad1 = K.ladder(board, ks, 'yes')
    line, idle, plain = lad0
    mirr = lad1[2]
    assert (tuple(line), idle) == ((1, None, None), 2)
    keys = {w[4]: names[w[2]] for w in plain}
    assert keys == {'centre': 'press', 'side_a': 'up', 'side_b': 'down'}, keys
    keys_m = {w[4]: names[w[2]] for w in mirr}
    assert keys_m == {'centre': 'press', 'side_a': 'down', 'side_b': 'up'}, keys_m
    assert [(w[0], w[1], w[3]) for w in plain] == [(w[0], w[1], w[3]) for w in mirr]
    assert {w[4]: w[3] for w in plain} == {'centre': 8, 'side_a': 4, 'side_b': 4}
    # the generated .c files of both settings differ only in the mask of the two side rows; the .h define below
    h = K.hints(K.keysets())
    _, c0 = K.board_files(board, ks, br['keyset'], h, lad0, 'no')
    h1, c1 = K.board_files(board, ks, br['keyset'], h, lad1, 'yes')
    diff = [(a, b) for a, b in zip(c0.split('\n'), c1.split('\n')) if a != b]
    assert len(diff) == 2 and all('side_' in a for a, _ in diff), diff
    assert '#define BOARD_KEY_MIRROR 1u' in h1
    try:
        K.ladder(board, ks, 'maybe')
    except SystemExit:
        pass
    else:
        raise AssertionError('mirror maybe accepted')


def test_two_lines():
    # spec/keys/README.md "Keys on two lines": the windows are codes line << 5 | sample >> 3, so the same sample on the two
    # lines gives two keys; one line keeps plain samples and has no second line in its header
    ks = K.keysets()['buttons5']
    names = [k[0] for k in ks]
    line, idle, wins = K.ladder('rtd2556t_97', ks, 'no')
    assert (tuple(line), idle) == ((0, 1, 0xE8), 4), (line, idle)
    got = {w[4]: (w[0], w[1], names[w[2]]) for w in wins}
    assert got == {'exit': (0x00, 0x01, 'exit'), 'menu': (0x08, 0x0B, 'menu'), 'plus': (0x10, 0x12, 'up'),
                   'minus': (0x19, 0x1B, 'down'), 'power': (0x39, 0x3B, 'power')}, got
    with open(os.path.join(ROOT, 'lib', 'key_scan.h')) as f:
        assert '((line) << 5) | (uint8_t)((sample) >> 3)' in f.read()
    for board, second in (('rtd2556t_97', True), (K.menu_board(), False)):
        with open(os.path.join(ROOT, 'board', board, 'keys_cfg.h')) as f:
            text = f.read()
        assert ('#define BOARD_KEY_ADC_LINE2 1u' in text) == ('#define BOARD_KEY_ADC_IDLE ' in text) == second, board
        assert ('#define BOARD_KEY_POWER 1u' in text) == second, board
    # svc/power_key.h: a POWER key in the set that the ladder has no window for is none
    assert K.power_key(ks, wins) and not K.power_key(ks, [w for w in wins if w[4] != 'power'])
    # bad tables: a third line, no lowest idle sample, one inside a code, a window up to the idle samples
    real = K.rows
    for pos, col, val in (('power', 'line', 'ADC1x'), ('idle', 'lo', '-'), ('idle', 'lo', '0xEC'), ('minus', 'hi', '0xE8'),
                          ('exit', 'line', 'ADC2'), ('idle', 'line', 'ADC3')):
        K.rows = lambda path, pos=pos, col=col, val=val: [
            dict(r, **{col: val}) if path == K.LADDER and (r['board'], r['position']) == ('rtd2556t_97', pos) else r
            for r in real(path)]
        try:
            K.ladder('rtd2556t_97', ks, 'no')
        except SystemExit:
            continue
        finally:
            K.rows = real
        raise AssertionError('ladder accepted %s %s = %s' % (pos, col, val))


def test_ladder_parts():
    # spec/keys/README.md "Another ladder on the same board": every window holds what its key gives with resistors 5 % off.
    # The reach against a sum of its own: every level of the sample, both resistors at every corner
    for nominal in range(0, 0xF0, 8):
        seen = set()
        for tenth in range(80):
            v = nominal + tenth / 10
            for up in (0.95, 1.0, 1.05):
                for down in (0.95, 1.0, 1.05):
                    seen.add(int(256 * v * up / (v * up + (256 - v) * down)) // 8 * 8)
        assert K.ladder_reach(nominal) == (min(seen), max(seen)), (hex(nominal), K.ladder_reach(nominal), sorted(seen))
    assert K.ladder_reach(0x40) == (0x38, 0x48) and K.ladder_reach(0) == (0, 8)
    # a window one code short on either side, a nominal sample that is none
    real = K.rows
    sets = K.keysets()
    for board, pos, col, val in (('pcb800869', 'side_b', 'lo', '0x40'), ('pcb800869', 'side_b', 'hi', '0x47'),
                                 ('pcb800869', 'centre', 'lo', '0x10'), ('rtd2556t_97', 'plus', 'hi', '0x8F'),
                                 ('rtd2556t_97', 'power', 'lo', '0xD0'), ('pcb800869', 'side_a', 'nominal', '-'),
                                 ('pcb800869', 'side_a', 'nominal', '0x2A')):
        ks = sets[[r for r in real(K.BOARDS) if r['board'] == board][0]['keyset']]
        K.ladder(board, ks, 'no')
        K.rows = lambda path, board=board, pos=pos, col=col, val=val: [
            dict(r, **{col: val}) if path == K.LADDER and (r['board'], r['position']) == (board, pos) else r
            for r in real(path)]
        try:
            K.ladder(board, ks, 'no')
        except SystemExit as e:
            assert '%s: %s/%s: ' % (K.LADDER, board, pos) in str(e), e
            continue
        finally:
            K.rows = real
        raise AssertionError('ladder accepted %s %s %s = %s' % (board, pos, col, val))


def test_reset_mask():
    # spec/keys/README.md "Settings reset at power-on": the board's reset keys as a mask; one ladder line gives one
    # window at a time, so a two-key reset, an unknown key or a key named twice is refused; - = none
    board = K.menu_board()
    br = [r for r in K.rows(K.BOARDS) if r['board'] == board][0]
    ks = K.keysets()[br['keyset']]
    wins = K.ladder(board, ks, br['mirror'])[2]
    assert br['reset'] == 'press'
    assert K.reset_mask(board, ks, 'press', wins) == 0x04
    assert K.reset_mask(board, ks, 'up', wins) == 0x01
    assert K.reset_mask(board, ks, '-', wins) == 0
    for bad in ('up+down', 'press+press', 'menu', ''):
        try:
            K.reset_mask(board, ks, bad, wins)
        except SystemExit:
            continue
        raise AssertionError('reset %r accepted' % bad)
    assert K.board_reset(board) == 'press'
    with open(os.path.join(ROOT, 'board', board, 'keys_cfg.h')) as f:
        assert '#define BOARD_KEY_RESET_MASK 0x04u' in f.read()


def enabled(pages):
    return {(n, d['label']) for n, _t, r in pages for d in r if d['kind'] != 'LINE' and not d['disabled']
            and not d.get('fw_off')}


def test_fw_pages():
    pages, cons = K.menu_pages(), K.consumers()
    # the first page and the pages its page rows open, in the order they are opened
    fw, info = K.fw_pages(pages, cons, K.stream_pages())
    tree = ['menu', 'picture', 'hub', 'details', 'white', 'colour', 'osd', 'led', 'settings', 'look0', 'look1', 'look2',
            'system']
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
    assert '#define BOARD_MENU_PAGES 13u' in h and '#define BOARD_MENU_SLOTS %du' % len(
        {d['slot'] for _n, _t, r in pages for d in r if 'slot' in d}) in h
    for n, _t, r in pages:
        for d in r:
            if 'slot' in d and n not in ('look1', 'look2'):  # the slots of look0
                assert '/* %s/%s */' % (n, d['label']) in c, (n, d['label'])
    # an item without a consumer row stops the build
    short = dict(cons)
    short.pop(('led', 'Lit'))
    try:
        K.menu_cfg_files(board, pages, short)
    except SystemExit as e:
        assert 'led/Lit' in str(e), e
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
    assert '#define BOARD_MENU_PAGES 14u' in h and '{ .kind = MENU_ROW_BACK, .disabled = false }' in c
    for name in ('', '_VOLUME', '_MUTE'):
        assert re.search(r'#define MENU_USE_AUDIO%s\s+MENU_USE_ABSENT\n' % name, h0), name
        assert re.search(r'#define MENU_USE_AUDIO%s\s+\d+u\n' % name, h), name
    for name in ('HDR', 'VRR', 'FREESYNC'):
        assert re.search(r'#define MENU_USE_%s\s+MENU_USE_ABSENT\n' % name, h0), name
        assert re.search(r'#define MENU_USE_%s\s+\d+u\n' % name, h), name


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
        K.menu_rows = lambda leds=None, rows=rows: rows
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
    test_fw_pages()
    test_second_board_menu()
    test_ladder_mirror()
    test_two_lines()
    test_ladder_parts()
    test_reset_mask()
    test_audio_menu()
    test_confirm_row()
    print('test_gen_keys: ok')


if __name__ == '__main__':
    main()
