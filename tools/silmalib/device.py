# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""The commands of ./silma that talk to a device on the display cable of this computer (front.py has their options):

  detect()                  what is it? The screen goes dark for a second, nothing is written
  status([panel, id])       how is the Silma in it doing? With the panel's file and the accepted id of silma.conf it says more about another panel
  backup()                  a copy of the whole flash into a file
  install(folder)           the image of FOLDER (build/<board>/out) into the device; a copy of its flash is saved first
  restore([file])           a copy back into the device; without FILE: which copies are there
  update(package)           a newer image through the running Silma; the old one stays as a spare
  learn(folder, learner)    a board nobody has a file for: what it tells goes into FOLDER; learner(chip) makes the learner for a chip

    run(Commands(Cable(), W.Terminal(), copies), 'detect') -> exit status

No command writes before the person has typed the word "write". What protects the device: spec/flash/README.md "The flash tool
of a computer". The commands take everything from the computer through CABLE and the person through UI, so that a test can be both."""
import errno
import glob
import json
import os
import re
import sys
import time

sys.path[:0] = [os.path.dirname(os.path.dirname(os.path.abspath(__file__)))]
import board_spec  # noqa: E402
import device_read as D  # noqa: E402
import learner as L  # noqa: E402
import learn_files as LF  # noqa: E402
import learn_walk as W  # noqa: E402
import target  # noqa: E402
from silmalib import conf as C  # noqa: E402
from silmalib import copies as K  # noqa: E402
from silmalib import flash as F  # noqa: E402
from silmalib import values as V  # noqa: E402

ROOT = target.ROOT
CHIP = {'rl6492': 'RTD2556VD', 'rl6432': 'RTD2556T'}
DEBUG_SLAVE = 0x35
HEADER_AT, HEADER_MAGIC = 0x17000, b'SLMI'
STATUS_AT, PANEL_AT = 0xD800, 0xD840                # spec/debug_slave.md "Status block v1", spec/edp/debug_panel.md
PANEL_ID_AT, OTHER_PANEL, NOT_READ = 0xD8D0, 2, 3    # the panel id record and its results: spec/edp/panel_id.md
MODES = ('starting', 'running', 'safe mode', 'waiting before it starts again', 'held')
LIT, FAULT, ASLEEP = 7, 10, (0, 1, 11)              # panel states of lib/records.h: PS_LIT, PS_FAULT, PS_OFF / PS_GA_DOWN / PS_HELD_OFF
NOTES = (0x03, 0x04, 0x0D)                          # panel codes that only inform: E_CMU, E_HPD, E_EFUSE (debug_panel.md)
KNOCK_S, KNOCK_STEP_S = 1.0, 0.003
START_S, START_TRIES = 1.0, 12
STARTING_S = 10                                     # a firmware shows its picture by then
KEEP = ('Keep the two files together. Do not give the copy to anyone: it holds keys that belong to your board alone. The small text '
        'file says what the copy holds.')
NOTHING = 'Nothing was written.'


class Absent(Exception):
    """nothing answers at the debug slave"""


class Stop(Exception):
    """the command ends here; the text is for the person"""


# ---------------------------------------------------------------- this computer
def outputs(drm='/sys/class/drm'):
    """[(name, connected, I2C bus)] of the display outputs that have a bus, connected ones first"""
    out = []
    for path in sorted(glob.glob(os.path.join(drm, 'card*-*'))):
        found = glob.glob(os.path.join(path, 'ddc', 'i2c-dev', 'i2c-*')) + glob.glob(os.path.join(path, 'i2c-*'))
        bus = [int(m.group(1)) for m in (re.search(r'i2c-(\d+)$', p) for p in found) if m]
        if os.path.exists(os.path.join(path, 'status')) and bus:
            with open(os.path.join(path, 'status'), encoding='utf-8') as fh:
                out.append((path, fh.read().strip() == 'connected', bus[0]))
    return sorted(out, key=lambda x: not x[1])


class Cable:
    """the display cable of this computer to one device"""

    def __init__(self, bus=None, drm='/sys/class/drm'):
        self.status_file = None
        outs = outputs(drm)
        if bus is None:
            hits = [(path, n) for path, _, n in outs if self._answers(n)]
            if len(hits) > 1:
                raise Stop('More than one display output has a device: %s. Say which one: --bus N' % ', '.join(
                    '%s = bus %d' % (os.path.basename(p), n) for p, n in hits))
            if not hits:
                raise Stop('No device answers. Is it switched on? Is the display cable plugged in at both ends? Does this computer give '
                           'access to its I2C buses (sudo modprobe i2c-dev, and run this command with sudo)? Another bus: --bus N')
            bus = hits[0][1]
        for path, _, n in outs:
            if n == bus:
                self.status_file = os.path.join(path, 'status')
        self.sleep, self.clock = time.sleep, time.monotonic
        try:
            self.bus = F.LinuxBus(bus)
        except OSError as e:
            raise Stop('The I2C bus %d cannot be used (%s). Try: sudo modprobe i2c-dev, and run this command with sudo.' % (bus, e)) from e

    @staticmethod
    def _answers(n):
        try:
            F.LinuxBus(n).xfer(F.SLAVE, [F.R_MODE], 1)
            return True
        except OSError:
            return False

    def xfer(self, addr, data, n=0):
        return self.bus.xfer(addr, data, n)

    def monitor(self):
        """does this computer see a monitor there? None = it cannot tell"""
        if not self.status_file:
            return None
        with open(self.status_file, encoding='utf-8') as fh:
            return fh.read().strip() == 'connected'


