#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test of tools/silmalib/device.py and copies.py: every command against the made-up device of fake_isp.py, which has the
recorded registers of the PCB800869 and made-up flash content. The person is a list of answers; the device's flash is what counts."""
import hashlib
import json
import os
import random
import re
import shutil
import stat
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path[:0] = [os.path.join(ROOT, 'tools'), os.path.join(ROOT, 'tests', 'host')]
import board_spec  # noqa: E402
import fwpkg  # noqa: E402
import learn_walk as W  # noqa: E402
import target_id  # noqa: E402
from fake_isp import Device, MARK, MARKER, SECTOR, SIZE  # noqa: E402
from silmalib import conf as Conf  # noqa: E402
from silmalib import copies as K  # noqa: E402
from silmalib import device as C  # noqa: E402

CHIP, BOARD, KEYS, SETTINGS = 'rl6492', 'pcb800869', 0x5F000, 0xBB000
NEW_ID, OLD_ID = 0x1234ABCD, 0x0BADF00D
fails = 0


def check(ok, what):
    global fails
    if not ok:
        fails += 1
        print('FAIL: ' + what)


def recorded(name):
    with open(os.path.join(ROOT, 'tests', 'host', 'device_reads', '%s_%s.json' % (BOARD, name)), encoding='utf-8') as fh:
        return json.load(fh)


def content(seed, sectors, gate_code):
    rnd, out = random.Random(seed), bytearray(b'\xff' * SIZE)
    for a in sectors:
        out[a:a + SECTOR] = rnd.randbytes(SECTOR)
    if not gate_code:
        out[MARKER:MARKER + SECTOR] = b'\xff' * SECTOR
    out[MARKER:MARKER + 2] = MARK
    return bytes(out)


FACTORY = content(1, [*range(0, 0x18000, SECTOR), KEYS, SETTINGS], True)
LAY = fwpkg.layout(BOARD)
NEW_KEYS, KSV = LAY['keys_start'], slice(LAY['ksv_at'], LAY['ksv_at'] + LAY['ksv_len'])
KEY_BLOCK = slice(KSV.start, KSV.stop + 320)


def key_sector(seed, ones=bytes([0x0F, 0xF0, 0x33, 0xCC, 0x5A])):
    """made-up bytes with a KSV of 20 ones and keys without a top bit (spec/update/keys.md KM.VALID, KM.PCSHAPE)"""
    out = bytearray(random.Random(seed).randbytes(SECTOR))
    out[KEY_BLOCK] = bytes(b & 0x7F for b in out[KEY_BLOCK])
    out[KSV] = ones
    return bytes(out)


KEY_BYTES = key_sector(5)
FACTORY = FACTORY[:KEYS] + KEY_BYTES + FACTORY[KEYS + SECTOR:]
BANK0 = content(2, [*range(0, 0x7000, SECTOR), 0x8000], False)[:0x10000]
LOADER = content(3, range(0, 0x3000, SECTOR), False)[:0x10000]
HOME = C.HEADER_MAGIC + bytes(random.Random(4).randbytes(SECTOR - 4))
CODE = {ones: key_sector(6, ones) for ones in (bytes(5), bytes([0xF0, 0x0F, 0xCC, 0x33, 0xA5]))}     # code of the updater layout at the old place: 0 and 20 ones


