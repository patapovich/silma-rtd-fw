# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""conf.py: read and check one Silma file of values.

A file is lines of `key = value`, grouped under `[section]` lines. Text after a `#` is a note for people.
There is nothing else: no include, no variable, no formula, no condition (hw/README.md). What a key may hold is
the table SCHEMA below, so every mistake gets a message with the file, the line and what was expected.
"""
import collections
import difflib
import os
import re

UNKNOWN = ('not known', 'not measured', 'not read yet', 'not recorded')
SPEEDS = (1.62, 2.7, 5.4)                  # eDP lane speeds, Gb/s
DRIVES = (400, 600, 800, 1200)              # mV, standard levels 0..3
PREEMPH = (0, 3.5, 6, 9.5)                  # dB, standard levels 0..3
# what a pin may be used for; the firmware knows the safe state of every role
ROLES = {
    'panel supply': 'switch', 'backlight enable': 'switch', 'usb-c power out': 'switch',
    'display supply': 'switch', 'hdmi hot plug': 'show', 'flash write protect': 'protect',
    'amplifier mute': 'mute', 'led 1': 'led', 'led 2': 'led', 'hdmi 5 V detect': 'input',
    'buttons': 'analog', 'buttons 2': 'analog', 'backlight dimming': 'pwm', 'cec line': 'wire',
}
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
        m = re.fullmatch(r'\[([a-z0-9 ._-]+)\]', text)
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

# ---- what each file may hold ---------------------------------------------------------------------------------
# type: text | name | int | yesno | one of a|b | qty UNIT | range UNIT | pair [UNIT] | speeds | pin | id | ids | lanes | place
# flags after the type: ? = may be left out, ~ = may say "not known"
SCHEMA = {
    'user': {'': {
        'board': 'text', 'panel': 'text', 'rotation': 'one of 0|90|180|270 ?', 'usb-c': 'yesno ?',
        'untested': 'yesno ?', 'accept panel id': 'id ?', 'panel supply': 'qty V ?', '*option': 'text ?'}},
    'panel': {
        'panel': {'name': 'text', 'label': 'text', 'status': 'one of works|test images only|new',
                  'size': 'qty in', 'active area': 'pair mm ~', 'resolution': 'pair', 'colour depth': 'qty bit'},
        'connection': {'kind': 'one of edp|lvds', 'connector': 'text ~', 'lanes': 'int',
                       'lane speeds': 'speeds ~', 'use lane speed': 'qty Gb/s ~', 'spread': 'one of off|on',
                       'stream timing ignored': 'yesno', 'supply': 'qty V ~'},
        'backlight': {'kind': 'one of led strings|own driver ~', 'strings': 'pair mA ? ~',
                      'supply': 'range V ? ~'},
        'timing': {'pixel clock': 'qty MHz', 'refresh': 'qty Hz', 'h total': 'int', 'h sync': 'int',
                   'h back porch': 'int', 'v total': 'int', 'v sync': 'int', 'v back porch': 'int'},
        'power': {'supply on to link start': 'qty ms', 'wait for panel ready': 'qty ms',
                  'panel ready to link training': 'qty ms', 'picture to backlight': 'qty ms',
                  'backlight off to picture off': 'qty ms', 'picture off to supply off': 'qty ms',
                  'supply off to supply on': 'qty ms'},
        'limits': {'pixel clock': 'range MHz', 'vertical blank': 'range us', 'refresh': 'range Hz',
                   'h total': 'range', 'v total': 'range', 'v total in a window': 'range',
                   'v front porch': 'range', 'variable refresh blank': 'range us ?'},
        'seen working ?': {'pixel clock': 'range MHz ?', 'line rate': 'range kHz ?', 'vertical blank': 'range us ?',
                           'refresh': 'range Hz ?', 'h total': 'range ?'},
        'limits preferred ?': {'pixel clock': 'range MHz ?', 'line rate': 'range kHz ?', 'vertical blank': 'range us ?',
                               'refresh': 'range Hz ?', 'h total': 'range ?'},
        'limits experimental ?': {'pixel clock': 'range MHz ?', 'vertical blank': 'range us ?',
                                  'refresh': 'range Hz ?', 'h total': 'range ?'},
        'reports': {'ids': 'ids ~'}},
    'board': {
        'board': {'name': 'text', 'printed': 'text ~', 'chip': 'text',
                  'status': 'one of works|test images only|new', 'crystal': 'qty MHz', 'flash': 'flash',
                  'buttons': 'text ~', 'audio': 'one of dac|dout|none',
                  'interrupt lines': 'one of quiet|held low ?', 'infrared': 'one of none|not fitted|fitted ?'},
        'inputs': {'hdmi': 'one of works|in test|test images only|new ?',
                   'usb-c': 'one of works|in test|test images only|new ?',
                   'vga': 'one of works|in test|test images only|new ?',
                   'displayport': 'one of works|in test|test images only|new ?'},
        'vga ?': {'syncs': 'one of separate|on green|composite', 'timing list': 'one of chip|own memory|none'},
        'hdmi': {'receiver port': 'int', 'ddc channel': 'one of 0|1|2|3 ? ~', 'swap blue-red': 'yesno', 'swap polarity': 'yesno'},
        'panel port': {'kind': 'one of edp', 'connector': 'text ~', 'lanes': 'int', 'lane speed': 'qty Gb/s',
                       'lane order': 'lanes', 'lane polarity': 'one of normal|swapped', 'drive': 'qty mV ~',
                       'pre-emphasis': 'qty dB ~', 'supply': 'bsupply ~', 'backlight': 'blout ~'},
        'adapter * ?': {'name': 'text', 'backlight': 'text', 'backlight switch': 'text ?'},
        'option * ?': {'question': 'text', 'choices': 'text', 'default': 'text', '*': 'text ?'},
        'pins': {'*role': 'pin ?'},
        'backlight dimming ?': {'frequency': 'qty Hz ~', 'shortest pulse': 'qty us ~'},
        'button readings ?': {'*': 'reading ?'},
        'sound ?': {'outputs': 'text ~', 'amplifier': 'one of none|always muted|released to play'},
        'protected flash': {'keys of the board': 'place or none ~', '*': 'place ? ~'}},
    'chip': {
        'chip': {'name': 'text', 'family': 'name', 'status': 'one of works|test images only'},
        'display': {'output': 'one of edp', 'lanes': 'int', 'lane speeds': 'speeds',
                    'display clock': 'range MHz'}},
    'tested': {'tested': {'*': 'text ?'}},
    'connectors': {'connectors': {'*': 'text ?'}, 'contacts * ?': {'*': 'text ?'}},
}

# lines of a panel file with status = new that may say "not known" (with every line of [power] and [limits])
PANEL_OPEN = (('connection', 'spread'), ('connection', 'stream timing ignored'), ('timing', 'h sync'),
              ('timing', 'h back porch'), ('timing', 'v sync'), ('timing', 'v back porch'))

# plain bounds: a value outside them is a typing mistake, whatever the hardware
LANES = ('1', '2', '4')
BOUNDS = {
    ('panel', 'connection', 'lanes'): 'lanes', ('board', 'panel port', 'lanes'): 'lanes',
    ('chip', 'display', 'lanes'): 'lanes',
    ('panel', 'connection', 'supply'): (1, 20, 'V'), ('board', 'panel port', 'supply'): (1, 20, 'V'),
    ('panel', 'backlight', 'supply'): (1, 60, 'V'),
    ('panel', 'panel', 'size'): (1, 100, 'in'), ('panel', 'panel', 'colour depth'): (6, 10, 'bit'),
    ('panel', 'timing', 'refresh'): (10, 240, 'Hz'),
    ('board', 'backlight dimming', 'frequency'): (50, 50000, 'Hz'),
    ('board', 'backlight dimming', 'shortest pulse'): (0.1, 20000, 'us'),
}


def check_bounds(kind, section, key, raw):
    """raise ValueError when a well-formed value is outside the plain bounds of its line"""
    b = BOUNDS.get((kind, section, key))
    if b is None or raw in UNKNOWN:
        return
    if b == 'lanes':
        if raw not in LANES:
            raise ValueError('a display link has 1, 2 or 4 lanes')
        return
    lo, hi, unit = b
    nums = [float(x) for x in re.findall(r'\d+(?:\.\d+)?', raw)]
    if any(not lo <= x <= hi for x in nums):
        raise ValueError('expected a value from %g to %g %s; is a digit or a point missing?' % (lo, hi, unit))


def _spec(s):
    flags = [w for w in s.split() if w in ('?', '~')]
    return s.replace(' ?', '').replace(' ~', '').strip(), '?' in flags, '~' in flags


def _check_value(kind, raw, role=None):
    """raise ValueError with a hint when `raw` is no value of the type `kind`"""
    if kind == 'text':
        return
    if kind == 'name':
        if not re.fullmatch(r'[a-z0-9][a-z0-9_]*', raw):
            raise ValueError('a name is small letters, digits and _ (the file name without .conf)')
    elif kind == 'int':
        if not re.fullmatch(r'\d+', raw):
            raise ValueError('write a whole number')
    elif kind == 'yesno':
        if raw not in ('yes', 'no'):
            raise ValueError('write yes or no')
    elif kind == 'flash':
        if not re.fullmatch(r'\d+ MB, id [0-9A-F]{2}( [0-9A-F]{2}){2}', raw, re.I):
            raise ValueError('write the size and the three bytes of its id, like "1 MB, id 5E 60 14"')
    elif kind.startswith('place'):
        if not (raw == 'none' and kind == 'place or none'):
            place(raw)
    elif kind == 'reading':
        m = re.fullmatch(r'(buttons(?: 2)?), (.+)', raw)
        if not m:
            raise ValueError('write the pin line it was read on and what the chip read (0 to 255), like "buttons, 8 .. 28"')
        lo, hi = rng(m.group(2), '')
        if not (0 <= (lo or 0) <= 255 and 0 <= (255 if hi is None else hi) <= 255):
            raise ValueError('the chip reads 0 to 255')
    elif kind == 'bsupply':
        bsupply(raw)
    elif kind == 'blout':
        if raw not in ('none', 'led strings') and not re.fullmatch(r'supply \d+(\.\d+)? ?V', raw):
            raise ValueError('write "none", "led strings" (the board drives bare LEDs) or "supply 12 V" '
                             '(the board feeds a panel that has its own driver)')
    elif kind.startswith('one of '):
        choices = kind[7:].split('|')
        if raw not in choices:
            if raw.lower() in choices:
                raise ValueError('write it in small letters: ' + raw.lower())
            raise ValueError('write one of: ' + ', '.join(choices))
    elif kind.startswith('qty '):
        v = qty(raw, kind[4:])
        for unit, levels in (('mV', DRIVES), ('dB', PREEMPH)):
            if kind[4:] == unit and v not in levels:
                raise ValueError('write one of the standard levels: %s' % ', '.join('%g %s' % (x, unit) for x in levels))
    elif kind.startswith('range'):
        rng(raw, kind[6:])
    elif kind.startswith('pair'):
        pair(raw, kind[5:])
    elif kind == 'speeds':
        for s in items(raw):
            if qty(s, 'Gb/s') not in SPEEDS:
                raise ValueError('lane speeds are 1.62 Gb/s, 2.7 Gb/s or 5.4 Gb/s, with commas between them')
    elif kind == 'lanes':
        if sorted(raw.split()) != [str(i) for i in range(len(raw.split()))]:
            raise ValueError('write each lane number once, for example "0 1 2 3"')
    elif kind in ('id', 'ids'):
        for s in items(raw) if kind == 'ids' else [raw]:
            if not re.fullmatch(r'[A-Z]{3} [0-9A-F]{4}', s):
                raise ValueError('an id is three capital letters and four hex digits, like "APP C116"')
    elif kind == 'pin':
        p = pin(raw)
        want = ROLES.get(role)
        if role.startswith('with picture '):
            want = 'switch'
        if role.startswith('hold '):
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
        elif want == 'pwm' and not any(e.startswith('pwm ') for e in p['extra']):
            raise ValueError('a dimming pin reads "P6.5, pwm 5"')
        elif want == 'wire' and p['mode'] != 'open drain':
            raise ValueError('the cec line reads "pin N, open drain": it is never driven high')


def problems(conf):
    """every mistake of the file as (line, message); empty = the file is well formed"""
    out = []
    schema = SCHEMA[conf.kind]
    # only a board that claims to work must hold every fact; a board in work may leave any of them open
    started = conf.kind == 'board' and conf.get('board', 'status') != 'works'
    # a panel file that was just started may leave open what its data sheet does not say; no image is made from it then
    pstarted = conf.kind == 'panel' and conf.get('panel', 'status') == 'new'
    names = {}
    for sname in schema:
        base, opt, _ = _spec(sname)
        names[base] = (schema[sname], opt)
    seen = set()
    for sec, keys in conf.sections.items():
        entry = names.get(sec)
        if entry is None:
            for base in names:
                if base.endswith(' *') and sec.startswith(base[:-1]) and len(sec) > len(base) - 1:
                    entry, base_used = names[base], base
                    break
        else:
            base_used = sec
        if entry is None:
            close = difflib.get_close_matches(sec.lower(), [b for b in names if not b.endswith('*')], 1)
            out.append((min((v.line for v in keys.values()), default=1) - 1 or 1,
                        'there is no part [%s] in a %s file%s' %
                        (sec, conf.kind, '. Did you mean [%s]?' % close[0] if close else '')))
            continue
        seen.add(base_used)
        spec, _ = entry
        for key, v in keys.items():
            kind = spec.get(key)
            role = None
            if kind is None and '*role' in spec:
                if key in ROLES or re.fullmatch(r'(hold|with picture) \d+', key):
                    kind, role = spec['*role'], key
                else:
                    close = difflib.get_close_matches(key.lower(), list(ROLES), 1)
                    out.append((v.line, '"%s" is not a use the firmware knows for a pin.%s All uses: %s, hold N, with picture N' % (
                        key, ' Did you mean "%s"?' % close[0] if close else '', ', '.join(sorted(ROLES)))))
                    continue
            if kind is None:
                kind = spec.get('*') or spec.get('*option')
            if kind is None:
                close = difflib.get_close_matches(key.lower(), list(spec), 1)
                out.append((v.line, '"%s" is not a line of %s%s' % (
                    key, '[%s]' % sec if sec else 'this file', '. Did you mean "%s"?' % close[0] if close else '')))
                continue
            kind, _, may_unknown = _spec(kind)
            if started and (sec, key) not in (('board', 'name'), ('board', 'chip'), ('board', 'status'), ('panel port', 'kind')):
                may_unknown = True      # a board file that was just started may leave every fact open
            if pstarted and (sec in ('power', 'limits') or (sec, key) in PANEL_OPEN):
                may_unknown = True
            if v.raw in UNKNOWN:
                if not may_unknown:
                    out.append((v.line, '"%s" must have a value here ("%s" is not allowed for it%s)' % (
                        key, v.raw, ' in a board with status = works' if conf.kind == 'board' else '')))
                continue
            try:
                _check_value(kind, v.raw, role)
                check_bounds(conf.kind, sec, key, v.raw)
            except ValueError as e:
                out.append((v.line, '%s = %s: %s' % (key, v.raw, e)))
        for key, kind in spec.items():
            if not key.startswith('*') and '?' not in kind.split() and key not in keys:
                out.append((0, 'the line "%s" is missing%s' % (key, ' in [%s]' % sec if sec else '')))
    for base, (spec, opt) in names.items():
        if not opt and base not in seen and not base.endswith('*'):
            out.append((0, 'the part [%s] is missing' % base))
    return out