# ---------------------------------------------------------------- the facts of the tree
def panel_id(record):
    """('APP C116', (2048, 1536)) of the panel id record (spec/edp/panel_id.md): its own id, and the size of its usual timing or None"""
    raw = record[3:]
    word = raw[0] << 8 | raw[1]
    name = ''.join(chr(ord('A') - 1 + (word >> k & 0x1F)) for k in (10, 5, 0))
    size = (raw[6] | raw[8] >> 4 << 8, raw[9] | raw[11] >> 4 << 8) if raw[4] or raw[5] else None
    return '%s %02X%02X' % (name, raw[3], raw[2]), size


def hw_line(root, kind, name, key):
    """a line of the board's or panel's file in hw/, None when there is no such file or nobody knows the value"""
    path = os.path.join(root, 'hw', kind, name + '.conf')
    if not os.path.exists(path):
        return None
    with open(path, encoding='utf-8') as fh:
        for line in fh:
            k, eq, v = line.split('#')[0].partition('=')
            if eq and k.strip() == key:
                return None if v.strip().startswith('not ') else v.strip()
    return None


def board_name(root, board):
    return hw_line(root, 'boards', board, 'name') or board.upper()


def part_of(root, jedec):
    """what the writer has to know of the flash part (spec/flash/parts.tsv)"""
    rows, head = [], None
    with open(os.path.join(root, 'spec', 'flash', 'parts.tsv'), encoding='utf-8') as fh:
        for line in fh:
            cells = line.rstrip('\n').split('\t')
            if line[0] == '#':
                continue
            if head is None:
                head = cells
            elif len(cells) == len(head):
                rows.append(dict(zip(head, cells)))
    fit = [r for r in rows if r['id_op'] == '9F' and r['id'] == jedec]
    good = [r for r in fit if '20:4K' in r['erase'].split() and r['page'] == '256' and '01x2' in r['sr_write'].split() and
            'SR_VOLATILE_50' in r['features'].split() and r['size_kb'].isdigit()]
    if not good or len({r['size_kb'] for r in good}) != 1:
        raise Stop('The flash chip in the device (id %s) is %s. %s' % (
            jedec, 'one Silma cannot write safely yet' if fit else 'not known to Silma', NOTHING))
    clear = [0, 0]
    for field in good[0]['sr_bits'].split():
        name, _, bits = field.partition('=')
        for reg, _, bit in (b.partition('.') for b in bits.split(',')):
            if name in ('bp', 'tb', 'sec', 'srp', 'srl', 'cmp') and reg in '12' and bit.isdigit():
                clear[int(reg) - 1] |= 1 << int(bit)
    lock = {r['sr1_lock'] for r in good if re.fullmatch('[0-9A-F]{2}', r['sr1_lock'])}
    return int(good[0]['size_kb']) * 1024, F.Part(tuple(clear), int(lock.pop(), 16) if len(lock) == 1 else None)


def protect_pin(plans, chip):
    """the chip's own pin for the write protect of its flash, from the boards that have the chip"""
    rows = {(int(r['fn_reg'], 16), int(r['fn'], 16), int(r['active'], 0) ^ 1) for b in plans['boards'].values() if b['chip'] == chip
            for r in b['pins'] if r['role'] == 'flash_protect'}
    if len(rows) != 1:
        raise Stop('Nobody has written the flash of a device with this chip yet. %s' % NOTHING)
    reg, fn, writable = rows.pop()              # writable = the level that does not protect
    for part, _, first, last, level in plans['chips'][chip]['rows']:
        if part == 'pins' and first <= reg <= last and '.' not in level:
            return F.Pin(reg, fn, int(level, 16) + reg - first, writable)
    raise Stop('The level of the write protect pin is not on record for this chip. %s' % NOTHING)