class Cable(Device):
    """the device with the debug slave of a Silma that runs in it"""
    see = None
    ident = {hashlib.sha256(b).digest(): NEW_ID for b in (BANK0, LOADER)}
    state, silma_mode, age_ms = 7, 1, 60000
    said, caps = b'', bytes([0x11, 0x0A, 0x84])         # the panel id record of an older image; the panel's first answer
    pins_after = None                               # so long after a start the firmware has set its pins
    since, last_35 = 0.0, -1.0
    away, began, until = True, 0.0, 0.0

    def xfer(self, addr, data, n=0):
        if addr != 0x35:
            if not self.halted and self.now - self.last_35 < 0.015:
                self.wrong.append('a halt right after a transfer to 0x35')
            return Device.xfer(self, addr, data, n)
        self.turn(self.last_35)
        self.last_35 = self.now
        if self.away:
            raise OSError(121, 'Remote I/O error')
        n_id = self.ident.get(hashlib.sha256(bytes(self.flash[:0x10000])).digest())
        if n_id is None or not self.power or self.halted or not self.runs:
            raise OSError(121, 'Remote I/O error')
        if data:
            self.asked = data[1] << 8 | data[2], data[3]
            return b''
        block = bytearray(0x100)
        block[0:4], block[0x0C:0x10] = b'ST\x01' + bytes([self.silma_mode]), n_id.to_bytes(4, 'big')
        block[4:8] = self.age_ms.to_bytes(4, 'big')
        block[0x40:0x44], block[0x50:0x53] = b'PL\x03' + bytes([self.state]), self.caps
        block[0xD0:0xD0 + len(self.said)] = self.said
        at, k = self.asked
        out = bytes(block[at - 0xD800:at - 0xD800 + k])
        return bytes([0xBB, k]) + out + bytes([sum(out) & 0xFF])

    def turn(self, last):
        """the slave is at the other address until somebody knocks for 40 ms without a gap of 20 ms; then it stays for 150 ms"""
        if self.now - last > 0.020 and self.now > self.until:
            self.away, self.began = True, self.now
        if self.away and self.now - self.began > 0.040:
            self.away, self.until = False, self.now + 0.150

    def monitor(self):
        return self.see

    def reset(self):
        Device.reset(self)
        self.since, self.late = self.now, self.page_regs
        if self.pins_after is not None:
            self.page_regs = {k: 0 if k >> 8 == 0x10 else v for k, v in self.late.items()}

    def sleep(self, s):
        Device.sleep(self, s)
        if self.pins_after is not None and self.now - self.since > self.pins_after:
            self.page_regs = self.late


class Person:
    """gives its answers in their order; one that is (word, answer) is left out when the question has not that word"""
    def __init__(self, *answers):
        self.answers, self.text = list(answers), ''

    def say(self, text='', indent=0):
        self.text += text + '\n'

    def line(self, prompt, idle=None):
        self.text += prompt + '\n'
        if not self.answers:
            raise W.Ended()
        while isinstance(self.answers[0], tuple):
            word, answer = self.answers.pop(0)
            if word in prompt:
                return answer
        return self.answers.pop(0)


def image(folder, board=BOARD, chip=CHIP, layout=None, damage=None, learner=False, panel=None, code=None, loader=True):
    """what tools/pack.py leaves for an image of bank 0. CODE: one with the updater, its home bank (the header) and bank 5 with CODE at the
    old place of the keys"""
    os.makedirs(folder)
    sha = lambda b: hashlib.sha256(b).hexdigest()  # noqa: E731
    fmap = board_spec.flash_map(ROOT, board)
    rows = ''.join('0x%05X\t0x1000\t%s\n' % (a, sha(BANK0[a:a + SECTOR])) for a in range(0, 0x10000, SECTOR))
    m = {'build_id': '0x%08X' % NEW_ID, 'bank0': {'file': 'b0.bin', 'sha256': sha(BANK0)}, 'sectors': {'file': 's.tsv', 'count': 16}}
    if learner:
        m.update(learn=True, chip=chip, board=board)
    else:
        m.update(target=target_id.expected(ROOT, chip, board, fmap), flash={'board': board, 'jedec': fmap['jedec'], 'protect': [
            {'start': hex(s), 'size': hex(n), 'reason': r} for s, n, r, _ in fmap['protect']]})
    if layout:
        m['layout'] = layout
    if panel:
        m['panel'] = panel
    if code:
        banks = {0: LOADER, 1: b'\xff' * 0x7000 + HOME + b'\xff' * 0x8000, 5: b'\xff' * 0xF000 + code}
        rows = ''.join('0x%05X\t0x1000\t%s\n' % (n << 16 | a, sha(b[a:a + SECTOR])) for n, b in banks.items() for a in range(0, 0x10000, SECTOR)
                       if n or loader)
        m['layout'], m['sectors']['count'] = 'l1b', 16 * (len(banks) - (not loader))
        m['flash']['protect'] = [{'start': hex(s), 'size': hex(n), 'reason': r} for s, n, r, _ in board_spec.flash_map(ROOT, board, 'l1b')['protect']]
        for n, b in banks.items():
            m['bank%d' % n] = {'file': 'k%d.bin' % n, 'sha256': sha(b)}
            with open(os.path.join(folder, 'k%d.bin' % n), 'wb') as fh:
                fh.write(b)
    for name, data in (('b0.bin', bytes([BANK0[0] ^ 1]) + BANK0[1:] if damage else BANK0), ('s.tsv', ('# list\n' + rows).encode()),
                       ('manifest.json', json.dumps(m).encode())):
        with open(os.path.join(folder, name), 'wb') as fh:
            fh.write(data)
    return folder


