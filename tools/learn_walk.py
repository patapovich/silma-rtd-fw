#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""learn_walk.py: leads a person through learning a device nobody has a file for (spec/learn/README.md "The walk")

The order: read the working device with a picture and without one, write the learner, hold the pins, let the device tell what it
can, ask the person for what only eyes and fingers can tell, write the board file and the panel file. Before every step the person
reads what is about to happen, and every end says what is in the device now and how to get back.

    Walk(hands, ui, folder).run() -> 0 = both files are written, 1 = it stopped, the text said why

HANDS has the cable: class Hands names what it must do. UI has the person: class Terminal. FOLDER keeps the reads, what is known
of the device and moves.log, a line for every pin BEFORE it moves. With the reads and device.json in it the walk goes on with the
learner that is in the device.

    learn_walk.py FOLDER --bus N [--monitor FILE]
        for a device that has the learner already; FILE = /sys/class/drm/<port>/status of the computer"""
import argparse
import collections
import json
import os
import re
import select
import sys
import textwrap
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import device_read as D  # noqa: E402
import learn_files as F  # noqa: E402
import learner as L  # noqa: E402

WIDTH = 100
IDLE_S = 1.5                    # how often a question that waits lets the device be spoken to (LN_HEARD_MS is 30 s)
PICTURE_READS, READ_GAP_S = 3, 5.0      # a lamp may stand with a picture as without one, by chance
SLEEP_S = 25.0                  # the factory firmware takes this long to put everything to sleep
SHOWS = 5                       # looks at one pin
FACTS = 'device.json'
LAMPS = ('red', 'green', 'blue', 'white', 'amber')
KEY_TEXT = {'press': 'the MIDDLE'}        # a key of keysets.tsv whose name is no word for a person
BUTTONS = ('no buttons', 'other buttons than these')


class Stop(Exception):
    """the walk ends here without files; the text is for the person"""


class Ended(Exception):
    """no more answers"""


class Hands:
    """What the walk needs from the program that has the cable. READ and WRITE halt the device's MCU and let it go on."""
    leave = ()                  # function registers never let go: a switch of a voltage a plugged cable could carry away
    way_back = 'put the copy of the flash back that was made before the learner was written'

    def read(self):
        """one read: device_read.Reader.device(); device_read.Busy = try again"""
        raise NotImplementedError

    def flash(self):
        """(size in MB, the three ID bytes)"""
        raise NotImplementedError

    def copy_flash(self, say):
        """a copy of the whole flash read twice and saved on this computer; one that is there already stays -> what it tells about the keys of
        the board, a line for the board file, or None"""
        raise NotImplementedError

    def write_learner(self, chip, say):
        """the learner written and started -> function register of the pin that was raised for the write, or None"""
        raise NotImplementedError

    def picture_off(self):
        """switch this computer's picture on the cable off; False = the person has to"""
        return False

    def monitor(self):
        """does this computer see a monitor on the cable? None = it cannot tell"""
        return None

    def send(self, data):
        """one write to the debug slave 0x35"""
        raise NotImplementedError

    def recv(self, n):
        raise NotImplementedError

    def sleep(self, seconds):
        time.sleep(seconds)

    def clock(self):
        return time.monotonic()


class Terminal:
    """the person at a terminal"""

    def __init__(self, out=None, inp=None):
        self.out, self.inp, self.typed = out or sys.stdout, inp or sys.stdin, b''

    def say(self, text='', indent=0):
        for para in text.split('\n'):
            print(textwrap.fill(para, WIDTH, initial_indent=' ' * indent, subsequent_indent=' ' * indent,
                                break_long_words=False, break_on_hyphens=False), file=self.out)
        self.out.flush()

    def line(self, prompt, idle=None):
        """one line; IDLE is called again and again while the person thinks"""
        print(prompt, end='', file=self.out, flush=True)
        while b'\n' not in self.typed:                  # its own buffer: select() does not see what a file object has read
            if idle and not select.select([self.inp], [], [], IDLE_S)[0]:
                idle()
                continue
            more = os.read(self.inp.fileno(), 1024)
            if not more:
                print(file=self.out)
                raise Ended()
            self.typed += more
        text, self.typed = self.typed.split(b'\n', 1)
        return text.decode('utf-8', 'replace').strip()

    def choose(self, question, options, idle=None):
        """the place of the option the person picks"""
        self.say(question, 3)
        for n, text in enumerate(options, 1):
            self.say('%2d  %s' % (n, text), 5)
        while True:
            a = self.line('   Your answer: ', idle)
            if a.isdigit() and 1 <= int(a) <= len(options):
                return int(a) - 1
            self.say('Type a number from 1 to %d.' % len(options), 3)