class Image:
    """a built image: only the sectors its list names, each one with the check sum of the list"""

    def __init__(self, folder):
        self.folder = folder
        path = os.path.join(folder, 'manifest.json')
        if not os.path.exists(path):
            raise Stop('There is no image in %s (it has no manifest.json).' % folder)
        with open(path, encoding='utf-8') as fh:
            m = json.load(fh)
        self.build_id, self.layout, self.learner = int(m['build_id'], 0), m.get('layout', 'l0'), bool(m.get('learn'))
        self.chip = m['chip'] if self.learner else (m.get('target') or {}).get('chip')
        self.board = m['board'] if self.learner else (m.get('flash') or {}).get('board')
        self.panel = m.get('panel')                 # an image from before the pairs has the board's own one
        self.jedec = (m.get('flash') or {}).get('jedec')
        if not self.chip or not self.board:
            raise Stop('The image in %s does not say what it is for: it is too old. Build it again.' % folder)
        self.never = [(int(p['start'], 0), int(p['size'], 0), {'hdcp_key': 'the keys of the board'}.get(p['reason'], 'the settings of the device'))
                      for p in (m.get('flash') or {}).get('protect', ())]
        self.sectors = self._sectors(m)

    def _sectors(self, m):
        banks = {n: self._file(m['bank%d' % n]) for n in range(16) if m.get('bank%d' % n)}
        out = {}
        for line in self._file(m['sectors'], check=False).decode().splitlines():
            if line and line[0] != '#':
                addr, size, sha = line.split('\t')
                addr = int(addr, 0)
                bank, off = divmod(addr, 0x10000)
                data = banks.get(bank, b'')[off:off + F.SECTOR]
                if int(size, 0) != F.SECTOR or addr % F.SECTOR or K.hashlib.sha256(data).hexdigest() != sha:
                    raise Stop('The image in %s is damaged: the piece at %05X is not what its list says. Build it again.' % (self.folder, addr))
                out[addr] = data
        if len(out) != m['sectors']['count'] or not out:
            raise Stop('The image in %s is not whole. Build it again.' % self.folder)
        return out

    def _file(self, entry, check=True):
        path = os.path.join(self.folder, entry['file'])
        try:
            with open(path, 'rb') as fh:
                data = fh.read()
        except OSError as e:
            raise Stop('The image in %s is not whole (%s).' % (self.folder, e)) from e
        if check and K.hashlib.sha256(data).hexdigest() != entry['sha256']:
            raise Stop('The image in %s is damaged: %s. Build it again.' % (self.folder, entry['file']))
        return data

    def over(self, now):
        """the whole flash with this image in it"""
        new = bytearray(now)
        for addr, data in self.sectors.items():
            new[addr:addr + F.SECTOR] = data
        return bytes(new)


# ---------------------------------------------------------------- the device
class Found:
    """what a look at the device told. holds: 'silma', 'l1b' (Silma with its updater), 'cut' (nothing that starts), 'other', None = a chip
    whose start is not known; board: name of the one board whose file fits its pins; size: the picture on its panel, or None"""

    def __init__(self, root, plans, read, jedec, gate, header, marker):
        self.root, self.read, self.chip, self.jedec = root, read, read['chip'], jedec
        self.board = self.near = self.size = None
        self.holds, self.pins_say = None, False
        if marker:
            at, mark = marker
            rest = gate[:at % F.SECTOR] + gate[at % F.SECTOR + len(mark):]
            there = gate[at % F.SECTOR:at % F.SECTOR + len(mark)] == mark
            self.holds = 'cut' if not there else 'other' if rest.strip(b'\xff') else 'l1b' if header == HEADER_MAGIC else 'silma'
        if self.chip and self.holds != 'cut':
            plan = plans['chips'][self.chip]
            pins, shown = D.pins(plan, read), read['link'] == 'read'
            link = D.link(plan, read)
            self.size = (link['h active'], link['v active']) if link else None
            fit = D.boards(plans, self.chip, pins if shown else None, None if shown else pins)
            hits = [name for name, bad in fit if not bad]
            self.board = hits[0] if len(hits) == 1 else None
            self.near = fit[0] if fit and not hits else None
            self.pins_say = any(p.fn in (D.PUSH_PULL, D.OPEN_DRAIN) for p in pins.values())

    def firmware(self):
        name = board_name(self.root, self.board) if self.board else None
        if self.holds is None:
            return 'a firmware for %s; on this chip Silma cannot tell its own yet' % name if name else 'a firmware Silma does not know'
        return {'silma': 'Silma', 'l1b': 'Silma with its updater', 'cut': 'nothing that starts: a write was cut'}.get(
            self.holds, 'the firmware of %s that is not Silma' % name if name else 'a firmware Silma does not know')


def size_text(size):
    return '%d x %d' % size