TMP = tempfile.mkdtemp(prefix='silma-device-cmds-')
IMAGE = image(os.path.join(TMP, 'image'))


def do(dev, name, *args, answers=(), copies='copies', root=ROOT):
    """-> (exit status, all text)"""
    ui = Person(*answers)
    ui.commands = C.Commands(dev, ui, os.path.join(TMP, copies), root)
    code = C.run(ui.commands, name, args)
    if not dev.power:
        dev.halted = False
    check(not dev.halted or bool(ui.commands.f.lost), '%s: the device is not left standing' % name)
    check(not dev.wrong, '%s: %s' % (name, dev.wrong))
    return code, ui.text


def factory(**kw):
    return Cable(FACTORY, recorded('picture'), **kw)


def look():
    dev = factory()
    code, text = do(dev, 'detect')
    check(code == 0 and 'RTD2556VD' in text and '"PCB800869"' in text and '2048 x 1536' in text and 'not Silma' in text, 'detect: ' + text)
    check(dev.flash == FACTORY and not dev.erased and not dev.programmed, 'detect writes nothing')
    dev = Cable(FACTORY, recorded('off'))
    code, text = do(dev, 'detect')
    check(code == 0 and 'none now' in text, 'detect without a picture: ' + text)
    dev = factory()
    dev.pins_after = 3.0
    dev.reset()
    code, text = do(dev, 'detect')
    check(code == 0 and '"PCB800869"' in text, 'detect right after a start waits for the pins: ' + text)
    other = recorded('picture')
    other['regs']['0x1031'] = '00'
    code, text = do(Cable(FACTORY, other), 'detect')
    check(code == 1 and './silma learn' in text, 'detect: a board of another kind')
    code, text = do(Cable(FACTORY, {'regs': {'0x0000': '12'}, 'latches': {}}), 'detect')
    check(code == 1 and 'does not run on this chip' in text, 'detect: another chip')
    dev = factory()
    dev.cut()
    code, text = do(dev, 'detect')
    check(code == 1 and 'cable' in text, 'detect: no power')
    check(do(factory(), 'status')[0] == 1, 'status: no Silma')


def stopped():
    """a Silma that stopped at its start (bad data of the panel in the image): the clock of the link runs, no timing is set, the pins are those of a
    panel that is off. It is still this board, it shows no picture, and an install asks nothing more than usual"""
    lit, off = recorded('picture'), recorded('off')
    read = dict(off, link='read', regs=dict({k: '00' for k in lit['regs']}, **off['regs']))
    read['regs']['0x01C8'] = lit['regs']['0x01C8']
    dev = Cable(BANK0 + FACTORY[0x10000:], read)
    dev.state, dev.said, dev.caps = 10, b'ID' + bytes([0x14]) + bytes(12), bytes(3)
    code, text = do(dev, 'detect')
    check(code == 0 and '"PCB800869"' in text and 'none now' in text and '0 x 0' not in text, 'detect of a stopped Silma: ' + text)
    dev.flash[0] ^= 1
    code, text = do(dev, 'install', IMAGE, answers=['write'], copies='stopped')
    check(dev.flash[:0x10000] == BANK0 and 'printed on the circuit' not in text, 'install over a stopped Silma: ' + text)