def key_sets(root=L.ROOT):
    """{name: ([keys], what it is)} of spec/keys/keysets.tsv"""
    out, head = collections.OrderedDict(), None
    with open(os.path.join(root, 'spec', 'keys', 'keysets.tsv'), encoding='utf-8') as fh:
        for ln in fh:
            cells = ln.rstrip('\n').split('\t')
            if not ln.strip() or ln[0] == '#':
                continue
            if head is None:
                head = cells
                continue
            r = dict(zip(head, cells))
            keys, what = out.setdefault(r['keyset'], ([], r.get('note', '')))
            keys.append(r['key'])
    return out


def file_name(text):
    """as hw/README.md wants it: small letters, digits and _"""
    return re.sub(r'[^a-z0-9]+', '_', text.lower()).strip('_')


def new_path(folder, name):
    """FOLDER/NAME.conf, with a number when there is one already: no file is written over"""
    os.makedirs(folder, exist_ok=True)
    n, path = 1, os.path.join(folder, name + '.conf')
    while os.path.exists(path):
        n += 1
        path = os.path.join(folder, '%s_%d.conf' % (name, n))
    return path


class Walk:
    def __init__(self, hands, ui, folder, root=L.ROOT, day=None):
        self.h, self.ui, self.folder, self.root = hands, ui, folder, root
        self.day = day or time.strftime('%Y-%m-%d')
        self.plans = D.plans(root)
        self.files = ()                                 # paths of the board file and the panel file, at the end
        self.wrote, self.busy = None, False             # wrote: None, 'part' (the write did not end), 'learner'
        os.makedirs(folder, exist_ok=True)
        self.dev = L.Learner(hands.send, hands.recv, hands.sleep, self.log)

    # ---- the folder
    def log(self, text):
        with open(os.path.join(self.folder, 'moves.log'), 'a', encoding='utf-8') as fh:
            fh.write('%s %10.3f %s\n' % (time.strftime('%F %T'), self.h.clock(), text))
            fh.flush()
            os.fsync(fh.fileno())

    def _load(self, name):
        path = os.path.join(self.folder, name)
        if not os.path.exists(path):
            return None
        with open(path, encoding='utf-8') as fh:
            return json.load(fh)

    def _save(self, name, data):
        path = os.path.join(self.folder, name)
        with open(path + '.new', 'w', encoding='utf-8') as fh:
            json.dump(data, fh, indent=1)
            fh.write('\n')
        os.replace(path + '.new', path)

    # ---- the whole of it
    def run(self):
        try:
            facts = self._load(FACTS)
            pictures = [r for r in (self._load('picture%d.json' % n) for n in range(1, PICTURE_READS + 1)) if r]
            off = self._load('off.json')
            if facts:
                if not pictures or not off:
                    raise Stop('%s has no reads of the device with its own firmware, and the learner cannot be told how the pins '
                               'were held.' % self.folder)
                self.wrote = 'learner' if facts['written'] else 'part'
                self.ui.say('Going on from where the walk stopped; the reads of the device are in %s.' % self.folder)
            else:
                pictures, off = self.read_device()
            if self.wrote != 'learner':
                facts = self.write(pictures[0]['chip'])
            self.learn(facts, pictures, off)
            return 0
        except Stop as e:
            self.ui.say('\nSTOP: %s' % e)
        except (Ended, KeyboardInterrupt):
            self.ui.say('\nNo answer: the walk ends here.')
        except (L.Refused, L.Silent, D.Busy, OSError) as e:
            self.ui.say('\nSTOP: the device did not do what it was asked (%s). Is the cable in, and does the device have power?' % e)
        finally:
            self.quiet()
        self.ui.say('No file was written.')
        self.left_in_device()
        return 1

    def quiet(self):
        """link, light and supply off, whatever happened; without it the learner does the same after 30 s"""
        if self.busy:
            self.busy = False
            try:
                self.dev.dark()
            except (L.Refused, L.Silent, OSError) as e:
                self.log('dark failed: %s' % e)

    def left_in_device(self):
        if self.wrote:
            self.ui.say(("The device holds Silma's learner now; it shows no picture as a monitor." if self.wrote == 'learner' else
                         'The learner was written only in part, so the device does not start. The cable still reaches it.') +
                        ' The way back:\n%s' % self.h.way_back)
            self.ui.say('To try again from here: the same command with the same folder, %s.' % self.folder)
        else:
            self.ui.say('Nothing was written to the device; it has the firmware it had.')

    # ---- 1 and 2: the device with its own firmware, reads only
    def _read(self):
        for _ in range(5):
            try:
                return self.h.read()
            except D.Busy:
                self.h.sleep(0.5)
        raise Stop('the device is busy all the time; it could not be read.')

    def read_device(self):
        ui = self.ui
        ui.say('Asking the device on the cable ...')
        first = self._read()
        chip = first['chip']
        if chip is None:
            raise Stop('this is no chip Silma knows.')
        if chip not in F.CHIP_NAME:
            raise Stop('there is no learner for this chip yet (%s).' % chip)
        plan = self.plans['chips'][chip]
        if first['link'] != 'read':
            raise Stop('the device shows no picture now. Silma learns from a device that works: connect the computer, set its screen '
                       'output to "extend", wait until the picture is there, and start again.')
        link, pic = D.link(plan, first), D.pins(plan, first)
        ui.say('  chip   %s\n  panel  %d x %d, %d lanes' % (F.CHIP_NAME[chip], link['h active'], link['v active'], link['lanes']))
        known = [name for name, bad in D.boards(self.plans, chip, pic) if not bad]
        if known:
            raise Stop('Silma knows this board already: %s. There is nothing to learn.' % ' or '.join(known))
        ui.say('  board  none Silma knows\n')
        ui.say('Silma can learn it from the device itself, because the device works: what its own firmware does to the board and the '
               'panel is right for them. Silma reads that, repeats it one pin at a time, and asks you what you see.\n')
        ui.say('  You need    your eyes on the screen and on the board. No data sheet, no meter.')
        ui.say('  It takes    about 10 minutes. The screen goes dark several times: read this on another one.')
        ui.say("  It changes  the firmware of the device: the learner replaces it. A copy of it is saved first.")
        ui.say('  Before      unplug everything from the board but its power, the panel and this cable.')
        if ui.line('Type  write  to go on (anything else stops here): ').lower() != 'write':
            raise Stop('you did not type write.')
        ui.say('\n1/6  Reading how the firmware holds the board with a picture ...')
        pictures = [first]
        while len(pictures) < PICTURE_READS:
            self.h.sleep(READ_GAP_S)
            r = self._read()
            if r['link'] != 'read':
                raise Stop('the picture went away during the reads.')
            pictures.append(r)
        ui.say('2/6  ... and without one.')
        for _ in range(3):
            if not self.h.picture_off():
                ui.line('     Switch this computer\'s output to the device off (the settings of its displays). Then press Enter: ')
            self.h.sleep(SLEEP_S)
            off = self._read()
            if off['link'] == 'off':
                break
            ui.say('The device still sends a picture to its panel.', 5)
        else:
            raise Stop('the panel never went to sleep. Is another computer or player connected to the device?')
        for n, r in enumerate(pictures, 1):
            self._save('picture%d.json' % n, r)
        self._save('off.json', off)
        return pictures, off

    # ---- 3
    def write(self, chip):
        ui = self.ui
        size, jedec = self.h.flash()
        facts = {'written': False, 'flash': [size, bytes(jedec).hex()], 'write_protect': None}
        ui.say("3/6  Saving a copy of the flash, then writing the learner ...")
        facts['keys'] = self.h.copy_flash(lambda t: ui.say(t, 5))
        self._save(FACTS, facts)
        self.wrote = 'part'                             # from the first byte on the firmware before is gone
        wp = self.h.write_learner(chip, lambda t: ui.say(t, 5))
        facts.update(written=True, write_protect=None if wp is None else '0x%04X' % wp)
        self._save(FACTS, facts)
        self.wrote = 'learner'
        return facts

    # ---- 4 to 6: the learner is in the device
    def learn(self, facts, pictures, off_read):
        ui, dev = self.ui, self.dev
        chip = pictures[0]['chip']
        plan = self.plans['chips'][chip]
        pics, off = [D.pins(plan, r) for r in pictures], D.pins(plan, off_read)
        link = D.link(plan, pictures[0])
        names = F.pin_names(self.plans, chip)
        self.names = names
        pins, unclear = L.table(pics[0], off, pics[1:])
        ui.say('4/6  Holding every pin as the firmware held it without a picture, then moving one at a time. Every pin gets only into '
               'a state it was seen in on this very board, or is let go for a second as at every switch-on.')
        b = dev.block()
        if b[L.P['LB_STATE']] == L.P['LS_HELD']:        # from a walk before: its table may be another one
            dev.free()
        dev.load(pins)
        dev.hold()
        moving = L.moving(pins)
        ui.say('%d pins are set by that firmware, %d of them move with the picture: %s.' % (
            len(pins), len(moving), ', '.join(self.pin(pins[i].pin) for i in moving) or 'none'), 5)
        if unclear:
            ui.say('Left alone, because the reads do not tell their state: %s.' % ', '.join(self.pin(r) for r in unclear), 5)
        khz = dev.crystal_khz(self.h.clock)
        ui.say("The crystal of the board: %.3f MHz (the learner's clock against this computer's)." % (khz / 1000), 5)
        roles, panel = self.search(pins)
        self.busy = True
        dev.setup(L.panel_data(L.panel_values(panel['edid'], link), link, chip, self.root))
        ui.say('5/6  Now your eyes. Look at the screen and at the board.')
        roles, lamps, left = self.look_at(roles)
        self.see_colours(roles)
        self.quiet()
        ui.say('6/6  The buttons, and two names.')
        keyset, buttons = self.press(L.key_lines(pics[0], chip))
        self.write_files({'chip': chip, 'names': names, 'jobs': F.pin_jobs(self.root, chip), 'ddc_channel': dev.ddc_channel(), 'pins': pins, 'picture': pics[0], 'roles': roles, 'lamps': lamps, 'left': left,
                          'write_protect': int(facts['write_protect'], 16) if facts['write_protect'] else None, 'link': link,
                          'receiver': D.receiver(plan, pictures[0]), 'buttons': buttons, 'keyset': keyset,
                          'flash': (facts['flash'][0], bytes.fromhex(facts['flash'][1])), 'crystal_khz': khz,
                          'efuse': tuple(dev.block()[L.P['LB_EFUSE']:L.P['LB_EFUSE'] + 2]), 'caps': panel['caps'], 'edid': panel['edid'],
                          'supply_answers': self.supply_answers, 'day': self.day, 'keys': facts.get('keys')})

    def pin(self, reg):
        return self.names.get(reg, 'the pin of register %04X' % reg)

    def search(self, pins):
        ui, dev = self.ui, self.dev
        can_tell = self.h.monitor() is not None
        ui.say('Letting the device tell what it can. This takes up to a minute, and there is nothing to see yet.', 5)
        leave = self.h.leave if can_tell else [p.pin for p in pins]
        roles, panel = L.search(dev, self.h.monitor if can_tell else lambda: True, leave=leave)
        if panel is None:
            raise Stop("the panel does not answer the learner, although every pin was put to where the firmware had it with a picture.")
        if L.edid_timing(panel['edid']) is None:
            raise Stop('the panel answers, but it does not tell its own timing. Its file has to be written by hand.')
        hot = roles['hdmi hot plug']
        ui.say('The line that tells a computer a monitor is there: %s.' % (
            self.pin(hot) if hot else 'not found' + ('' if can_tell else ', this computer cannot tell') + '. It stays as the firmware held it'), 5)
        self.supply_answers = bool(roles[L.SUPPLY])
        ui.say('The panel answers%s: "%s".' % (' only with ' + self.pin(roles[L.SUPPLY]) if roles[L.SUPPLY] else '',
                                               F.panel_name(panel['edid'])), 5)
        return roles, panel

    # ---- 5
    def place(self, reg):
        return None if reg is None else [p.pin for p in self.dev.pins].index(reg)

    def alive(self):
        self.dev.ask('LO_ALIVE')

    def white(self, supply):
        """the link with this pin, and a white picture -> False when the link does not train"""
        try:
            self.dev.link(self.place(supply))
        except L.Refused as e:
            self.log('no link: %s' % e)
            return False
        self.dev.colour(L.COLOURS['white'])
        return True

    def look(self, what):
        """asks what one pin did, for learner.by_eye()"""
        def ask(show):
            shown = 0
            while True:
                if shown < SHOWS:
                    self.ui.line('   Press Enter and watch the screen and the board for a second: ', self.alive)
                    show()
                    shown += 1
                a = self.ui.choose('For one second %s. What changed?' % what, (
                    'the screen got light', 'a small lamp on the board went on', 'a small lamp on the board went off',
                    'a small lamp changed its colour', 'nothing that I can see', 'show it again'), self.alive)
                if a == 5:
                    if shown >= SHOWS:
                        self.ui.say('It was shown %d times. Take "nothing" when you are not sure.' % shown, 3)
                    continue
                if a == 0:
                    return 'screen'
                if a == 4:
                    return None
                c = self.ui.choose('Which colour did it %s?' % ('have before' if a == 2 else 'get' if a == 3 else 'have'), LAMPS, self.alive)
                return LAMPS[c], a != 2
        return ask

    def look_at(self, roles):
        """light, lamps and supply -> (roles, lamps, left). The panel has a white picture all the time, so a light shows it"""
        ui, dev = self.ui, self.dev
        if not self.white(roles[L.SUPPLY]):
            if roles[L.SUPPLY]:
                raise Stop('the link to the panel does not train with the settings of its own firmware.')
            ui.say('The panel answers but takes no picture yet; first the pins alone.', 5)
        lit = ui.choose('The panel has a white picture now, and no light was switched on. Is the screen lit?',
                        ('no, it is dark', 'yes, it is lit'), self.alive) == 1
        roles, lamps, left = L.by_eye(dev, roles, self.look('one pin was as with a picture'), SHOWS, lit)
        if not lit and not roles.get(L.LIGHT) and not roles[L.SUPPLY]:
            # the panel answers with any pin, so any of the left ones may be the supply without which nothing is seen
            for a, b in [(a, b) for a in left for b in left if a != b]:
                dev.dark()
                if not self.white(a):
                    continue

                def show(i=self.place(b)):
                    dev.show(i, 1000)
                if self.look('two pins were as with a picture')(show) == 'screen':
                    roles.update({L.SUPPLY: a, L.LIGHT: b})
                    left = [r for r in left if r not in (a, b)]
                    break
        if not lit and not roles.get(L.LIGHT):
            raise Stop('no pin made the screen light. A board file is written only when the light was seen to come on.')
        for role in (L.LIGHT, L.SUPPLY):
            if roles.get(role):
                ui.say('%s: %s.' % ('The light of the screen' if role == L.LIGHT else 'The supply of the panel', self.pin(roles[role])), 5)
        return roles, lamps, left

    def see_colours(self, roles):
        ui, dev = self.ui, self.dev
        dev.dark()
        if not self.white(roles[L.SUPPLY]):
            raise Stop('the link to the panel does not train with %s as its supply.' % self.pin(roles[L.SUPPLY]))
        bad = L.colour_faults(L.colours(dev))
        if bad:
            self.log('faults: %s' % '; '.join(bad))
            raise Stop('the panel or the chip counts errors on the link (%s).' % bad[0])
        if roles.get(L.LIGHT):
            dev.on(self.place(roles[L.LIGHT]))
        cycle = ('red', 'green', 'blue', 'white')
        at = [0]

        def step():
            dev.colour(L.COLOURS[cycle[at[0] % 4]])
            at[0] += 1
        step()
        a = ui.choose('The screen shows four plain pictures, one after the other, again and again. What do you see?', (
            'red, green, blue and white, in this order', 'four pictures, but other colours or another order',
            'pictures that flicker, tear or have stripes', 'a light screen without a picture', 'a dark screen'), step)
        if a:
            raise Stop('the picture is not right: %s. The link settings read from the firmware do not do for the learner.' % (
                'the colours are others', 'it is not steady', 'there is none', 'the screen is dark')[a - 1])

    # ---- 6
    def press(self, lines):
        """-> (name of the key set or None, learner.buttons())"""
        ui, sets = self.ui, key_sets(self.root)
        if not lines:
            ui.say('The firmware had no pin on the button input: no buttons.', 5)
            return None, {}
        names = list(sets)
        a = ui.choose('What buttons does the board have?', [sets[n][1] for n in names] + list(BUTTONS))
        if a >= len(names):
            if a > len(names):
                ui.say('Silma has no menu for other sets yet. The buttons stay off.', 5)
            return None, {}
        while True:
            try:
                return names[a], L.buttons(self.dev, lines, sets[names[a]][0], lambda n: ui.say(
                    'Press  %s  now, hold it for a second and let it go.' % KEY_TEXT.get(n, n.upper()), 5))
            except L.Refused as e:
                if ui.choose('That did not work: %s.' % e, ('start again with the first button', 'leave the buttons out')):
                    return None, {}

    def write_files(self, f):
        ui = self.ui
        printed = ui.line('   The text printed on the circuit board (white letters, not on a chip; Enter = none): ')
        label = ui.line('   The model on the sticker on the back of the panel (Enter = you cannot see it): ')
        name = printed or 'board of %s' % F.panel_name(f['edid'])
        f.update(name=name, printed=printed, panel_label=label or None, panel_name=label or None)
        (board, nameless), panel = F.board_text(f), F.panel_text(f)
        paths = []
        for kind, text, title in (('boards', board, name), ('panels', panel, label or F.panel_name(f['edid']))):
            path = new_path(os.path.join(self.folder, kind), file_name(title) or kind[:-1])
            with open(path, 'x', encoding='utf-8') as fh:
                fh.write(text)
            paths.append(path)
        self.files = tuple(paths)
        ui.say('\nWritten:\n  %s\n  %s\n' % tuple(paths))
        if nameless:
            ui.say('Held by the firmware, but with no pin of their own that Silma knows: registers %s.' % ' '.join('%04X' % r for r in nameless))
        ui.say('Not learnt, so it stays off: sound, copy-protected video, every input but HDMI.')
        self.left_in_device()


class Ready(Hands):
    """a device that has the learner, on an I2C bus of this computer"""

    def __init__(self, bus, monitor=None):
        import silma_update
        self.t, self.file = silma_update.I2cDev(bus, addr=0x35), monitor

    def read(self):
        raise Stop('this command goes on with a learner that is in the device; the folder needs its reads and %s.' % FACTS)

    def monitor(self):
        if not self.file:
            return None
        with open(self.file, encoding='utf-8') as fh:
            return fh.read().strip() == 'connected'

    def send(self, data):
        self.t.write(data)

    def recv(self, n):
        return self.t.read(n)


def main():
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('folder')
    p.add_argument('--bus', type=int, required=True, help='number of the I2C bus of the cable')
    p.add_argument('--monitor', help='/sys/class/drm/<port>/status: does the computer see a monitor')
    p.add_argument('--leave', default='', help='function registers that are never let go, 0x100F,...')
    a = p.parse_args()
    hands = Ready(a.bus, a.monitor)
    hands.leave = [int(x, 16) for x in a.leave.split(',') if x]
    return Walk(hands, Terminal(), a.folder).run()


if __name__ == '__main__':
    sys.exit(main())