class Commands:
    def __init__(self, cable, ui, copies='.', root=ROOT):
        self.cable, self.ui, self.copies, self.root = cable, ui, copies, root
        self.plans = D.plans(root)
        self.f = F.Flash(cable, cable.sleep, cable.clock, self.log) if cable else None      # the list of the copies needs no device
        self.learnt = ()                            # paths of the board file and the panel file
        self.said, self.lines, self.holding, self.wrote = 0, [], None, False

    def log(self, text):
        self.lines.append('%s %s' % (time.strftime('%F %T'), text))

    def save_log(self):
        """beside the copies; it names places and never what is stored there"""
        if self.lines:
            os.makedirs(self.copies, exist_ok=True)
            with open(os.path.join(self.copies, 'silma-device.log'), 'a', encoding='utf-8') as fh:
                fh.write('\n'.join(self.lines) + '\n')
            self.lines = []

    def progress(self, what):
        """a line at every quarter: the text stays readable in a file too"""
        self.said = 0

        def step(done, of):
            quarter = 4 * done // of
            if quarter > self.said:
                self.said = quarter
                try:
                    self.ui.say('%s: %d %%' % (what, 25 * quarter), 5)
                except OSError:                     # the terminal went away; the write goes on
                    self.log('%s: %d %%' % (what, 25 * quarter))
        return step

    # ---- looking
    def marker(self, chip):
        b = board_spec.boot(self.root, chip) if chip else None
        return (b['marker_addr'], b['marker_bytes']) if b and b['marker_addr'] is not None else None

    def look(self):
        """what the device is. Every look starts its firmware again, and one that has just started has not set its pins yet: a board
        nobody knows is looked at a second time, later"""
        x = self._look()
        if x.chip and x.holds != 'cut' and not x.board:
            self.cable.sleep(STARTING_S)
            x = self._look()
        return x

    def _look(self):
        """halts the device for a moment, reads, and lets it go on"""
        for _ in range(5):
            self.f.halt()
            try:
                read = D.Reader(self.f.rd, self.f.wr).device(self.plans)
                jedec, marker = self.f.jedec(), self.marker(read['chip'])
                gate = self.f.read(marker[0] - marker[0] % F.SECTOR, F.SECTOR) if marker else None
                header = self.f.read(HEADER_AT, len(HEADER_MAGIC))
                return Found(self.root, self.plans, read, jedec, gate, header, marker)
            except D.Busy:
                pass
            finally:
                if self.f.halted:
                    self.f.go_on()
            self.cable.sleep(0.5)
        raise Stop('The device is busy all the time and could not be read. Try again.')

    def ask_silma(self):
        """(status block, panel block, panel id record) of a running Silma, or None. The slave belongs to the monitor's own controls until a host knocks:
        tries without a pause, for longer than a turn (spec/ddcci/README.md "No 0x35 host")"""
        def knock(data):
            end = self.cable.clock() + KNOCK_S
            while True:
                try:
                    return self.cable.xfer(DEBUG_SLAVE, data)
                except OSError as e:
                    if e.errno == errno.ETIMEDOUT or self.cable.clock() > end:
                        raise Absent() from e
                    self.cable.sleep(KNOCK_STEP_S)
        ask = L.Learner(knock, lambda n: self.cable.xfer(DEBUG_SLAVE, [], n), self.cable.sleep)
        for _ in range(5):
            try:
                st, pl = ask.peek(STATUS_AT, 0x40), ask.peek(PANEL_AT, 0x30)
                return (st, pl, ask.peek(PANEL_ID_AT, 15)) if st[:3] == b'ST\x01' and pl[:2] == b'PL' else None
            except Absent:
                return None
            except (L.Silent, OSError):                 # the turn of the slave ended between the question and the answer
                self.cable.sleep(KNOCK_STEP_S)
        return None

    def silma_id(self):
        got = self.ask_silma()
        return int.from_bytes(got[0][0x0C:0x10], 'big') if got else None

    def held(self, found):
        n = self.wait_for(tries=4) if found.holds in ('silma', 'l1b') else None        # the look started it again
        return found.firmware() + (' %08X' % n if n is not None else '')

    # ---- detect, status
    def detect(self):
        ui = self.ui
        ui.say('Asking the device on the cable. Its screen goes dark for a moment ...')
        x = self.look()
        ui.say('chip      %s' % (CHIP.get(x.chip, x.chip) if x.chip else 'not one Silma knows'), 2)
        ui.say('flash     id %s' % (x.jedec or 'none: it does not answer'), 2)
        ui.say('firmware  %s' % self.held(x), 2)
        ui.say('picture   %s\n' % ('%s on its panel' % size_text(x.size) if x.size else 'none now'), 2)
        if not x.chip:
            ui.say('Silma does not run on this chip.')
            return 1
        if x.board:
            ui.say('This is the board "%s": the firmware holds its pins as the file of this board says.' % board_name(self.root, x.board))
            return 0
        if x.holds == 'cut':
            ui.say('The device cannot say which board it is until its flash is whole again: run the command that was cut once more.')
        elif x.size:
            ui.say('No board Silma knows holds its pins this way. The device shows a picture, so Silma can learn it: ./silma learn')
        else:
            ui.say('No board Silma knows holds its pins this way. Make this computer show a picture on it and ask again.')
        if x.near:
            self.log('nearest %s: %s' % (x.near[0], '; '.join('%s pin %s %s' % b for b in x.near[1])))
        return 1

    def status(self, panel=None, extra=''):
        ui, got = self.ui, self.ask_silma()
        if not got:
            ui.say('No Silma answers on the cable. What is in the device: ./silma detect')
            return 1
        st, pl, said = got
        asked = said[2] if said[:2] == b'ID' else 0         # an older image has no record
        own, size = panel_id(said) if asked not in (0, NOT_READ) else (None, None)
        name = '"%s"' % own + (', %d x %d pixels' % size if size else '') if own else None
        state, caps, age = pl[3], pl[0x10:0x20], int.from_bytes(st[4:8], 'big') // 1000
        ui.say('firmware           Silma %08X%s' % (int.from_bytes(st[0x0C:0x10], 'big'), ', a debug image' if st[0x10] & 1 else ''), 2)
        ui.say('it is              %s, %d s since its start' % (MODES[st[3]] if st[3] < len(MODES) else 'in mode %d' % st[3],
                                                                age), 2)
        ui.say('panel answered     %s' % ('yes, %d lanes' % (caps[2] & 0x1F) if any(caps) else 'not since the start'), 2)
        if asked:
            ui.say('panel says it is   %s' % (name or 'nothing that could be read'), 2)
        ui.say('picture            %s' % ('shown' if state == LIT else 'none now' if state in ASLEEP else 'not yet'), 2)
        trouble = 0 if pl[4] in NOTES else pl[4]
        if trouble or st[0x30]:
            ui.say('last trouble       panel %02X, input %02X (lib/records.h names the numbers)' % (trouble, st[0x30]), 2)
        ui.say('')
        if st[3] == 2:
            ui.say('Silma started again too often and does only the least now. Take the power away and give it back.')
        elif state == LIT:
            ui.say('All is well: a picture is shown.')
            return 0
        elif state == FAULT and asked == OTHER_PANEL:
            ui.say('ANOTHER PANEL. The panel says it is %s. The Silma in this device was made for another one, so it keeps the light and '
                   'the supply of this panel off. Nothing is broken.' % name)
            self.other_panel(own, size, panel, extra)
        elif state == FAULT and not any(caps):
            ui.say('The panel does not answer, so Silma keeps its light off. With the power off, press the panel cable in at both ends.')
        elif state == FAULT:
            ui.say('The panel does not take a picture. With the power off, press the panel cable in at both ends.')
        elif state in ASLEEP and age >= STARTING_S:
            ui.say('No picture comes in, so the screen is dark to save power. Start the computer or player on the cable, or choose this '
                   'screen in its display settings.')
            return 0
        else:
            ui.say('It is starting the picture. Ask again in ten seconds.')
        return 1

    def other_panel(self, own, size, panel, extra):
        """what to do when the panel says it is `own`: `panel` is the file of the chosen one, `extra` the id silma.conf accepts"""
        ui, want = self.ui, C.pair(panel.get('panel', 'resolution')) if panel else None
        same = not want or not size or tuple(want) == size
        if panel and same and (own == extra or V.accept(panel, own) in ('known', 'no ids')):
            ui.say('Do: ./silma build and ./silma install. Your files name this panel already; the image in the device does not know it yet.')
            return
        ui.say('Do: read the sticker on the back of the panel.')
        ui.say('It names another panel than the one you chose: ./silma setup and choose that panel (one that is in no list: '
               './silma learn), then ./silma build and ./silma install. All of them work without a picture.', 4)
        if same:
            ui.say('It names the panel you chose%s: then this is a version of it Silma has not met. Add the line "accept panel id = %s" to '
                   'silma.conf, then ./silma build and ./silma install.' % ('' if want and size else ', and that one has as many pixels', own), 4)
        else:
            ui.say('It names the panel you chose, %s: the file of that one says %d x %d pixels, so an image made from it does not fit this '
                   'panel.' % ((panel.get('panel', 'name'),) + tuple(want)), 4)

    # ---- copies
    def copy_now(self, x, size, typed=None):
        """the MCU stands: the whole flash read twice and saved -> (flash, path)"""
        board = x.board or typed
        now = self.f.copy(size, self.progress('Copying the flash'))
        path = K.save(self.copies, now, {
            'board': board, 'chip': x.chip, 'flash': x.jedec, 'firmware': self.holding, 'silma': {'other': 'no', None: None}.get(x.holds, 'yes')})
        self.log('copy saved: %s' % path)
        self.ui.say('Read twice, both reads equal. Saved: %s and its .txt' % path, 5)
        self.ui.say(KEEP, 5)
        return now, path

    def known_part(self, x):
        if not x.chip:
            raise Stop('This is no chip Silma knows. %s' % NOTHING)
        if not x.jedec:
            raise Stop('The flash of the device does not answer. %s' % NOTHING)
        return part_of(self.root, x.jedec)

    def backup(self):
        self.ui.say('Asking the device on the cable ...')
        x = self.look()
        size, _ = self.known_part(x)
        self.holding = self.held(x)
        self.ui.say('It holds %s. Copying its flash takes about 5 minutes; the screen is dark until then.' % self.holding)
        self.f.halt()
        try:
            self.copy_now(x, size)
        finally:
            self.f.go_on()
        if x.holds not in ('other', None):
            self.ui.say('This is not the way back to the firmware the device came with: that is the copy made before Silma was installed.')
        return 0

    # ---- writing
    def write_plan(self, x, part, now, new, never):
        return F.Plan(now, new, self.marker(x.chip), never, protect_pin(self.plans, x.chip), part)

    def confirm(self, question):
        if self.ui.line('%s\nType  write  to go on (anything else stops here): ' % question).lower() != 'write':
            raise Stop(NOTHING)

    def typed_board(self, board, what):
        """the device cannot say which board it is: the person reads it from the hardware"""
        want = hw_line(self.root, 'boards', board, 'printed') or board
        got = self.ui.line('  ?     board   The device cannot say which board it is. Which text is printed on the circuit board? ')
        if re.sub('[^a-z0-9]', '', got.lower()) != re.sub('[^a-z0-9]', '', want.lower()):
            raise Stop('That is not the text of %s ("%s"), which the %s is for. %s' % (board_name(self.root, board), want, what, NOTHING))

    def compare(self, x, chip, jedec, board, what):
        """chip, flash and board of the device against those of an image or a copy"""
        ui, name = self.ui, CHIP.get
        if x.chip != chip:
            raise Stop('The chip of the device is %s. The %s is for %s. %s' % (name(x.chip, 'unknown'), what, name(chip, chip), NOTHING))
        ui.say('ok    chip    %s' % name(chip, chip), 2)
        if x.jedec != jedec:
            raise Stop('The flash of the device answers %s. The %s is for one that answers %s. %s' % (x.jedec, what, jedec, NOTHING))
        ui.say('ok    flash   id %s' % jedec, 2)
        if self.marker(chip) is None:
            raise Stop('./silma cannot write a device with this chip yet. %s' % NOTHING)
        if not board:
            if x.board and x.holds == 'other':
                raise Stop('The device is the board "%s", and the %s was made from a board Silma does not know. %s' % (
                    board_name(self.root, x.board), what, NOTHING))
            ui.say('note  board   neither the device nor the copy can say which board this is. A copy from another board would be wrong '
                   'here, even with the same chip and flash: take the one that was made from this device', 2)
            return
        if x.board and x.board != board:
            raise Stop('The device is the board "%s". The %s is for "%s". %s' % (
                board_name(self.root, x.board), what, board_name(self.root, board), NOTHING))
        if not x.board and x.holds == 'other' and x.pins_say:
            raise Stop('The firmware in the device does not hold the pins as the file of %s says%s. So it is another board, or another version '
                       'of it, and the %s could drive its pins wrong. %s' % (board_name(self.root, board), ': %s, pin %s, %s' % x.near[1][0]
                                                                            if x.near else '', what, NOTHING))
        if not x.board:
            self.typed_board(board, what)
        ui.say('ok    board   %s' % board_name(self.root, board), 2)

    def write(self, x, part, now, new, never, again):
        """the MCU stands. A failure says what is in the device now and what to do"""
        self.wrote = True
        self.ui.say('Writing. Do not switch anything off. If the power fails all the same, run the same command again.')
        try:
            n = self.f.write(self.write_plan(x, part, now, new, never), self.progress('Writing'))
        except F.FlashError as e:
            if not e.started:
                self.wrote = False
                raise Stop('%s. %s' % (e, NOTHING)) from e
            raise Stop('%s.\nThe device does not start now, and it still answers on the cable. Nothing is lost. Do: %s' % (e, again)) from e
        self.ui.say('%d pieces written, each one read back and equal. Only after that the device was allowed to start again.' % n, 5)

    def install(self, folder, again=None):
        """AGAIN: the command that does the same once more"""
        ui, image = self.ui, Image(folder)
        if image.learner:
            raise Stop('%s holds the learner. It goes into a device with: ./silma learn' % folder)
        ui.say('Image    %08X for %s, from %s' % (image.build_id, board_name(self.root, image.board), folder))
        ui.say('Asking the device on the cable ...')
        x = self.look()
        self.compare(x, image.chip, image.jedec, image.board, 'image')
        if image.layout != 'l0' or x.holds == 'l1b':
            raise Stop('An image with the updater keeps the keys of the board in another place, and ./silma cannot move them yet. %s' % NOTHING)
        panel = image.panel or target.own_panel(self.root, image.board)
        want = hw_line(self.root, 'panels', panel, 'resolution')
        if x.size and want and size_text(x.size) != want:
            raise Stop('The device shows a picture of %s on its panel. The image is for a panel of %s. %s' % (size_text(x.size), want, NOTHING))
        if x.size:
            ui.say('%s panel   it shows a picture of %s now' % ('ok   ' if want else 'note ', size_text(x.size)), 2)
        else:
            ui.say('note  panel   it shows no picture, so its panel was not compared', 2)
        size, part = self.known_part(x)
        self.holding = self.held(x)
        ui.say('\nThe device holds %s. The steps:' % self.holding)
        ui.say('1. Copy its whole flash into a file (about 5 minutes).', 2)
        ui.say('2. Write Silma (about 4 minutes). The keys of the board and the settings are not written.', 2)
        ui.say('3. Start the device again and ask it how it is.', 2)
        ui.say('The screen is dark during 1 and 2.')
        self.confirm('Write to the device now?')
        self.f.halt()
        try:
            now, path = self.copy_now(x, size, image.board)
            self.write(x, part, now, image.over(now), image.never, again or './silma install %s' % folder)
        finally:
            self.leave()
        if self.wait_for(image.build_id) != image.build_id:
            ui.say('Everything is written, and the new Silma does not answer. Take the power of the device away, give it back, and ask: '
                   './silma status')
            return 1
        ui.say('Silma %08X answers.' % image.build_id, 5)
        back = path if x.holds == 'other' else self.first_copy(image.board)
        ui.say('\nDone. The picture comes within 10 seconds. A dark screen: ./silma status tells why.')
        ui.say('Back to the firmware it had%s:\n./silma restore %s' % (' before Silma' if back else '', back or path))
        return 0

    def leave(self):
        """a restart in every case: a flash that is not whole does not start, whatever is done here"""
        if self.f.halted and not self.f.lost:
            try:
                self.f.restart()
            except F.FlashError as e:
                self.log('no restart: %s' % e)
                self.ui.say('The device did not take the restart: take its power away and give it back.')

    def wait_for(self, build_id=None, tries=START_TRIES):
        """the id of the Silma that answers after a start; None = none"""
        n = None
        for _ in range(tries):
            self.cable.sleep(START_S)
            n = self.silma_id()
            if n is not None and build_id in (None, n):
                return n
        return n

    def first_copy(self, board):
        for path, facts in K.listed(self.copies):
            if facts.get('silma') == 'no' and facts.get('board') == board:
                return path
        return None

    def restore(self, path=None):
        ui = self.ui
        if not path:
            found = K.listed(self.copies)
            ui.say('The copies in %s, oldest first:%s' % (self.copies, '' if found else ' none'))
            for p, facts in found:
                ui.say('%s\n  made %s; it holds: %s' % (os.path.basename(p), facts.get('made'), facts.get('firmware')), 2)
            if found:
                ui.say('Put one back: ./silma restore FILE')
            return 0 if found else 1
        if not os.path.exists(path) and os.path.basename(path) == path:         # as the list names it
            path = os.path.join(self.copies, path)
        copy, facts = K.load(path)
        ui.say('Copy     %s\n         made %s from "%s". It holds %s.' % (path, facts['made'], facts['board'], facts['firmware']))
        ui.say('Asking the device on the cable ...')
        x = self.look()
        known = facts['board'] in self.plans['boards']
        self.compare(x, facts['chip'], facts['flash'], facts['board'] if known else None, 'copy')
        size, part = self.known_part(x)
        if len(copy) != size:
            raise Stop('The copy is not as large as the flash of the device. %s' % NOTHING)
        if x.holds == 'l1b':
            raise Stop('The device holds a Silma that keeps the keys of the board in another place, and ./silma cannot move them back yet. %s' % NOTHING)
        keys = [p for p in board_spec.flash_map(self.root, facts['board'])['protect'] if p[2] == 'hdcp_key'] if known else []
        ui.say('\nThe device holds %s now. After the restore it holds %s, with the settings of %s.' % (
            self.held(x), facts['firmware'], facts['made']))
        if keys:
            ui.say('The keys of the board stay as they are in the device: they are not written.')
        ui.say('This takes up to 8 minutes, and the screen is dark until then.')
        self.confirm('Write the copy to the device now?')
        self.f.halt()
        try:
            now = self.f.once(size, self.progress('Comparing'))
            new = bytearray(copy)
            for start, n, _, _ in keys:
                if new[start:start + n] != now[start:start + n]:
                    ui.say('The keys in the copy are others than those in the device; the device keeps its own.', 5)
                new[start:start + n] = now[start:start + n]
            self.write(x, part, now, bytes(new), [(s, n, 'the keys of the board') for s, n, _, _ in keys], './silma restore %s' % path)
        finally:
            self.leave()
        self.cable.sleep(START_S)
        after = self.look()
        ui.say('\nDone. The device started again%s. It holds %s.' % (
            '' if after.holds != 'cut' else ', but this copy holds nothing that starts', facts['firmware']))
        return 0

    # ---- update, learn
    def update(self, path):
        import silma_update as S
        ui = self.ui

        class Ddc:
            def write(_, frame):
                self.cable.xfer(S.P['ci_addr'], list(frame))

            def read(_, n):
                return self.cable.xfer(S.P['ci_addr'], [], n)
        with open(path, 'rb') as fh:
            pkg = fh.read()
        client = S.Client(Ddc(), wait=0.04, sleep=self.cable.sleep, say=self.log)
        try:
            ident, img = client.identity(), client.image()
            info = S.check_package(pkg, ident, img)
        except S.UpdateError as e:
            raise Stop('No update: %s. %s' % (e, NOTHING)) from e
        ui.say('Device   Silma %s\nImage    Silma %s for the same board' % tuple('.'.join(map(str, v)) for v in (
            img['version'], info['image']['version'])))
        if client.ids()[0] == info['image']['id']:
            ui.say('The device runs this very image. There is nothing to do.')
            return 0
        ui.say('The picture stays on while the image is sent (some minutes). Then the screen is dark for up to 50 seconds. The old image stays '
               'in the device as a spare: if the new one does not start, the old one comes back by itself.')
        self.confirm('Update the device now?')
        try:
            S.upload(client, pkg)
        except S.UpdateError as e:
            raise Stop('The update did not end: %s. The device keeps a Silma that works; the same command goes on where this one stopped.' % e) from e
        ui.say('The new Silma answers. The old one stays as the spare.')
        return 0

    def learn(self, folder, learner):
        walk = W.Walk(Hands(self, learner), self.ui, folder, self.root)
        code = walk.run()
        self.learnt = walk.files
        return code