def round_trip():
    dev = factory()
    code, text = do(dev, 'install', IMAGE, answers=['write'])
    want = BANK0 + FACTORY[0x10000:]
    check(code == 0 and dev.flash == want and dev.runs and '%08X answers' % NEW_ID in text, 'install: ' + text)
    found = K.listed(os.path.join(TMP, 'copies'))
    check(len(found) == 1 and found[0][1]['silma'] == 'no' and found[0][1]['board'] == BOARD, 'install saved a copy')
    copy = found[0][0]
    check(K.load(copy)[0] == FACTORY and './silma restore ' + copy in text, 'the copy is the flash, and the text names it')
    check(all(stat.S_IMODE(os.stat(p).st_mode) == 0o600 for p in (copy, copy[:-4] + '.txt')), 'only its owner can read a copy')
    code, text = do(dev, 'status')
    check(code == 0 and '%08X' % NEW_ID in text and 'All is well' in text, 'status: ' + text)
    for state, words in ((10, 'panel cable'), (11, 'No picture comes in'), (3, 'ten seconds')):
        dev.state = state
        check(words in do(dev, 'status')[1], 'status: panel state %d' % state)
    size = bytes([0x01, 0x50, 0x80, 0xA0, 0x70, 0x38, 0x0E, 0x40])                 # 1920 x 1080 in the panel's own form
    for state, result, words, never in ((10, 2, 'ANOTHER PANEL. The panel says it is "XMP 0133", 1920 x 1080 pixels.', 'both ends'),
                                        (7, 1, 'All is well', 'ANOTHER'), (7, 3, 'nothing that could be read', 'XMP'),
                                        (10, 1, 'both ends', 'ANOTHER')):
        dev.state, dev.said = state, b'ID' + bytes([result, 0x61, 0xB0, 0x33, 0x01]) + size
        text = ' '.join(do(dev, 'status')[1].split())
        check(words in text and never not in text, 'status: panel state %d, id result %d: %s' % (state, result, text))
        check(('"XMP 0133", 1920 x 1080 pixels' in text) == (result != 3), 'status: the id: ' + text)
    dev.state, dev.said, dev.caps = 10, b'ID' + bytes([0x14]) + bytes(12), bytes(3)
    text = ' '.join(do(dev, 'status')[1].split())
    check('BAD PANEL DATA' in text and '(check 4)' in text and './silma install' in text and 'both ends' not in text and
          'panel says it is' not in text, 'status: bad data of the panel in the image: ' + text)
    dev.caps = type(dev).caps
    another_panel(dev)
    dev.state, dev.said, dev.caps = 10, b'', bytes(3)
    check('The panel does not answer' in do(dev, 'status')[1], 'status: a silent panel')
    dev.caps = type(dev).caps
    dev.state, dev.age_ms = 0, 900
    check('ten seconds' in do(dev, 'status')[1], 'status: just started is not asleep')
    dev.state, dev.age_ms = 7, 60000
    code, text = do(dev, 'install', IMAGE, answers=['write'])
    check(code == 0 and './silma restore ' + copy in text and len(K.listed(os.path.join(TMP, 'copies'))) == 2, 'a second install names the first copy')
    check([facts['silma'] for _, facts in K.listed(os.path.join(TMP, 'copies'))] == ['no', 'yes'], 'a copy of Silma is not the way back')
    code, text = do(dev, 'restore')
    check(code == 0 and text.index(os.path.basename(copy)) < text.index('holds: Silma'), 'restore lists the copies')
    with_new_keys = bytearray(dev.flash)
    with_new_keys[KEYS + 7] ^= 0x55
    dev.flash = bytearray(with_new_keys)
    code, text = do(dev, 'restore', copy, answers=['write'])
    want = FACTORY[:KEYS] + bytes(with_new_keys[KEYS:KEYS + SECTOR]) + FACTORY[KEYS + SECTOR:]
    check(code == 0 and dev.flash == want and 'keeps its own' in text and KEYS not in dev.erased, 'restore: all but the keys: ' + text)
    check('Copy ' in do(dev, 'restore', os.path.basename(copy))[1], 'restore: a copy by the name of the list')
    log = ''.join(open(os.path.join(TMP, 'copies', n), encoding='utf-8').read() for n in os.listdir(os.path.join(TMP, 'copies'))
                  if not n.endswith('.bin'))
    check(not any(KEY_BYTES[i:i + 4].hex() in log.lower().replace(' ', '') for i in range(0, SECTOR, 4)), 'no key bytes in a text')


