# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""conf.py: read and check one Silma file of values.

A file is lines of `key = value`, grouped under `[section]` lines. Text after a `#` is a note for people.
There is nothing else: no include, no variable, no formula, no condition (hw/README.md). What a key may hold is
said in hw/schema.conf, so every mistake gets a message with the file, the line and what was expected.
"""
import collections
import difflib
import os
import re

UNKNOWN = ('not known', 'not measured', 'not read yet', 'not recorded')
SPEEDS = (1.62, 2.7, 5.4)                  # eDP lane speeds, Gb/s
DRIVES = (400, 600, 800, 1200)              # mV, standard levels 0..3
PREEMPH = (0, 3.5, 6, 9.5)                  # dB, standard levels 0..3
MODES = ('push-pull', 'open drain', 'input', 'analog')


class ConfError(Exception):
    def __init__(self, path, line, msg):
        self.path, self.line, self.msg = path, line, msg
        Exception.__init__(self, '%s%s: %s' % (path, ' line %d' % line if line else '', msg))


Value = collections.namedtuple('Value', 'raw note line')


class Conf:
    def __init__(self, path, kind):
        self.path, self.kind = path, kind
        self.name = os.path.basename(path)[:-len('.conf')] if path.endswith('.conf') else os.path.basename(path)
        self.sections = collections.OrderedDict()

    def get(self, section, key, default=None):
        v = self.sections.get(section, {}).get(key)
        return v.raw if v else default

    def line(self, section, key):
        v = self.sections.get(section, {}).get(key)
        return v.line if v else 0

    def where(self, section, key):
        n = self.line(section, key)
        return '%s line %d' % (self.path, n) if n else self.path

    def known(self, section, key):
        v = self.get(section, key)
        return v is not None and v not in UNKNOWN


def read(path, kind, shown=None):
    """parse one file; `shown` is the path to print in messages"""
    conf = Conf(shown or path, kind)
    section = None
    try:
        with open(path, encoding='utf-8-sig') as f:
            lines = f.read().splitlines()
    except OSError:
        raise ConfError(shown or path, 0, 'the file cannot be read') from None
    except UnicodeError:
        lines = ['\0']
    if any('\0' in text for text in lines):
        raise ConfError(shown or path, 0, 'the file is not plain text (UTF-8). Save it again as plain text, '
                        'encoding UTF-8')
    for n, text in enumerate(lines, 1):
        note = ''
        m = re.search(r'(^|\s)#', text)
        if m:
            text, note = text[:m.start()], text[m.end():].strip()
        text = text.strip()
        if not text:
            continue
        m = re.fullmatch(r'\[([a-zA-Z0-9 .:_-]+)\]' if kind == 'schema' else r'\[([a-z0-9 ._-]+)\]', text)
        if m:
            section = m.group(1)
            if section in conf.sections:
                raise ConfError(conf.path, n, 'the part [%s] is in the file twice' % section)
            conf.sections[section] = collections.OrderedDict()
            continue
        if text.startswith('['):
            raise ConfError(conf.path, n, 'a part name is small letters in square brackets, like [panel]')
        if '=' not in text:
            raise ConfError(conf.path, n, 'expected "name = value", found "%s"' % text)
        key, raw = (s.strip() for s in text.split('=', 1))
        if key == '':
            raise ConfError(conf.path, n, 'a line reads "name = value"; this one has no name before the =')
        if section is None:
            if kind != 'user':
                raise ConfError(conf.path, n, 'the line "%s" comes before the first [part] line' % key)
            section = ''
            conf.sections[''] = collections.OrderedDict()
        if key in conf.sections[section]:
            raise ConfError(conf.path, n, '"%s" is set twice%s' % (key, ' in [%s]' % section if section else ''))
        if raw == '':
            raise ConfError(conf.path, n, '"%s" has no value' % key)
        conf.sections[section][key] = Value(raw, note, n)
    return conf


# ---- values --------------------------------------------------------------------------------------------------

def num(s):
    return float(s) if re.fullmatch(r'\d+(\.\d+)?', s) else None


def qty(raw, unit):
    """'3.3 V' -> 3.3; None when the value is not known"""
    if raw in UNKNOWN:
        return None
    m = re.fullmatch(r'(\d+(?:\.\d+)?) ?(\S.*)', raw)
    if not m or m.group(2) != unit:
        raise ValueError('write a number and %s, for example "%s"' % (unit, EXAMPLE.get(unit, '1 ' + unit)))
    return float(m.group(1))


def rng(raw, unit):
    """'83 .. 218.7 MHz', 'up to 2000 us', 'from 23 Hz' -> (low, high), None for an open end"""
    if raw in UNKNOWN:
        return None
    u = (' ' + unit) if unit else ''
    for pat, pick in ((r'(\S+) \.\. (\S+)', lambda m: (num(m.group(1)), num(m.group(2)))),
                      (r'up to (\S+)', lambda m: (None, num(m.group(1)))),
                      (r'from (\S+)', lambda m: (num(m.group(1)), None))):
        m = re.fullmatch(pat + re.escape(u), raw)
        if m:
            lo, hi = pick(m)
            if (lo is None and hi is None) or (m.re.groups == 2 and (lo is None or hi is None)):
                break
            if lo is not None and hi is not None and lo > hi:
                raise ValueError('the first number is larger than the second')
            return lo, hi
    m = re.fullmatch(r'(\d+(?:\.\d+)?)' + (' ?' + re.escape(unit) if unit else ''), raw)
    if m:                                   # one value: a range of one
        return float(m.group(1)), float(m.group(1))
    raise ValueError('write "A .. B%s", "up to B%s", "from A%s" or one value "A%s"' % (u, u, u, u))


def pair(raw, unit=''):
    """'2048 x 1536' -> (2048.0, 1536.0)"""
    if raw in UNKNOWN:
        return None
    m = re.fullmatch(r'(\d+(?:\.\d+)?) ?x ?(\d+(?:\.\d+)?)' + (' ?' + re.escape(unit) if unit else ''), raw)
    if not m:
        raise ValueError('write two numbers with an x between them, like "%s"' %
                         ('12 x 18.5 mA' if unit == 'mA' else '196.6 x 147.5 mm' if unit else '2048 x 1536'))
    return float(m.group(1)), float(m.group(2))


def place(raw):
    """'0x5F000, 4 KB' -> (0x5F000, 4096)"""
    m = re.fullmatch(r'0x([0-9A-F]{4,6}), (\d+) KB', raw)
    if not m:
        raise ValueError('write where it starts and how long it is, like "0x5F000, 4 KB"')
    return int(m.group(1), 16), int(m.group(2)) * 1024


def items(raw):
    return [s.strip() for s in raw.split(',')]


def reading(raw):
    """'buttons 2, 200 .. 216' -> ('buttons 2', 200, 216)"""
    m = re.fullmatch(r'(buttons(?: 2)?), (.+)', raw)
    if not m:
        raise ValueError('write the pin line it was read on and what the chip read (0 to 255), like "buttons, 8 .. 28"')
    lo, hi = rng(m.group(2), '') or (-1, -1)
    lo, hi = lo or 0, 255 if hi is None else hi
    if not 0 <= lo <= hi <= 255 or lo % 1 or hi % 1:
        raise ValueError('the chip reads whole numbers from 0 to 255')
    return m.group(1), int(lo), int(hi)


def bsupply(raw):
    """what a board gives a panel: '3.3 V' -> (3.3, None); 'by jumper: 3.3 V, 5 V, 12 V' -> (None, [3.3, 5.0, 12.0]): the
    file of a board cannot know where the jumper of one copy sits, so it names no single voltage"""
    if raw in UNKNOWN:
        return None, None
    if raw.startswith('by jumper'):
        m = re.fullmatch(r'by jumper: (.+)', raw)
        try:
            vals = [qty(s, 'V') for s in items(m.group(1))] if m else []
        except ValueError:
            vals = []
        if len(vals) < 2 or len(set(vals)) != len(vals):
            raise ValueError('write every voltage the jumper can choose, like "by jumper: 3.3 V, 5 V, 12 V"')
        return None, vals
    return qty(raw, 'V'), None


def pin(raw):
    """'pin 78, push-pull, on high' -> dict(pin, mode, word, level, extra)"""
    parts = items(raw)
    m = re.fullmatch(r'pin (\d+)|P([1-9A-D])\.([0-7])', parts[0])
    if not m and re.match(r'(pin \d+|P[1-9A-D]\.[0-7]) \S', parts[0]):
        raise ValueError('put a comma between the parts, like "pin 78, push-pull, on high"')
    if not m:
        raise ValueError('a pin starts with its number on the chip ("pin 78") or its port name ("P6.2": port 1 to 9 '
                         'or A to D, a point, bit 0 to 7)')
    out = {'pin': parts[0], 'mode': None, 'word': None, 'level': None, 'extra': []}
    for p in parts[1:]:
        if p in MODES:
            out['mode'] = p
        elif re.fullmatch(r'(on|show|protect|mute) (high|low)', p):
            out['word'], out['level'] = p.split()
        elif p in ('released', 'reversed', 'low', 'high') or re.fullmatch(r'pwm \d', p) or p in ('red', 'green', 'blue', 'white', 'amber') \
                or re.fullmatch(r'with option [a-z0-9-]+', p):
            out['extra'].append(p)
        else:
            raise ValueError('"%s" is not understood; a pin line reads like "pin 78, push-pull, on high" (the words: '
                             'hw/README.md, "A pin line")' % p)
    return out


EXAMPLE = {'V': '3.3 V', 'ms': '50 ms', 'MHz': '14.318 MHz', 'Hz': '60 Hz', 'Gb/s': '2.7 Gb/s', 'in': '9.7 in',
           'bit': '8 bit', 'mV': '800 mV', 'dB': '0 dB'}

# ---- what each file may hold: hw/schema.conf -----------------------------------------------------------------

SCHEMA_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'hw', 'schema.conf')
LANES = ('1', '2', '4')
# a kind of the schema that stands alone, and the kinds with something after the word
PLAIN = ('text', 'short name', 'whole number', 'yes or no', 'number of lanes', 'order of lanes', 'lane speeds', 'panel id', 'panel ids',
         'flash size and id', 'flash status', 'flash place', 'flash place or none', 'reading of a buttons pin', 'supply for a panel',
         'output for a backlight', 'range', 'two numbers')
LISTS = ('chip', 'connector', 'key set')        # "name of a chip": the lists stand in hw/chips, hw/connectors.conf and spec/keys/keysets.tsv
PINS = {'pin of a switch': 'switch', 'pin that shows': 'show', 'pin that protects': 'protect', 'pin that mutes': 'mute', 'pin of a led': 'led',
        'pin that is read': 'input', 'pin of buttons': 'analog', 'pin that dims': 'pwm', 'pin of a shared wire': 'wire', 'pin that is held': 'held'}
NEEDS = {'needs a lowest value': (True, False), 'needs a highest value': (False, True), 'needs both ends': (True, True)}
FLAGS = {'may be left out': 'optional', 'may be not known': 'unknown', 'may be open': 'open', 'must be known': 'must'}
WHOLE_PART, ANY = 'this part', 'any name'
# word = the kind, arg = its unit or its choices, bounds = (lowest, highest, unit), needs = (lowest, highest): the ends an image needs
Line = collections.namedtuple('Line', 'word arg bounds needs optional unknown open must')
Part = collections.namedtuple('Part', 'lines optional')
_schema = {}


def _line(text):
    """one value of the schema -> Line; ValueError with what is wrong"""
    first, *more = [s.strip() for s in text.split(';')]
    word, arg = first, ''
    if first.startswith('one of: '):
        word, arg = 'one of', tuple(items(first[8:]))
    elif first.startswith(('number ', 'range ', 'two numbers ')) and first not in PLAIN:
        word, arg = first.rsplit(' ', 1)
    elif first.startswith('name of a '):
        word, arg = 'name of', first[10:]
        if arg not in LISTS:
            raise ValueError('there is no list of names "%s"' % arg)
    elif first not in PLAIN and first not in PINS:
        raise ValueError('"%s" is no kind of value' % first)
    bounds, needs, flags = None, (False, False), dict.fromkeys(FLAGS.values(), False)
    for s in more:
        m = re.fullmatch(r'(\d+(?:\.\d+)?) \.\. (\d+(?:\.\d+)?)(?: (\S+))?', s)
        if m:
            bounds = float(m.group(1)), float(m.group(2)), m.group(3) or arg
        elif s in NEEDS and word == 'range':
            needs = NEEDS[s]
        elif s in FLAGS:
            flags[FLAGS[s]] = True
        else:
            raise ValueError('"%s" is not understood' % s)
    return Line(word, arg, bounds, needs, **flags)


def schema(kind):
    """{part: Part} of one kind of file, read once: user (silma.conf, whose only part is ''), panel, board, chip, tested, connectors.
    A part [option NAME] has the name "option *"; a line "any name" the name "*"; the N of "hold N" stays"""
    if not _schema:
        shown, made = 'hw/schema.conf', {}
        c = read(SCHEMA_FILE, 'schema', shown)
        for sec, keys in c.sections.items():
            of, _, part = ('user', '', '') if sec == 'silma.conf' else sec.partition(' : ')
            lines, optional = collections.OrderedDict(), False
            for key, v in keys.items():
                if key == WHOLE_PART and v.raw == 'may be left out':
                    optional = True
                    continue
                try:
                    lines['*' if key == ANY else key] = _line(v.raw)
                except ValueError as e:
                    raise ConfError(shown, v.line, '%s = %s: %s' % (key, v.raw, e)) from None
            made.setdefault(of, collections.OrderedDict())[re.sub(r' NAME$', ' *', part)] = Part(lines, optional)
        _schema.update(made)
    return _schema[kind]


def part_of(kind, section):
    """(name in the schema, Part) of a part of a file, (None, None) when there is no such part"""
    parts = schema(kind)
    if section in parts and not section.endswith('*'):
        return section, parts[section]
    for base in parts:
        if base.endswith(' *') and section.startswith(base[:-1]) and len(section) > len(base) - 1:
            return base, parts[base]
    return None, None


def line_of(kind, section, key):
    """the Line of the schema for a line of a file; None when there is none"""
    _, part = part_of(kind, section)
    if part is None:
        return None
    return part.lines.get(key) or part.lines.get(re.sub(r' \d+$', ' N', key)) or part.lines.get('*')


def pin_uses():
    """the uses of a pin that have one name each, in the order of the schema"""
    return [k for k in schema('board')['pins'].lines if not k.endswith(' N')]


def half(kind, section, key, raw):
    """the end that a range lacks and an image needs, as a text for a person; None when nothing is missing"""
    line = line_of(kind, section, key)
    if line is None or line.word != 'range' or raw is None or raw in UNKNOWN:
        return None
    lo, hi = rng(raw, line.arg)
    lacks = 'lowest' if line.needs[0] and lo is None else 'highest' if line.needs[1] and hi is None else None
    if lacks is None:
        return None
    how = '' if line.needs == (True, True) else '"from A" or ' if lacks == 'lowest' else '"up to B" or '
    return 'an image needs a %s value too: %s"A .. B"' % (lacks, how)


def check_bounds(line, raw):
    """raise ValueError when a well-formed value is outside the plain bounds of its line"""
    if line.bounds:
        lo, hi, unit = line.bounds
        if any(not lo <= float(x) <= hi for x in re.findall(r'\d+(?:\.\d+)?', raw)):
            raise ValueError('expected a value from %g to %g %s; is a digit or a point missing?' % (lo, hi, unit))


def _check_value(line, raw):
    """raise ValueError with a hint when `raw` is no value of its line in the schema"""
    kind = line.word
    if kind in ('text', 'name of'):         # a name: fit.py looks it up in its list
        return
    if kind == 'short name':
        if not re.fullmatch(r'[a-z0-9][a-z0-9_]*', raw):
            raise ValueError('a name is small letters, digits and _ (the file name without .conf)')
    elif kind in ('whole number', 'number of lanes'):
        if not re.fullmatch(r'\d+', raw):
            raise ValueError('write a whole number')
        if kind == 'number of lanes' and raw not in LANES:
            raise ValueError('a display link has 1, 2 or 4 lanes')
    elif kind == 'yes or no':
        if raw not in ('yes', 'no'):
            raise ValueError('write yes or no')
    elif kind == 'flash size and id':
        if not re.fullmatch(r'\d+ MB, id [0-9A-F]{2}( [0-9A-F]{2}){2}', raw, re.I):
            raise ValueError('write the size and the three bytes of its id, like "1 MB, id 5E 60 14"')
    elif kind == 'flash status':
        if not re.fullmatch(r'[0-9A-F]{2} [0-9A-F]{2}', raw, re.I):
            raise ValueError('write the two status bytes of the flash, like "FC 18"')
    elif kind in ('flash place', 'flash place or none'):
        if not (raw == 'none' and kind == 'flash place or none'):
            place(raw)
    elif kind == 'reading of a buttons pin':
        reading(raw)
    elif kind == 'supply for a panel':
        bsupply(raw)
    elif kind == 'output for a backlight':
        if raw not in ('none', 'led strings') and not re.fullmatch(r'supply \d+(\.\d+)? ?V', raw):
            raise ValueError('write "none", "led strings" (the board drives bare LEDs) or "supply 12 V" '
                             '(the board feeds a panel that has its own driver)')
    elif kind == 'one of':
        if raw not in line.arg:
            if raw.lower() in line.arg:
                raise ValueError('write it in small letters: ' + raw.lower())
            raise ValueError('write one of: ' + ', '.join(line.arg))
    elif kind == 'number':
        v = qty(raw, line.arg)
        for unit, levels in (('mV', DRIVES), ('dB', PREEMPH)):
            if line.arg == unit and v not in levels:
                raise ValueError('write one of the standard levels: %s' % ', '.join('%g %s' % (x, unit) for x in levels))
    elif kind == 'range':
        rng(raw, line.arg)
    elif kind == 'two numbers':
        pair(raw, line.arg)
    elif kind == 'lane speeds':
        for s in items(raw):
            if qty(s, 'Gb/s') not in SPEEDS:
                raise ValueError('lane speeds are 1.62 Gb/s, 2.7 Gb/s or 5.4 Gb/s, with commas between them')
    elif kind == 'order of lanes':
        if sorted(raw.split()) != [str(i) for i in range(len(raw.split()))]:
            raise ValueError('write each lane number once, for example "0 1 2 3"')
    elif kind in ('panel id', 'panel ids'):
        for s in items(raw) if kind == 'panel ids' else [raw]:
            if not re.fullmatch(r'[A-Z]{3} [0-9A-F]{4}', s):
                raise ValueError('an id is three capital letters and four hex digits, like "APP C116"')
    else:
        _check_pin(PINS[kind], raw)


def _check_pin(want, raw):
    p = pin(raw)
    if want == 'held':
        words = [e for e in p['extra'] if e in ('released', 'low', 'high')]
        if p['mode'] not in ('push-pull', 'open drain') or len(words) != 1 or (words[0] == 'released' and p['mode'] != 'open drain'):
            raise ValueError('a held pin reads "pin 38, open drain, released" or "pin 23, push-pull, low": the '
                             'state the factory firmware keeps it in all the time')
    elif want in ('switch', 'show', 'protect', 'mute', 'led'):
        word = {'switch': 'on', 'led': 'on'}.get(want, want)
        if p['mode'] not in ('push-pull', 'open drain') or p['word'] != word:
            raise ValueError('this pin needs "push-pull" or "open drain" and "%s high" or "%s low"' % (word, word))
    elif want in ('input', 'analog') and p['mode'] != want:
        raise ValueError('this pin reads "pin N, %s"' % want)
    elif want == 'pwm' and (p['mode'] not in ('push-pull', 'open drain') or not any(e.startswith('pwm ') for e in p['extra'])):
        raise ValueError('a dimming pin reads "P6.5, push-pull, pwm 5" or "pin 80, open drain, pwm 0"')
    elif want == 'wire' and p['mode'] != 'open drain':
        raise ValueError('the cec line reads "pin N, open drain": it is never driven high')


def problems(conf):
    """every mistake of the file as (line, message); empty = the file is well formed"""
    out = []
    parts = schema(conf.kind)
    # only a board that claims to work must hold every fact; a board in work may leave any of them open
    started = conf.kind == 'board' and conf.get('board', 'status') != 'works'
    # a panel file that was just started may leave open what its data sheet does not say; no image is made from it then
    pstarted = conf.kind == 'panel' and conf.get('panel', 'status') == 'new'
    seen = set()
    for sec, keys in conf.sections.items():
        base, part = part_of(conf.kind, sec)
        if part is None:
            close = difflib.get_close_matches(sec.lower(), [b for b in parts if not b.endswith('*')], 1)
            out.append((min((v.line for v in keys.values()), default=1) - 1 or 1,
                        'there is no part [%s] in a %s file%s' %
                        (sec, conf.kind, '. Did you mean [%s]?' % close[0] if close else '')))
            continue
        seen.add(base)
        for key, v in keys.items():
            line = line_of(conf.kind, sec, key)
            if line is None and (conf.kind, base) == ('board', 'pins'):
                uses = pin_uses()
                close = difflib.get_close_matches(key.lower(), uses, 1)
                out.append((v.line, '"%s" is not a use the firmware knows for a pin.%s All uses: %s, hold N, with picture N' % (
                    key, ' Did you mean "%s"?' % close[0] if close else '', ', '.join(sorted(uses)))))
                continue
            if line is None:
                close = difflib.get_close_matches(key.lower(), list(part.lines), 1)
                out.append((v.line, '"%s" is not a line of %s%s' % (
                    key, '[%s]' % sec if sec else 'this file', '. Did you mean "%s"?' % close[0] if close else '')))
                continue
            if v.raw in UNKNOWN:
                if not (line.unknown or (started and not line.must) or (pstarted and line.open)):
                    out.append((v.line, '"%s" must have a value here ("%s" is not allowed for it%s)' % (
                        key, v.raw, ' in a board with status = works' if conf.kind == 'board' else '')))
                continue
            try:
                _check_value(line, v.raw)
                check_bounds(line, v.raw)
                end = half(conf.kind, sec, key, v.raw)
                if end and not (pstarted and line.open):
                    raise ValueError(end)
            except ValueError as e:
                out.append((v.line, '%s = %s: %s' % (key, v.raw, e)))
        for key, line in part.lines.items():
            if key != '*' and not line.optional and key not in keys:
                out.append((0, 'the line "%s" is missing%s' % (key, ' in [%s]' % sec if sec else '')))
    for base, part in parts.items():
        if not part.optional and base not in seen:
            out.append((0, 'the part [%s] is missing' % base))
    return out