class Hands(W.Hands):
    """the cable for the walk of the learner (tools/learn_walk.py)"""
    leave = ()

    def __init__(self, commands, learner):
        self.c, self.learner, self.image, self.now, self.copy, self.found = commands, learner, None, None, None, None

    def make(self, chip):
        """the learner for the chip, made before the person is asked for the word"""
        if not self.image:
            folder = self.learner(chip)
            try:
                self.image = Image(folder) if folder else None
            except Stop as e:
                raise W.Stop(str(e)) from e
            if not self.image or not self.image.learner or self.image.chip != chip:
                self.image = None
                raise W.Stop('there is no learner to write.')

    @property
    def way_back(self):
        return './silma restore %s' % (self.copy or 'FILE (the copy this walk saved)')

    def read(self):
        f = self.c.f
        f.halt()
        try:
            r = D.Reader(f.rd, f.wr).device(self.c.plans)
        finally:
            f.go_on()
        if r['chip'] in LF.CHIP_NAME and r['link'] == 'read' and not self.known(r):
            self.make(r['chip'])
        return r

    def known(self, r):
        plans = self.c.plans
        return any(not bad for _, bad in D.boards(plans, r['chip'], D.pins(plans['chips'][r['chip']], r)))

    def flash(self):
        self.found = self.c.look()
        size, self.part = self.c.known_part(self.found)
        return size >> 20, bytes.fromhex(self.found.jedec)

    def copy_flash(self, say):
        c = self.c
        size, _ = c.known_part(self.found)
        c.holding = c.held(self.found)
        c.f.halt()
        try:
            self.now, self.copy = c.copy_now(self.found, size)
        finally:
            c.f.go_on()

    def write_learner(self, chip, say):
        c = self.c
        self.make(chip)
        if c.marker(chip) is None:
            raise W.Stop('./silma cannot write a device with this chip yet.')
        c.f.halt()
        try:
            c.write(self.found, self.part, self.now, self.image.over(self.now), [], './silma learn again; it goes on from here')
        except Stop as e:
            raise W.Stop(str(e)) from e
        finally:
            c.leave()
        c.cable.sleep(START_S)
        return protect_pin(c.plans, chip).function

    def monitor(self):
        return self.c.cable.monitor()

    def send(self, data):
        self.c.cable.xfer(DEBUG_SLAVE, list(data))

    def recv(self, n):
        return self.c.cable.xfer(DEBUG_SLAVE, [], n)

    def sleep(self, seconds):
        self.c.cable.sleep(seconds)

    def clock(self):
        return self.c.cable.clock()


def run(commands, name, args=()):
    """one command to its end -> exit status"""
    ui = commands.ui
    try:
        return getattr(commands, name)(*args)
    except (Stop, K.CopyError) as e:
        ui.say('\nSTOP: %s' % e)
    except (W.Ended, KeyboardInterrupt):
        ui.say('\nStopped. %s' % ('What is in the device now: ./silma detect' if commands.wrote else NOTHING))
    except (F.FlashError, OSError) as e:
        ui.say('\nSTOP: %s. Is the cable in, and does the device have power?' % e)
    finally:
        commands.save_log()
    return 1