def another_panel(dev):
    """what status says to do, by what silma.conf and the panel's file say"""
    name = os.path.join(ROOT, 'tests', 'host', 'hw_examples', 'panels', 'example_fhd_133.conf')         # 1920 x 1080
    line = '"accept panel id = XMP 0199"'
    fhd, none = Conf.read(name, 'panel'), Conf.read(name, 'panel')
    none.sections['reports']['ids'] = Conf.Value('not read yet', '', 1)
    old = Conf.read(os.path.join(ROOT, 'hw', 'panels', 'lp097qx1.conf'), 'panel')
    size, no_size = bytes([0x01, 0x50, 0x80, 0xA0, 0x70, 0x38, 0x0E, 0x40]), bytes(8)
    v199, v133 = bytes([0x61, 0xB0, 0x99, 0x01]), bytes([0x61, 0xB0, 0x33, 0x01])
    dev.state = 10
    for what, said, args, words, never in (
            ('no silma.conf', v199 + size, (), line, 'already'), ('another version', v199 + size, (fhd, ''), line, 'already'),
            ('another line in silma.conf', v199 + size, (fhd, 'XMP 0134'), line, 'already'),
            ('no size', v199 + no_size, (fhd, ''), line, 'already'),
            ('another size', v199 + size, (old, ''), '2048 x 1536 pixels, so an image made from it does not fit', 'accept panel id'),
            ('the line is there', v199 + size, (fhd, 'XMP 0199'), 'already', 'sticker'),
            ('the file has it', v133 + size, (fhd, ''), 'already', 'sticker'),
            ('the file has no id', v199 + size, (none, ''), 'already', 'sticker')):
        dev.said = b'ID\x02' + said
        code, text = do(dev, 'status', *args)
        text = ' '.join(text.split())
        check(code == 1 and 'ANOTHER PANEL' in text and words in text and never not in text and './silma build' in text,
              'status, another panel, %s: %s' % (what, text))


