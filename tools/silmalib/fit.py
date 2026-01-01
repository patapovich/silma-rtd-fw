# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""fit.py: does this board work with this panel, and is each file sound in itself?

Every answer is a row of the table CHECKS: an id, what is compared, and the texts a person reads. A STOP has no
switch that turns it off: the only way past it is another choice or a corrected hardware file.
"""
import collections
import difflib
import glob
import os
import re

from . import conf as C
from . import values as V

Item = collections.namedtuple('Item', 'level id label text why do')
# level: ok | note (the user should know) | gap (a fact missing from a file; shown by ./silma check only) |
#        untested (only when the user asks for it) | stop

# id: (label, text of a STOP or note, why it matters, what to do). {b} {p} = names, {bf} {pf} = file and line
CHECKS = collections.OrderedDict([
    ('KIND', ('connection',
              '{p} has an {pk} connection. {b} drives {bk} panels only.',
              'The two cannot work together, and the wrong signals on a panel can damage it.',
              'Choose a panel with an {bk} connection.')),
    ('SUPPLY-DIFF', ('panel supply',
                     '{p} needs {pv} V. {b} gives {bv} V.',
                     'The wrong voltage can destroy the panel the moment it gets power. No firmware can prevent that.',
                     'Choose another panel or board. If one of the numbers is wrong, correct it: {pf} or {bf}.')),
    ('SUPPLY-UNKNOWN', ('panel supply',
                        'The supply voltage of {who} is not on record ({wf}).',
                        'The wrong voltage can destroy the panel the moment it gets power, so Silma does not guess.',
                        'Find the voltage ({how}) and write it into that line.')),
    ('LANES', ('lanes',
               '{p} needs {pl} lanes. {b} has {bl}.',
               'The picture would not start.',
               'Choose another panel or board.')),
    ('SPEED', ('lane speed',
               '{p} needs {need:.2f} Gb/s for its picture. {b} carries at most {have:.2f} Gb/s ({bl} lanes at {bs} Gb/s).',
               'The picture would not start.',
               'Choose a panel with fewer pixels, or a board with a faster panel port.')),
    ('SPEED-USE', ('lane speed',
                   '{p} is set to run at {use} Gb/s ({pf}), {what}.',
                   'Silma runs the link at the speed of that line, not at the highest one.',
                   'Write another one of the panel\'s lane speeds into that line.')),
    ('SPEED-COMMON', ('lane speed',
                      '{p} runs at {ps}. {b} offers up to {bs} Gb/s. They share no speed.',
                      'The link to the panel would not start.',
                      'Choose another panel or board.')),
    ('CLOCK', ('pixel clock',
               '{p} needs a pixel clock of {pc} MHz. The chip {chip} has been run up to {cc} MHz.',
               'Above that nobody knows what the chip does.',
               'Choose a panel with fewer pixels. Or, when the data sheet of the panel allows a lower refresh rate, write '
               'that one into [timing] of its file (refresh and pixel clock).')),
    ('BACKLIGHT-DRIVER', ('backlight',
                          '{p} has bare LED strings and needs a driver for them. {b} has none{extra}.',
                          'Without the right driver the backlight stays dark; with a wrong one the LEDs can burn.',
                          'Use the backlight board made for this panel, and add it to {bf} as an [adapter ...] part.')),
    ('BACKLIGHT-SUPPLY', ('backlight',
                          '{p} wants {pr} V for its backlight. {b} gives {bv} V.',
                          'Too much voltage can destroy the backlight driver of the panel.',
                          'Choose another panel or board.')),
    ('BACKLIGHT-NONE', ('backlight',
                        '{p} has its own backlight driver and needs a supply for it. {b} has no such '
                        'output{extra}.',
                        'The backlight would stay dark.',
                        'Choose a board with a backlight supply, or another panel.')),
    ('BACKLIGHT-UNKNOWN', ('backlight',
                           'How the backlight of {who} is fed is not on record ({wf}).',
                           'A backlight on the wrong feed can burn, so Silma does not guess.',
                           'Find it out ({how}) and write it into that line.')),
    ('CONNECTOR-DIFF', ('connector',
                        'The two files name different connectors: {p} has "{pcn}", {b} has "{bcn}".',
                        'The cable does not fit. A cable that is made to fit by force or by an unknown adapter can put '
                        'the supply on a signal contact.',
                        'If one of the names is wrong, correct it ({pf} or {bf}; the names and what each '
                        'means: hw/connectors.conf). If both are right: a cable or adapter made for exactly this pair, '
                        'recorded in the board file as an [adapter ...] part.')),
    ('CONNECTOR-UNKNOWN', ('connector',
                           'The connector of {who} is not on record ({wf}).',
                           'Two connectors with the same number of contacts can be wired differently.',
                           'Look it up ({how}) and write its name into that line. The names: hw/connectors.conf')),
    ('BOARD-STATUS', ('board',
                      'There is no image of Silma for {b} yet. Only the ones the project tests it with exist.',
                      'The firmware does not know this board well enough.',
                      'Nothing on your side: the board becomes a choice when its status is "works" (./silma list).')),
    ('BOARD-NEW', ('board',
                   'There is no image of Silma for {b} yet. The lines above say how far its file fits this panel.',
                   'The file of a board is not enough today: the firmware also needs the board\'s table of '
                   'its buttons and the pins that are never written, and somebody has to prove them on a real board '
                   '(hw/README.md, "A new board").',
                   'Keep the files. ./silma share {bname} {pname} puts them into one text for the project. A device that '
                   'still runs its factory firmware can be asked itself: ./silma learn')),
    ('SUPPLY-JUMPER', ('panel supply',
                       'On {b} a jumper chooses the panel supply ({choices}). {need}',
                       'The wrong voltage can destroy the panel the moment it gets power, and the file of a board '
                       'cannot know where the jumper of your copy sits.',
                       '{do}')),
    ('SUPPLY-NOT-OFFERED', ('panel supply',
                            'silma.conf says the panel supply is {uv} V. {b} gives {choices}.',
                            'One of the two is wrong, and the wrong voltage can destroy the panel.',
                            'Measure at the panel connector and correct the line "panel supply" of silma.conf, or the '
                            'line "supply" of the board ({bf}).')),
    ('PANEL-OPEN', ('panel',
                    'These lines of {pf} are still open: {lines}.',
                    'An image is made from the numbers of the panel\'s file. Silma does not guess one.',
                    'Find each one (hw/README.md, "From a data sheet" says where to look). Until then the file can be '
                    'kept and shared, not built.')),
    ('BOARD-OPEN', ('{label}',
                    'The line "{key}" of {b} is not on record ({wf}).',
                    'This check needs it.',
                    'Find it and write it into that line (hw/README.md says what it is).')),
    ('BOARD-KEYS', ('board',
                    'Where {b} keeps its own keys in the flash is not on record ({bf}).',
                    'An image could overwrite them, and they cannot be made again.',
                    'No image is built until that line has a value.')),
    ('INPUT', ('inputs',
               'silma.conf asks for the USB-C input. {b} has no USB-C input.',
               '',
               'Remove the line "usb-c = yes" or run ./silma setup again.')),
    ('ACCEPT-FULL', ('panel id',
                     'silma.conf accepts the panel id {id}, but {pf} has {n} ids already.',
                     'An image takes no more than that.',
                     'Write it into the line "ids" of that file, in the place of one you do not need, and remove the line '
                     '"accept panel id" from silma.conf.')),
    ('NOT-MADE', ('image',
                  'No image can be made for {b} with {p}: {reason}.',
                  'An image is made from the numbers of the two files, and these do not give one.',
                  'If a value is wrong, correct it: {pf}. If they are right, choose another panel.')),
    ('NO-FIRMWARE', ('image',
                     'The firmware has no part for {b} yet.',
                     'The file of a board alone does not make an image yet.',
                     'Choose a board that ./silma list calls "works".')),
    ('UNTESTED', ('pair',
                  'Nobody has run {b} with {p} yet. On paper they fit: every check of the two files passed.',
                  'Paper is not proof. Wiring that is in no file (a cable, a jumper) can still be wrong.',
                  'If you want to be the first, add the line "untested = yes" to silma.conf '
                  '(./silma setup does it when you type  try ). Check the supply voltage and the cable twice '
                  'before the first power-on.')),
])

NOTES = {
    'TESTED-SUPPLY': 'panel {pv}, board not measured: accepted because {why}',
    'TESTED-CONNECTOR': 'not on record: accepted because {why}',
    'TESTED-BACKLIGHT': 'not on record: accepted because {why}',
    'ADAPTER': 'the LED strings of the panel are driven by the adapter {a}. It must sit between board and panel.',
    'BL-ALWAYS': 'on this board as delivered the backlight is on whenever the board has power (option '
                 'backlight-switch = no). Silma cannot switch or dim it.',
    'DIMMING-WIRE': 'the image dims by the wire you soldered (option {o} = yes). Nobody has run one yet; without the wire it is at full '
                    'light at every brightness (spec/backlight.md, "Board mod").',
    'USBC-TEST': 'the USB-C input is still in test on this board.',
    'USBC-NO': 'the line "usb-c = no" of silma.conf changes nothing: the image of a board has every input of that board.',
    'ACCEPT-ID': 'the image also lights a panel that says it is {id} (accept panel id in silma.conf); the file of {p} has {ids}.',
    'PANEL-TAKEN': '{what} ({pf} line {line})',
    'ACCEPT-KNOWN': 'the file of {p} has the id {id} already. The line "accept panel id" of silma.conf changes nothing.',
    'ACCEPT-NO-ID': 'the file of {p} has no id yet, so the image compares the size of the panel alone. The line "accept panel id" of '
                    'silma.conf changes nothing.',
}


DIMMING = 'backlight dimming'
GAPS = ('TESTED-SUPPLY', 'TESTED-CONNECTOR', 'TESTED-BACKLIGHT')


KEYSETS = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'spec', 'keys', 'keysets.tsv')
NAME = r'[a-z0-9][a-z0-9_]*'       # also the name of a folder and of a macro in the firmware: no -


def norm(text):
    """the letters and digits of a text, capitals folded: how a typed or printed name is compared"""
    return re.sub(r'[^a-z0-9]', '', text.lower())


class Hw:
    """every hardware file of a folder. A file with a mistake is left out of the lists and remembered in
    left_out, so that one bad file never stops the commands that do not need it."""

    def __init__(self, root):
        self.root, self.boards, self.panels, self.chips = root, {}, {}, {}
        self.bad, self.left_out = [], collections.OrderedDict()         # ConfError list; shown path -> kind
        self.connectors, self.contacts, self.tested = collections.OrderedDict(), {}, {}
        self.keysets = key_sets()
        path = os.path.join(root, 'connectors.conf')
        if os.path.exists(path):
            names = C.read(path, 'connectors', 'hw/connectors.conf')
            for key, v in names.sections.get('connectors', {}).items():
                self.connectors[key] = v.raw
            self.contacts = {sec[9:]: keys for sec, keys in names.sections.items() if sec.startswith('contacts ')}
        for kind, store in (('chip', self.chips), ('board', self.boards), ('panel', self.panels)):
            for path in sorted(glob.glob(os.path.join(root, kind + 's', '*.conf'))):
                shown = os.path.join('hw', kind + 's', os.path.basename(path))
                errs = []
                if not re.fullmatch(NAME + r'\.conf', os.path.basename(path)):
                    errs.append(C.ConfError(shown, 0, 'a file name is small letters, digits and _ , then .conf '
                                            '(for the printed text "AB-123": ab_123.conf). The printed text '
                                            'itself goes into the file, not into its name'))
                try:
                    c = C.read(path, kind, shown)
                    more = C.problems(c) + (panel_problems(c, self) if kind == 'panel' else
                                            board_problems(c, self) if kind == 'board' else [])
                    errs += [C.ConfError(shown, line, msg) for line, msg in more]
                except C.ConfError as e:
                    errs.append(e)
                if errs:
                    self.bad += errs
                    self.left_out[shown] = kind
                    continue
                store[c.name] = c
        path = os.path.join(root, 'tested.conf')
        if os.path.exists(path):
            t = C.read(path, 'tested', 'hw/tested.conf')
            for key, v in t.sections.get('tested', {}).items():
                a, _, b = key.partition(' + ')
                self.tested[(a.strip(), b.strip())] = (v.raw, v.note)

    def chip_of(self, b):
        """the chip a board names; None when Silma has no such chip"""
        return self.chips.get((b.get('board', 'chip') or '').lower())

    def broken(self, shown):
        return [e for e in self.bad if e.path == shown]

    def find(self, kind, typed):
        """a board or panel by what a person types: its file name, its name, its printed text or its label,
        capitals and punctuation aside. None when nothing or more than one thing matches."""
        store = self.boards if kind == 'board' else self.panels
        if typed.lower() in store:
            return store[typed.lower()]
        want = norm(typed)
        hits = []
        for c in store.values():
            mark = norm(c.get(kind, 'printed' if kind == 'board' else 'label') or '')
            # a sticker carries more than the model: "097L1JY12A (B2)" names the panel 097L1JY12A
            if want and (want in (norm(c.name), norm(c.get(kind, 'name')), mark) or
                         (kind == 'panel' and len(mark) >= 6 and want.startswith(mark))):
                hits.append(c)
        return hits[0] if len(hits) == 1 else None

    def left_out_file(self, kind, typed):
        """the shown path of a left-out file that `typed` names, or None"""
        shown = os.path.join('hw', kind + 's', typed.lower() + '.conf')
        return shown if shown in self.left_out else None

    def close(self, kind, typed):
        store = self.boards if kind == 'board' else self.panels
        hit = difflib.get_close_matches(typed.lower(), list(store), 1)
        return hit[0] if hit else None


def key_sets():
    """{name: [its buttons]} of the key sets, in the order of the table; {} in a copy of the tools without it"""
    try:
        with open(KEYSETS, encoding='utf-8') as f:
            rows = [text.split('\t')[:2] for text in f if text.strip() and not text.startswith('#')]
    except OSError:
        return {}
    out = collections.OrderedDict()
    for name, button in rows[1:]:
        out.setdefault(name, []).append(button)
    return out


def contact_problems(hw):
    """the tables of hw/connectors.conf: each belongs to a name and says of every contact, once and in order, what it carries"""
    out = []
    for name, rows in hw.contacts.items():
        m = re.search(r'\b(\d+) contacts$', name)
        if name not in hw.connectors or not m:
            out.append('[contacts %s] belongs to no name of [connectors] that ends in "N contacts"' % name)
            continue
        at = 0
        for key, v in rows.items():
            r = re.fullmatch(r'(\d+)(?: \.\. (\d+))?', key)
            first, last = (int(r.group(1)), int(r.group(2) or r.group(1))) if r else (0, 0)
            if first != at + 1 or last < first:
                out.append('line %d: [contacts %s] goes on with contact %d, not with "%s"' % (v.line, name, at + 1, key))
                break
            at = last
        else:
            if at != int(m.group(1)):
                out.append('[contacts %s] ends at contact %d' % (name, at))
    return out


def connector_problem(c, section, hw):
    """a connector must be one of the names of hw/connectors.conf, so that two files can be compared"""
    raw = c.get(section, 'connector')
    if raw is None or raw in C.UNKNOWN or not hw.connectors or raw in hw.connectors:
        return []
    close = difflib.get_close_matches(raw.lower(), list(hw.connectors), 1, 0.4)
    return [(c.line(section, 'connector'), 'connector = %s: this is not one of the connector names Silma compares.%s '
             'The names and what each means: hw/connectors.conf. A connector that is not there gets a new line there '
             'first' % (raw, ' Did you mean "%s"?' % close[0] if close else ''))]


def must_have(p, sec, key):
    """an image needs a value on this line of a panel file, and nothing stands in for it"""
    return C.line_of('panel', sec, key).open and V.stand_in(p, sec, key) is None


def taken(p):
    """the lines of a panel file that say "not known" and what an image takes for each: (line, text)"""
    out = []
    for sec, keys in p.sections.items():
        for key, v in keys.items():
            other = V.stand_in(p, sec, key)
            if other:
                out.append((v.line, '"%s" is %s. An image takes "%s": %s' % (key, v.raw, *other)))
    return out


def todo(c):
    """what a sound file still lacks before its hardware can be chosen in a new pair: (line, text)"""
    if c.kind == 'panel':
        need = [('connection', 'supply', 'the supply voltage of the panel; without it the panel is refused with every new board'),
                ('connection', 'connector', 'the connector, one of the names of hw/connectors.conf'),
                ('backlight', 'kind', 'how the backlight is fed')]
        if c.get('backlight', 'kind') == 'own driver':
            need.append(('backlight', 'supply', 'the supply voltage of the backlight'))
    else:
        need = [('panel port', 'supply', 'the supply voltage the board gives a panel'),
                ('panel port', 'connector', 'the connector, one of the names of hw/connectors.conf'),
                ('panel port', 'backlight', 'what the board offers a backlight: none, led strings or supply N V'),
                ('board', 'flash status', 'the two status bytes the flash had as the board came; an image gives them back after a write'),
                ('protected flash', 'keys of the board', 'where the board keeps its own keys; without it no image is built')]
    out = []
    for sec, key, text in need:
        if c.get(sec, key) is None:
            out.append((0, 'the line "%s" is missing under [%s]: %s' % (key, sec, text)))
        elif not c.known(sec, key):
            out.append((c.line(sec, key), '%s = %s: %s' % (key, c.get(sec, key), text)))
    listed = {line for line, _ in out}
    if c.kind == 'panel':
        for sec, keys in c.sections.items():
            for key, v in keys.items():
                if v.raw in C.UNKNOWN and v.line not in listed and must_have(c, sec, key):
                    out.append((v.line, '%s = %s: no image is made without it' % (key, v.raw)))
                elif C.half('panel', sec, key, v.raw):
                    out.append((v.line, '%s = %s: %s' % (key, v.raw, C.half('panel', sec, key, v.raw))))
    elif c.get('board', 'status') != 'works':
        for keys in c.sections.values():
            for key, v in keys.items():
                if v.raw in C.UNKNOWN and v.line not in listed:
                    out.append((v.line, '%s = %s%s' % (key, v.raw, ': ' + v.note if v.note else '')))
    if c.kind == 'board':
        miss = [r for r in ('panel supply', 'backlight enable', 'hdmi hot plug', 'flash write protect')
                if r not in c.sections.get('pins', {})]
        if miss and c.get('board', 'status') != 'works':       # a board that works is refused without them
            out.append((0, '[pins] has no line for: %s. Every image needs these four (a note is no line)' % ', '.join(miss)))
        keys = key_sets().get(c.get('board', 'buttons'))
        try:
            V.readings(c, keys) if keys and c.get('board', 'status') != 'works' else None
        except C.ConfError as e:
            out.append((e.line or c.line('board', 'buttons'), e.msg))
        except ValueError:
            pass                # a malformed line: problems() of conf.py has the message
        if c.get('board', 'status') != 'works':
            out += sound_problems(c)
        # lines that are right and that no image can follow yet: said here, not first by a build
        for key, v in c.sections.get('pins', {}).items():
            if key.startswith('with picture '):
                out.append((v.line, '%s: no image switches a pin with the picture yet, so this board can be written and '
                            'checked, not built' % key))
        for key, can in (('syncs', 'separate'), ('timing list', 'chip')):
            v = c.sections.get('vga', {}).get(key)
            if v and v.raw != can:
                out.append((v.line, '%s = %s: the images can use "%s" so far (spec/vga/README.md, "On a board")' % (key, v.raw, can)))
        if c.get('inputs', 'displayport'):
            out.append((c.line('inputs', 'displayport'), 'displayport: the file can say that the board has one; how it is '
                        'wired has no lines yet, and no image uses it'))
        if (C.bsupply(c.get('panel port', 'supply', 'not known'))[1]):
            out.append((c.line('panel port', 'supply'), 'supply = %s: each user says where the jumper sits: the line '
                        '"panel supply = N V" of silma.conf' % c.get('panel port', 'supply')))
    return sorted(out)


def clock_mhz(p):
    """the display clock the firmware runs the panel at: totals x refresh"""
    return int(p.get('timing', 'h total')) * int(p.get('timing', 'v total')) * C.qty(p.get('timing', 'refresh'), 'Hz') / 1e6


def dimming_option(b):
    """the option of the board that its pin for dimming goes with, '' without one"""
    m = re.search(r'with option ([a-z0-9-]+)', b.get('pins', DIMMING, ''))
    return m.group(1) if m else ''


def not_taken(b):
    """the lines of a board file that the reader knows and that no image takes from it yet: (line, what). On a board of the firmware they
    would say something that its image does not do (gate hwfiles)"""
    out = [(b.line('board', 'infrared'), 'infrared = fitted')] if b.get('board', 'infrared') == 'fitted' else []
    for use, v in b.sections.get('pins', {}).items():
        if 'with option ' in v.raw and use != DIMMING:
            out.append((v.line, use + ' = .., with option'))
    return sorted(out)


def panel_problems(p, hw):
    """a panel file against itself"""
    out = []
    try:
        t = p.sections['timing']
        w, h = C.pair(p.get('panel', 'resolution'))
        ht, vt = int(t['h total'].raw), int(t['v total'].raw)
        known = all(t[k].raw not in C.UNKNOWN for k in ('h sync', 'h back porch', 'v sync', 'v back porch'))
        if not known:
            pass
        elif ht < w + int(t['h sync'].raw) + int(t['h back porch'].raw) + 1:
            out.append((t['h total'].line, 'h total %d is too small for %d pixels + sync %s + back porch %s' % (
                ht, w, t['h sync'].raw, t['h back porch'].raw)))
        if known and vt < h + int(t['v sync'].raw) + int(t['v back porch'].raw) + 1:
            out.append((t['v total'].line, 'v total %d is too small for %d lines + sync %s + back porch %s' % (
                vt, h, t['v sync'].raw, t['v back porch'].raw)))
        ck, typ = clock_mhz(p), C.qty(t['pixel clock'].raw, 'MHz')
        if abs(ck - typ) > typ * 0.005:
            out.append((t['pixel clock'].line, 'pixel clock %s MHz does not fit the totals: %d x %d x %s Hz = %.2f MHz' % (
                t['pixel clock'].raw.split()[0], ht, vt, t['refresh'].raw.split()[0], ck)))
        lim = C.rng(p.get('limits', 'pixel clock'), 'MHz')
        if lim and not ((lim[0] or 0) <= ck <= (lim[1] or 1e9)):
            out.append((p.line('limits', 'pixel clock'), 'the pixel clock of [timing], %.2f MHz (h total x v total x '
                        'refresh), is outside the pixel clock of [limits], %s' % (ck, p.get('limits', 'pixel clock'))))
        area = C.pair(p.get('panel', 'active area'), 'mm')
        if area:
            inch = (area[0] ** 2 + area[1] ** 2) ** 0.5 / 25.4
            size = C.qty(p.get('panel', 'size'), 'in')
            if abs(inch - size) > size * 0.1:
                out.append((p.line('panel', 'active area'), 'active area %s has a diagonal of %.1f in, and size says %g in. '
                            'Is it in mm?' % (p.get('panel', 'active area'), inch, size)))
        for key in ('lane speeds', 'use lane speed'):
            if p.get('connection', 'kind') == 'edp' and not p.known('connection', key):
                out.append((p.line('connection', key), '%s = %s: an eDP panel needs it (the data sheet of the panel)' % (
                    key, p.get('connection', key))))
        use = p.get('connection', 'use lane speed')
        if p.known('connection', 'lane speeds') and use not in C.UNKNOWN and use not in C.items(p.get('connection', 'lane speeds')):
            out.append((p.line('connection', 'use lane speed'), 'use lane speed %s is not one of the lane speeds %s' % (
                use, p.get('connection', 'lane speeds'))))
    except (KeyError, ValueError, TypeError):
        pass                    # a malformed line: problems() of conf.py has the message
    return out + connector_problem(p, 'connection', hw)


def sound_problems(b):
    """[sound] against the line audio and the pins"""
    kind, amp = b.get('board', 'audio'), b.get('sound', 'amplifier')
    if kind == 'none' and 'sound' in b.sections:
        return [(min((v.line for v in b.sections['sound'].values()), default=0), 'a part [sound] with audio = none: one of the two is wrong')]
    if kind in ('dac', 'dout') and 'sound' not in b.sections:
        return [(b.line('board', 'audio'), 'audio = %s: an image needs the part [sound]: what is connected, and whether the amplifier may play' % kind)]
    if kind in ('dac', 'dout') and amp == 'released to play' and b.get('pins', 'amplifier mute') is None:
        return [(b.line('sound', 'amplifier'), 'amplifier = %s: [pins] has no line "amplifier mute", the pin that releases it' % amp)]
    return []


def board_problems(b, hw):
    out = connector_problem(b, 'panel port', hw)
    for sec, key in (('inputs', 'hdmi'), ('inputs', 'hdmi 2'), ('inputs', 'usb-c'), ('inputs', 'vga')):
        if b.get(sec, key) == 'works' and b.get('board', 'status') in ('new', 'test images only'):
            out.append((b.line(sec, key), '%s = works: an input can say "works" only on a board whose status is '
                        '"works"; until then write "%s"' % (key, b.get('board', 'status'))))
    if (b.get('inputs', 'vga') is None) != ('vga' not in b.sections):
        out.append((b.line('inputs', 'vga') or b.line('vga', 'syncs'), 'the line "vga" in [inputs] and the part [vga] go together: '
                    'one is there without the other'))
    if b.get('board', 'chip') and not hw.chip_of(b):
        out.append((b.line('board', 'chip'), 'chip = %s: Silma has no such chip. It runs on: %s' % (
            b.get('board', 'chip'), ', '.join(c.get('chip', 'name') for c in hw.chips.values()))))
    keyset = b.get('board', 'buttons')
    if hw.keysets and keyset not in (None, *C.UNKNOWN, *hw.keysets):
        close = difflib.get_close_matches(keyset.lower(), hw.keysets, 1)
        out.append((b.line('board', 'buttons'), 'buttons = %s: there is no key set of this name.%s The names: %s (spec/keys/keysets.tsv)' % (
            keyset, ' Did you mean "%s"?' % close[0] if close else '', ', '.join(hw.keysets))))
    if V.READINGS in b.sections and keyset in hw.keysets:
        try:
            V.readings(b, hw.keysets[keyset], started=b.get('board', 'status') != 'works')
        except C.ConfError as e:
            out.append((e.line, e.msg))
        except ValueError:
            pass                # a malformed line: problems() of conf.py has the message
    for sec, keys in b.sections.items():
        if sec.startswith('option '):
            choices = C.items(keys['choices'].raw) if 'choices' in keys else []
            for ch in choices:
                if ch not in keys:
                    out.append((keys['choices'].line, 'the choice "%s" of [%s] has no line that says what it means' % (ch, sec)))
            if 'default' in keys and keys['default'].raw not in choices:
                out.append((keys['default'].line, 'default = %s is not one of the choices of [%s]' % (keys['default'].raw, sec)))
    for use, v in b.sections.get('pins', {}).items():
        for name in re.findall(r'with option ([a-z0-9-]+)', v.raw):
            if C.items(b.get('option ' + name, 'choices', '')) != ['no', 'yes']:
                out.append((v.line, '%s: with option %s needs a part [option %s] with "choices = no, yes"' % (use, name, name)))
    out += sound_problems(b) if b.get('board', 'status') == 'works' or b.get('board', 'audio') == 'none' else []
    lanes, order = b.get('panel port', 'lanes'), b.get('panel port', 'lane order')
    if lanes and order and lanes.isdigit() and order not in C.UNKNOWN and len(order.split()) != int(lanes):
        out.append((b.line('panel port', 'lane order'), 'lane order = %s: the board has %s lanes, so this line holds '
                    '%s numbers, like "%s"' % (order, lanes, lanes, ' '.join(str(i) for i in range(int(lanes))))))
    chip = hw.chip_of(b)
    speed = b.get('panel port', 'lane speed')
    if chip and speed and speed not in C.UNKNOWN and C.qty(speed, 'Gb/s') not in [
            C.qty(x, 'Gb/s') for x in C.items(chip.get('display', 'lane speeds'))]:
        out.append((b.line('panel port', 'lane speed'), 'lane speed = %s: the chip %s has the lane speeds %s' % (
            speed, chip.get('chip', 'name'), chip.get('display', 'lane speeds'))))
    pins = b.sections.get('pins', {})
    used = {}
    for role, v in pins.items():
        m = re.match(r'pin (\d+)', v.raw)
        if m and not 1 <= int(m.group(1)) <= 128:
            out.append((v.line, '%s = %s: the chip has pins 1 to 128' % (role, v.raw.split(',')[0])))
    for role, v in pins.items():
        try:
            pn = C.pin(v.raw)['pin']
        except ValueError:
            continue
        if pn in used:
            out.append((v.line, '%s is used twice: for "%s" and for "%s"' % (pn, used[pn], role)))
        used[pn] = role
    if b.get('board', 'status') == 'works':
        if not b.known('protected flash', 'keys of the board'):
            out.append((b.line('protected flash', 'keys of the board') or 0,
                        'a board with status "works" must say where it keeps its keys ([protected flash])'))
    if b.get('board', 'status') == 'works':
        miss = [r for r in ('panel supply', 'backlight enable', 'hdmi hot plug', 'flash write protect') if r not in pins]
        if miss:
            out.append((b.line('board', 'status'), 'status = works: a board with this status needs four proven pins in '
                        '[pins]; missing: %s' % ', '.join(miss)))
    return out


def options(board, user):
    """the board's options with the user's choice or the default: {name: (value, text)}"""
    out = collections.OrderedDict()
    for sec, keys in board.sections.items():
        if sec.startswith('option '):
            name = sec[7:]
            val = user.get('', name) if user else None
            val = val or keys['default'].raw
            out[name] = (val, keys[val].raw if val in keys else '')
    return out


def accepted(panel, user):
    """the id that silma.conf adds to the image for this panel, '' without one or when the line changes nothing"""
    text = user.get('', 'accept panel id') if user else None
    return text if text and V.accept(panel, text) == 'new' else ''


def need_gbps(p):
    bits = C.qty(p.get('panel', 'colour depth'), 'bit') * 3
    return clock_mhz(p) * bits / 1000.0


def check_pair(hw, board, panel, user=None, made=None, supply=None):
    """-> list of Item in the order a person reads them; the last word is result(items). made(board, panel) says why no
    image can be made for the pair of file names: '' when it can, None when there is no firmware for the board (made=None: not asked)"""
    b, p = board, panel
    chip = hw.chip_of(b)
    bn, pn = b.get('board', 'name'), p.get('panel', 'name')
    tested = hw.tested.get((b.name, p.name), (None, ''))[0]
    works = tested in ('works', 'test images only')     # somebody has had this pair powered: it does not burn
    out = []

    def stop(cid, **kw):
        label, text, why, do = CHECKS[cid]
        kw.update(b=bn, p=pn, bf=kw.get('bf', b.path), pf=kw.get('pf', p.path))
        out.append(Item('stop', cid, label.format(**kw), text.format(**kw), why.format(**kw), do.format(**kw)))

    def ok(label, text):
        out.append(Item('ok', '', label, text, '', ''))

    def note(cid, label, **kw):
        kw.setdefault('why', 'this pair is known to work')
        out.append(Item('gap' if cid in GAPS else 'note', cid, label, NOTES[cid].format(**kw), '', ''))

    status = b.get('board', 'status')
    if status == 'test images only':
        stop('BOARD-STATUS')
        return out                      # the one thing to know about this choice
    # 1 connection kind
    pk, bk = p.get('connection', 'kind'), b.get('panel port', 'kind')
    if pk != bk:
        stop('KIND', pk=pk.upper() if pk == 'lvds' else 'eDP', bk='eDP')
        return out                      # nothing below means anything across two kinds of connection
    ok('connection', 'eDP on both')
    # 2 supply
    pv = C.qty(p.get('connection', 'supply'), 'V')
    bv, jumper = C.bsupply(b.get('panel port', 'supply'))
    choices = ' or '.join('%g V' % v for v in jumper or ([] if bv is None else [bv]))
    supply = supply or (user.get('', 'panel supply') if user else None)
    uv, bvf = C.qty(supply, 'V') if supply else None, b.where('panel port', 'supply')
    refused = uv is not None and bool(choices) and not any(same_volts(uv, v) for v in jumper or [bv])
    if refused:
        stop('SUPPLY-NOT-OFFERED', uv='%g' % uv, choices=choices, bf=bvf)
    elif uv is not None and bv is None:         # the user's own copy of the board, measured
        bv, bvf = uv, 'the line "panel supply" of silma.conf'
    elif jumper and pv is None:
        stop('SUPPLY-UNKNOWN', who=pn, wf=p.where('connection', 'supply'), how='the data sheet of the panel')
    elif jumper and not any(same_volts(pv, v) for v in jumper):
        stop('SUPPLY-JUMPER', choices=choices, need='%s needs %g V, which is not among them.' % (pn, pv),
             do='Choose a board that gives %g V, or another panel.' % pv)
    elif jumper:
        stop('SUPPLY-JUMPER', choices=choices, need='%s needs %g V.' % (pn, pv),
             do='Set the jumper to %g V without the panel connected, measure at the panel connector, then write the '
                'line "panel supply = %g V" into silma.conf (./silma setup asks for it).' % (pv, pv))
    if refused or (jumper and bv is None):
        pass
    elif pv is not None and bv is not None:
        if not same_volts(pv, bv):
            stop('SUPPLY-DIFF', pv='%g' % pv, bv='%g' % bv, pf=p.where('connection', 'supply'), bf=bvf)
        elif pv == bv:
            ok('panel supply', '%g V on both' % pv)
        else:
            ok('panel supply', 'the panel needs %g V, the board gives %g V: within %d %%' % (pv, bv, VOLTS_NEAR))
    elif works:
        note('TESTED-SUPPLY', 'panel supply', pv='%g V' % pv if pv is not None else 'not on record')
    else:
        if pv is None:
            stop('SUPPLY-UNKNOWN', who=pn, wf=p.where('connection', 'supply'), how='the data sheet of the panel')
        if bv is None:
            stop('SUPPLY-UNKNOWN', who=bn, wf=bvf,
                 how='a meter at the panel connector, or the jumper setting printed on the board')
    # 3 lanes, speed, clock
    pl, bl = int(p.get('connection', 'lanes')), int(b.get('panel port', 'lanes')) if b.known('panel port', 'lanes') else None
    if bl is None:
        stop('BOARD-OPEN', label='lanes', key='lanes', wf=b.where('panel port', 'lanes'))
        bl = pl                         # the lines below are compared as if the board had enough
    elif pl > bl:
        stop('LANES', pl=pl, bl=bl)
    else:
        ok('lanes', 'panel %d, board %d' % (pl, bl))
    bs = C.qty(b.get('panel port', 'lane speed'), 'Gb/s')
    if bs is None:
        stop('BOARD-OPEN', label='lane speed', key='lane speed', wf=b.where('panel port', 'lane speed'))
    elif p.known('connection', 'lane speeds'):
        ps = [C.qty(s, 'Gb/s') for s in C.items(p.get('connection', 'lane speeds'))]
        common = [s for s in ps if s <= bs]
        need = need_gbps(p)
        if not common:
            stop('SPEED-COMMON', ps=p.get('connection', 'lane speeds'), bs='%g' % bs)
        else:
            have = min(pl, bl) * max(common) * 0.8
            if need > have:
                stop('SPEED', need=need, have=have, bl=min(pl, bl), bs='%g' % max(common))
            else:
                ok('lane speed', '%g Gb/s: the picture needs %.2f of %.2f Gb/s' % (max(common), need, have))
            use = C.qty(p.get('connection', 'use lane speed'), 'Gb/s')
            carry = min(pl, bl) * use * 0.8 if use is not None else need
            if need <= have and (carry < need or (use or 0) > bs):
                stop('SPEED-USE', pf=p.where('connection', 'use lane speed'), use='%g' % use, what='which is above the %g Gb/s of %s' % (
                    bs, bn) if use > bs else 'which carries %.2f Gb/s of picture here (lanes x speed x 0.8), and the picture needs %.2f' % (
                    carry, need))
    if chip:
        cc = C.rng(chip.get('display', 'display clock'), 'MHz')[1]
        ck = clock_mhz(p)
        if ck > cc:
            stop('CLOCK', pc='%.2f' % ck, cc='%g' % cc, chip=chip.get('chip', 'name'))
        else:
            ok('pixel clock', '%.2f MHz (h total x v total x refresh); the chip has been run up to %g MHz' % (ck, cc))
    # 4 backlight
    pb = p.get('backlight', 'kind')
    bb = b.get('panel port', 'backlight')
    adapters = [(s[8:], k) for s, k in b.sections.items() if s.startswith('adapter ')]
    opts = options(b, user)
    fit = [a for a, k in adapters if k['backlight'].raw == pb]

    def board_unknown():
        if works:
            note('TESTED-BACKLIGHT', 'backlight')
        else:
            stop('BACKLIGHT-UNKNOWN', who=bn, wf=b.where('panel port', 'backlight'), how='the seller\'s page or the board itself')

    if pb in C.UNKNOWN:
        if works:
            note('TESTED-BACKLIGHT', 'backlight')
        else:
            stop('BACKLIGHT-UNKNOWN', who=pn, wf=p.where('backlight', 'kind'), how='the data sheet of the panel')
            if bb in C.UNKNOWN and not adapters:
                board_unknown()
    elif pb == 'led strings':
        if bb == 'led strings':
            ok('backlight', 'LED strings, driven by the board')
        elif fit:
            note('ADAPTER', 'backlight', a=b.get('adapter ' + fit[0], 'name'))
            sw = b.get('adapter ' + fit[0], 'backlight switch', '')
            if sw.startswith('option ') and opts.get(sw[7:], ('yes',))[0] == 'no':
                note('BL-ALWAYS', 'backlight')
        elif bb in C.UNKNOWN:
            board_unknown()
        else:
            stop('BACKLIGHT-DRIVER', extra=' (its backlight output: %s)' % bb if bb != 'none' else '',
                 bf=b.path)
    else:                               # own driver
        pr = C.rng(p.get('backlight', 'supply', 'not known'), 'V')
        if bb in C.UNKNOWN:
            board_unknown()
        elif not bb.startswith('supply '):
            stop('BACKLIGHT-NONE', extra=' (its backlight output drives bare LED strings)' if bb == 'led strings' else
                 ' (%s)' % b.where('panel port', 'backlight'))
        elif pr is None:
            stop('BACKLIGHT-UNKNOWN', who=pn, wf=p.where('backlight', 'supply'), how='the data sheet of the panel')
        else:
            v = C.qty(bb[7:], 'V')
            if not pr[0] <= v <= pr[1]:
                stop('BACKLIGHT-SUPPLY', pr=p.get('backlight', 'supply')[:-1].rstrip(), bv='%g' % v)
            else:
                ok('backlight', 'the panel has its own driver; the board feeds it with %g V' % v)
    if opts.get(dimming_option(b), ('no',))[0] == 'yes':
        note('DIMMING-WIRE', 'backlight', o=dimming_option(b))
    # 5 connector
    pcn, bcn = p.get('connection', 'connector'), b.get('panel port', 'connector')
    if pcn in C.UNKNOWN or bcn in C.UNKNOWN:
        if works:
            note('TESTED-CONNECTOR', 'connector')
        else:
            if pcn in C.UNKNOWN:
                stop('CONNECTOR-UNKNOWN', who=pn, wf=p.where('connection', 'connector'), how='the data sheet of the panel')
            if bcn in C.UNKNOWN:
                stop('CONNECTOR-UNKNOWN', who=bn, wf=b.where('panel port', 'connector'), how='the seller\'s page or the board itself')
    elif pcn != bcn:
        stop('CONNECTOR-DIFF', pcn=pcn, bcn=bcn, bf=b.path)
    else:
        ok('connector', pcn + ' on both by name. A name is no proof of the wiring: before the first power-on compare '
           'the contact tables of both data sheets%s, the supply contacts first' % (
               ' with the one in hw/connectors.conf' if pcn in hw.contacts else ''))
    # 6 the board itself, the user's wishes
    if not b.known('protected flash', 'keys of the board'):
        stop('BOARD-KEYS', bf=b.where('protected flash', 'keys of the board'))
    usbc, asked = b.get('inputs', 'usb-c'), user.get('', 'usb-c') if user else None
    if usbc is None and asked == 'yes':
        stop('INPUT')
    if usbc is not None:
        if usbc != 'works':
            note('USBC-TEST', 'inputs')
        if asked == 'no':
            note('USBC-NO', 'inputs')
    extra = user.get('', 'accept panel id') if user else None
    if extra:
        what = V.accept(p, extra)
        if what == 'full':
            stop('ACCEPT-FULL', id=extra, n=V.IDS, pf=p.where('reports', 'ids'))
        else:
            note({'new': 'ACCEPT-ID', 'known': 'ACCEPT-KNOWN', 'no ids': 'ACCEPT-NO-ID'}[what], 'panel id', id=extra, p=pn,
                 ids=' and '.join(V.known_ids(p)))
    open_p = ['"%s" (line %d)' % (k, v.line) for s in ('connection', 'timing', 'power', 'limits')
              for k, v in p.sections.get(s, {}).items() if (v.raw in C.UNKNOWN and must_have(p, s, k)) or C.half('panel', s, k, v.raw)]
    for line, text in taken(p):
        note('PANEL-TAKEN', 'panel', what=text, pf=p.path, line=line)
    if open_p:
        stop('PANEL-OPEN', lines=', '.join(open_p))
    # 7 has anybody run it?
    if status == 'new':                 # said last: the lines above are what a person with a new board can act on
        stop('BOARD-NEW', bname=b.name, pname=p.name)
    elif not any(i.level == 'stop' for i in out):
        remark = hw.tested.get((b.name, p.name), ('', ''))[1]
        why = made(b.name, p.name) if made else ''
        if why is None:
            stop('NO-FIRMWARE')
        elif why:
            stop('NOT-MADE', reason=why.rstrip('.'))
        elif tested == 'works':
            ok('pair', 'known to work together' + (' (%s)' % remark if remark else ''))
        elif user and user.get('', 'untested') == 'yes':
            out.append(Item('note', 'UNTESTED', 'pair', 'nobody has run this pair yet; you chose to try it '
                            '(untested = yes)', '', ''))
        else:
            label, text, why, do = CHECKS['UNTESTED']
            out.append(Item('untested', 'UNTESTED', label, text.format(b=bn, p=pn), why, do))
    return out


VOLTS_NEAR = 5                          # per cent: a supply measured with a meter against the nominal value of a data sheet


def same_volts(a, b):
    return abs(a - b) * 100 <= VOLTS_NEAR * max(a, b)


def result(items):
    """'stop', 'untested' or 'ok'"""
    levels = {i.level for i in items}
    return 'stop' if 'stop' in levels else 'untested' if 'untested' in levels else 'ok'


def short_reason(items):
    """one line for the lists of setup: why a pair cannot be used"""
    stops = [i for i in items if i.level == 'stop']
    stops.sort(key=lambda i: i.id != 'BOARD-NEW')       # a new board is the reason, whatever else does not fit
    text = stops[0].text if stops else ''
    return text, max(0, len(stops) - 1)