def refusals():
    cases = [
        ('no word', factory(), IMAGE, ['yes'], 'Nothing was written'),
        ('no answer', factory(), IMAGE, [], 'Nothing was written'),
        ('another flash', factory(jedec='C22014'), IMAGE, ['write'], 'C22014'),
        ('no flash', factory(jedec='FFFFFF'), IMAGE, ['write'], 'None'),
        ('a damaged image', factory(), image(os.path.join(TMP, 'bad'), damage=True), ['write'], 'damaged'),
        ('an image that does not say where its keys are', factory(), image(os.path.join(TMP, 'l1b'), layout='l1b'), ['write'], 'does not say where'),
        ('an image with the updater and no tool', factory(), image(os.path.join(TMP, 'updater'), code=CODE[bytes(5)]), ['write'], 'no tool here'),
        ('an image with the updater without its loader', factory(), image(os.path.join(TMP, 'loaderless'), code=CODE[bytes(5)], loader=False),
         ['write'], 'needs its loader'),
        ('an image for another chip', factory(), image(os.path.join(TMP, 't'), 'rtd2556t_97', 'rl6432'), ['write'], 'RTD2556T'),
        ('the learner', factory(), image(os.path.join(TMP, 'learner'), learner=True), ['write'], 'learner'),
        ('no image', factory(), TMP, ['write'], 'no image'),
    ]
    other = recorded('picture')
    other['regs']['0x1031'] = '00'
    cases.append(('pins of another board', Cable(FACTORY, other), IMAGE, ['PCB800869', 'write'], 'pins'))
    for what, dev, folder, answers, words in cases:
        code, text = do(dev, 'install', folder, answers=answers, copies='none')
        check(code == 1 and words in text and dev.flash == FACTORY and not dev.erased, 'install, %s: %s' % (what, text))
    twin = image(os.path.join(TMP, 'twin'))             # another board with the same chip and flash
    with open(os.path.join(twin, 'manifest.json'), encoding='utf-8') as fh:
        m = json.load(fh)
    m['flash']['board'] = 'rtd2556t_97'
    with open(os.path.join(twin, 'manifest.json'), 'w', encoding='utf-8') as fh:
        json.dump(m, fh)
    dev = factory()
    code, text = do(dev, 'install', twin, answers=['write'], copies='none')
    check(code == 1 and 'The device is the board' in text and dev.flash == FACTORY and not dev.erased, 'install, another board: ' + text)
    check(not os.path.exists(os.path.join(TMP, 'none')) or not K.listed(os.path.join(TMP, 'none')), 'a refused install leaves no copy')
    root = os.path.join(TMP, 'root')
    os.makedirs(os.path.join(root, 'hw', 'panels'))
    os.symlink(os.path.join(ROOT, 'spec'), os.path.join(root, 'spec'))
    for name in ('boards', 'chips', 'tested.conf'):
        os.symlink(os.path.join(ROOT, 'hw', name), os.path.join(root, 'hw', name))
    with open(os.path.join(ROOT, 'hw', 'panels', 'lp097qx1.conf'), encoding='utf-8') as fh:
        text, n = re.subn(r'(?m)^(resolution\s*=).*$', r'\1 1920 x 1080   # another one', fh.read())
    check(n == 1, 'the panel file has one resolution')
    with open(os.path.join(root, 'hw', 'panels', 'lp097qx1.conf'), 'w', encoding='utf-8') as fh:
        fh.write(text)
    dev = factory()
    code, text = do(dev, 'install', IMAGE, answers=['write'], copies='none', root=root)
    check(code == 1 and '1920 x 1080' in text and not dev.erased, 'install, a panel of another size: ' + text)
    # an image for the board with another panel is held against that panel, not against the board's own one
    dev = factory()
    os.symlink(os.path.join(ROOT, 'hw', 'panels', '097l1jy12a.conf'), os.path.join(root, 'hw', 'panels', '097l1jy12a.conf'))
    code, text = do(dev, 'install', image(os.path.join(TMP, 'pair'), panel='097l1jy12a'), answers=['no'], copies='none', root=root)
    check(code == 1 and 'ok    panel' in text and '1920' not in text and not dev.erased, 'install, the panel of the pair: ' + text)
    copy = K.listed(os.path.join(TMP, 'copies'))[0][0]
    for what, dev in (('another flash', factory(jedec='C22014')), ('pins of another board', Cable(FACTORY, other))):
        code, text = do(dev, 'restore', copy, answers=['PCB800869', 'write'])
        check(code == 1 and dev.flash == FACTORY and not dev.erased, 'restore, %s: %s' % (what, text))
    bad = os.path.join(TMP, 'silma-backup-x.bin')
    shutil.copy(copy, bad)
    check('text file' in do(factory(), 'restore', bad, answers=['write'])[1], 'restore: a copy without its text')
    shutil.copy(copy[:-4] + '.txt', bad[:-4] + '.txt')
    with open(bad, 'r+b') as fh:
        fh.write(b'\x00\x01')
    check('damaged' in do(factory(), 'restore', bad, answers=['write'])[1], 'restore: a damaged copy')


def cuts():
    """the power goes in the middle of a write; the same command completes it, and the first copy is still the way back"""
    whole = factory()
    do(whole, 'install', IMAGE, answers=['write'], copies='cuts0')
    for n, back in enumerate((60, 900, 2500, 4500)):
        dev, folder = factory(), 'cuts%d' % (n + 1)
        dev.at[whole.count - back] = 'cut'
        code, text = do(dev, 'install', IMAGE, answers=['write'], copies=folder)
        dev.power_up()
        if dev.flash[:0x10000] == BANK0:
            continue                                # the cut came after the end of the write
        check(code == 1 and not dev.runs and 'does not start now' in text, 'cut %d: %s' % (n, text))
        code, text = do(dev, 'install', IMAGE, answers=['PCB800786', 'write'], copies=folder)
        check(code == 1 and 'not the text' in text, 'a cut device and another printed text: ' + text)
        code, text = do(dev, 'install', IMAGE, answers=['pcb 800869', 'write'], copies=folder)
        first = K.listed(os.path.join(TMP, folder))[0][0]
        check(code == 0 and dev.flash == BANK0 + FACTORY[0x10000:] and dev.runs, 'the same command again: ' + text)
        code, text = do(dev, 'restore', first, answers=['write'])
        check(code == 0 and dev.flash == FACTORY and dev.runs, 'and back again: ' + text)


def learner():
    """what the walk needs of the cable"""
    dev = factory()
    c = C.Commands(dev, Person(), os.path.join(TMP, 'learn'))
    asked = []

    def make(chip, folder='learner'):
        asked.append(chip)
        return folder and os.path.join(TMP, folder)
    h = C.Hands(c, make)
    check(h.read()['chip'] == CHIP and h.flash() == (1, bytes.fromhex('5E6014')) and not asked, 'the walk reads the device; no learner for a known board')
    new = recorded('picture')
    new['regs']['0x1031'] = '00'
    n = C.Hands(C.Commands(Cable(FACTORY, new), Person(), TMP), make)
    check(n.read()['link'] == n.read()['link'] == 'read' and asked == [CHIP], 'the learner is made once, after the first read: %s' % asked)
    for folder in (None, 'image', 'bad'):
        try:
            C.Hands(c, lambda chip, folder=folder: make(chip, folder)).make(CHIP)
            check(False, 'no learner in %s, and it is taken' % folder)
        except W.Stop:
            pass
    h.copy_flash(c.ui.say)
    check(dev.runs and dev.flash == FACTORY and h.copy in h.way_back, 'the walk has its copy')
    check(h.write_learner(CHIP, c.ui.say) == 0x1012 and dev.flash == BANK0 + FACTORY[0x10000:] and dev.runs, 'the learner is written')
    try:
        h.write_learner('rl6432', c.ui.say)
        check(False, 'a learner for another chip is refused')
    except W.Stop:
        pass


def computer():
    drm = os.path.join(TMP, 'drm')
    for name, status, bus in (('card1-HDMI-A-1', 'disconnected', 20), ('card1-HDMI-A-2', 'connected', 21)):
        os.makedirs(os.path.join(drm, name, 'ddc', 'i2c-dev', 'i2c-%d' % bus))
        with open(os.path.join(drm, name, 'status'), 'w', encoding='utf-8') as fh:
            fh.write(status + '\n')
    check([(os.path.basename(p), c, n) for p, c, n in C.outputs(drm)] == [('card1-HDMI-A-2', True, 21), ('card1-HDMI-A-1', False, 20)],
          'the display outputs, connected ones first')
    size, part = C.part_of(ROOT, '5E6014')
    check(size == SIZE and part.open_clear == (0xFC, 0x41) and part.lock == 0xFC, 'the flash part of the board: %r' % (part,))
    for jedec in ('123456', '1F2500'):
        try:
            C.part_of(ROOT, jedec)
            check(False, 'flash %s is refused' % jedec)
        except C.Stop as e:
            check(re.search('not known|cannot write', str(e)), str(e))


if __name__ == '__main__':
    for part in (look, stopped, round_trip, refusals, cuts, learner, computer):
        part()
    shutil.rmtree(TMP)
    print('test_device_cmds: %s' % ('%d FAILED' % fails if fails else 'PASS'))
    sys.exit(1 if fails else 0)
