#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""silma_calib.py - store a colour calibration in the monitor over DDC/CI (spec/ddcci/README.md "Calibration table").

  measure                   set the monitor up for a measurement: native colours, nothing in the way of the panel
  points FILE.cal           no monitor: print the 256 points a file gives, with the warnings an upload would print
  upload FILE.cal           send the points, read every one back, send lost ones again, commit; the monitor then shows and keeps the
                            table (colour preset "user 2"). --no-commit stops before the commit: the old table stays
  compare FILE.cal          read the monitor's table back and compare it with the file

With --primaries the table gets a colour matrix: sRGB colours are then right on a panel whose own primaries differ. The six numbers
are the measured CIE 1931 x and y of full red, green and blue; the white that FILE.cal makes is D65, or --white. Greys stay as the
curves make them. FILE.cal then has to be made for the sRGB tone curve (dispcal -gs).

FILE.cal is a display calibration as ArgyllCMS dispcal writes it (CGATS text). Do not also load it into the graphics card: the
curves would act twice. `measure` changes live values only: the monitor's own settings are back after its next power-on.

The bus: /dev/i2c-N of the HDMI (or DP AUX) DDC; find it with `ddcutil detect` (address 0x37 answers).

usage: silma_calib.py [--bus N] measure | points FILE | upload FILE [--no-commit] | compare FILE
       points, upload, compare: [--primaries XR,YR,XG,YG,XB,YB [--white X,Y]]
"""
import argparse
import math
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fwupd_proto as U  # noqa: E402
import silma_update as S  # noqa: E402

POINTS, FULL = 256, 0xFFFF
# the rows of the matrix are the points after the last: signed values, ONE = 1.0; the monitor holds a coefficient less the identity
ROWS, ONE, COEF_MIN, COEF_MAX = 3, 2048, -2048, 2047
# CIE 1931 x, y of the sRGB primaries and of its white
SRGB, D65 = (0.640, 0.330, 0.300, 0.600, 0.150, 0.060), (0.3127, 0.3290)
VCP_CONTRAST, VCP_PRESET, VCP_GAMMA, VCP_LUT_SIZE, VCP_LUT_POINT = 0x12, 0x14, 0x72, 0x73, 0x74
VCP_SATURATION, VCP_HUE = 0x8A, 0x90
PRESET_NATIVE, PRESET_TABLE = 0x02, 0x0C
# what the picture must be for a measurement: (code, value to set, value that Get answers then, name)
MEASURE = ((VCP_PRESET, PRESET_NATIVE, PRESET_NATIVE, 'colour preset'), (VCP_CONTRAST, 50, 50, 'contrast'),
           (VCP_GAMMA, 0x0005, 0x0005, 'gamma'), (VCP_SATURATION, 50, 50, 'saturation'), (VCP_HUE, 50, 50, 'hue'))
# the monitor stands still while it erases a sector after point 0 (up to 0.3 s): the README asks for 1 s
ERASE_S = 1.0
# the commit reads the whole table (0.2 s), then the preset is saved
COMMIT_S = 1.0
# the monitor answers 0x37 in windows (README "Share"), and not at all in a flash stall: tries of 10 ms
RETRIES = 200
# from a request to its reply (DDC/CI: 40 ms for a Get)
REPLY_S = 0.04
# rounds of read-back and sending again, and whole uploads, before giving up
ROUNDS, UPLOADS = 5, 2
# readings of a point that looks wrong
LOOKS = 4


class CalError(Exception):
    pass


# ------------------------------------------------------------------ the file
def words(line):
    """the words of a CGATS line, a quoted text as one word, the comment dropped"""
    out, i = [], 0
    while i < len(line):
        if line[i] in ' \t\r':
            i += 1
        elif line[i] == '#':
            break
        elif line[i] == '"':
            j = line.find('"', i + 1)
            if j < 0:
                raise CalError('a text without its end quote: %s' % line.strip()[:60])
            out.append(line[i + 1:j])
            i = j + 1
        else:
            j = i
            while j < len(line) and line[j] not in ' \t\r':
                j += 1
            out.append(line[i:j])
            i = j
    return out


def number(w):
    try:
        v = float(w)
    except ValueError:
        v = math.nan
    if not -1e-6 <= v <= 1 + 1e-6:
        raise CalError('"%s" is not a value from 0 to 1' % w[:20])
    return min(1.0, max(0.0, v))


def parse_cal(text):
    """rows (input, R, G, B), each 0 .. 1, of the first table of a .cal file; a later table is for the tools of the maker"""
    lines = [w for w in map(words, text.split('\n')) if w]
    if not lines or lines[0][0] != 'CAL':
        raise CalError('not a calibration file (its first word is not CAL)')
    key, fields, rows, part = {}, [], [], None
    for w in lines[1:]:
        if w[0] in ('BEGIN_DATA_FORMAT', 'BEGIN_DATA'):
            part = w[0]
        elif w[0] == 'END_DATA_FORMAT':
            part = None
        elif w[0] == 'END_DATA':
            part = 'end'
            break
        elif part == 'BEGIN_DATA_FORMAT':
            fields += w
        elif part == 'BEGIN_DATA':
            rows += w
        elif len(w) > 1:
            key[w[0]] = w[1]
    if part != 'end':
        raise CalError('the file ends inside its table')
    if key.get('DEVICE_CLASS') != 'DISPLAY' or key.get('COLOR_REP') != 'RGB':
        raise CalError('not a calibration of an RGB display')
    want = ['RGB_I', 'RGB_R', 'RGB_G', 'RGB_B']
    if any(fields.count(f) != 1 for f in want):
        raise CalError('the table has no RGB_I, RGB_R, RGB_G, RGB_B')
    n, at = len(fields), [fields.index(f) for f in want]
    sets = len(rows) // n
    if len(rows) % n or str(sets) != key.get('NUMBER_OF_SETS', str(sets)):
        raise CalError('the table is not whole: %d values, %s sets of %d named' % (len(rows), key.get('NUMBER_OF_SETS'), n))
    tab = [tuple(number(rows[r * n + a]) for a in at) for r in range(sets)]
    if sets < 2 or tab[0][0] > 1e-4 or tab[-1][0] < 1 - 1e-4 or any(b[0] <= a[0] for a, b in zip(tab, tab[1:])):
        raise CalError('the inputs do not run from 0 to 1')
    return tab


def points(tab):
    """the 256 points (R, G, B) of 16 bits: the curves at i / 255, straight lines between the rows of the file"""
    out, k = [], 0
    for i in range(POINTS):
        x = min(max(i / (POINTS - 1), tab[0][0]), tab[-1][0])
        while k < len(tab) - 2 and tab[k + 1][0] < x:
            k += 1
        a, b = tab[k], tab[k + 1]
        f = (x - a[0]) / (b[0] - a[0])
        out.append(tuple(int((p + (q - p) * f) * FULL + 0.5) for p, q in zip(a[1:], b[1:])))
    return out


# ------------------------------------------------------------------ the matrix
def solve(m, v):
    """x with m x = v, 3 x 3 (Cramer)"""
    def det(a):
        return (a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0])
                + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]))
    d = det(m)
    if abs(d) < 1e-6:
        raise CalError('the primaries lie on one line')
    return [det([[v[r] if c == k else m[r][c] for c in range(3)] for r in range(3)]) / d for k in range(3)]


def rgb_to_xyz(prim, white):
    """columns: X, Y, Z of each primary, so that all three at 1 make the white at Y = 1"""
    xyz = [(x / y, 1.0, (1 - x - y) / y) for x, y in (prim[0:2], prim[2:4], prim[4:6], white)]
    m = [[xyz[c][r] for c in range(3)] for r in range(3)]
    k = solve(m, xyz[3])
    if min(k) <= 0:
        raise CalError('the white is not inside the primaries')
    return [[m[r][c] * k[c] for c in range(3)] for r in range(3)]


def rows(prim, white=D65):
    """the matrix from linear sRGB to the panel, as three points: each row sums to ONE, so greys stay"""
    panel, srgb = rgb_to_xyz(prim, white), rgb_to_xyz(SRGB, white)
    cols = [solve(panel, [srgb[r][c] for r in range(3)]) for c in range(3)]
    out = []
    for r in range(ROWS):
        v = [math.floor(cols[c][r] * ONE + 0.5) for c in range(3)]
        v[r] = ONE - sum(v[c] for c in range(3) if c != r)
        if any(not COEF_MIN <= v[c] - (ONE if c == r else 0) <= COEF_MAX for c in range(3)):
            raise CalError('the panel is too far from sRGB for the matrix of the monitor: are the primaries right?')
        out.append(tuple(x & 0xFFFF for x in v))
    return out


def chromaticities(text, n):
    try:
        v = tuple(float(w) for w in text.split(','))
    except ValueError:
        v = ()
    if len(v) != n or any(not (0 < x < 1 and 0 < y and x + y <= 1) for x, y in zip(v[0::2], v[1::2])):
        raise CalError('"%s" is not %d CIE x and y values' % (text[:60], n))
    return v


def warnings(pts):
    out = []
    for c, name in enumerate(('red', 'green', 'blue')):
        v = [p[c] for p in pts[:POINTS]]
        down = [i for i in range(1, POINTS) if v[i] < v[i - 1]]
        if down:
            out.append('%s falls at %d of the points (first: point %d)' % (name, len(down), down[0]))
        if v[0]:
            out.append('%s of black is %.1f of 255, not 0: black gets lighter (dispcal -k0 -b keeps it at 0)' % (name, v[0] / 257))
    if max(max(p) for p in pts[:POINTS]) < 0.98 * FULL:
        out.append('no channel reaches full: white gets darker than it has to')
    if len(pts) == POINTS and all(p == (257 * i,) * 3 for i, p in enumerate(pts)):
        out.append('the curves change nothing')
    return out


# ------------------------------------------------------------------ the monitor
class Monitor:
    """MCCS over a transport of silma_update (write / read)"""

    def __init__(self, t, sleep=time.sleep, say=None, gap=S.GAP_S):
        self.c = S.Client(t, retries=RETRIES, sleep=sleep, gap=gap)
        self.sleep, self.say = sleep, say or (lambda msg: None)
        self.no_rows = False                             # the upload before ended with all points but no matrix row in place

    def send(self, payload):
        try:
            self.c.send(bytes(payload))
        except S.UpdateError as e:
            raise CalError('the monitor does not answer at 0x37 (%s)' % e) from e

    def ask(self, before, request, good, size):
        """the payload of a reply @good takes; None when the monitor has none (the null message, three times)"""
        null = 0
        for _ in range(20):
            for p in before + [request]:
                self.send(p)
            self.sleep(REPLY_S)
            r = None
            for _k in range(RETRIES):
                try:
                    r = U.parse_reply(self.c.t.read(size + 3))
                    break
                except OSError:
                    self.sleep(0.01)
            self.sleep(self.c.gap)
            if r and good(r):
                return r
            null += r == b''
            if null == 3:
                break
        return None

    def get(self, vcp):
        """the value of a VCP code, None when the monitor does not have it"""
        r = self.ask([], [0x01, vcp], lambda r: len(r) == 8 and r[0] == 0x02 and r[2] == vcp, 8)
        return None if r is None or r[1] else r[6] << 8 | r[7]

    def set(self, vcp, v):
        self.send([0x03, vcp, v >> 8, v & 0xFF])
        self.sleep(0.05)

    def table(self, vcp, before, n):
        r = self.ask(before, [0xE2, vcp, 0, 0], lambda r: len(r) == 3 + n and r[:3] == b'\xE4\0\0', 3 + n)
        return None if r is None else r[3:]

    def check(self):
        """is there a table of our form"""
        if self.table(VCP_LUT_SIZE, [], 9) != bytes([1, 0] * 3 + [16] * 3):
            raise CalError('this monitor has no calibration table of 256 points (VCP 73)')

    def read_point(self, i):
        d = self.table(VCP_LUT_POINT, [[0xE7, VCP_LUT_POINT, 0, 0, 2, i >> 8, i & 0xFF]], 6)
        return None if d is None else tuple(d[k] << 8 | d[k + 1] for k in (0, 2, 4))

    def has_matrix(self):
        """a monitor that does not know point 256 gives the point named before it, here point 0: never the value of a matrix row"""
        first = self.read_point(0)
        return self.read_point(POINTS) not in (None, first)

    def send_point(self, i, p):
        self.send([0xE7, VCP_LUT_POINT, 0, 0, 1, i >> 8, i & 0xFF] + [b for v in p for b in (v >> 8, v & 0xFF)])

    def differ(self, pts, which=None):
        """the points that do not read as @pts. A lost message that names the point gives the one before: read those again"""
        which = range(len(pts)) if which is None else which
        for _ in range(LOOKS):
            which = [i for i in which if self.read_point(i) != pts[i]]
            if len(which) > POINTS // 2:                 # another table, not lost messages
                break
        return which

    # ------------------------------------------------------------------ what a user does
    def measure(self):
        for vcp, v, back, name in MEASURE:
            for _ in range(3):
                self.set(vcp, v)
                got = self.get(vcp)
                if got == back:
                    break
            else:
                raise CalError('%s (VCP %02X) stays at %s instead of %02X' % (name, vcp, got, back))
            self.say('%s: set for the measurement' % name)

    def send_all(self, pts):
        """one upload up to a whole read-back; False: start over"""
        self.send_point(0, pts[0])                       # erases a sector
        self.sleep(ERASE_S)
        if self.differ(pts, [0]):
            return False
        for i in range(1, len(pts)):
            self.send_point(i, pts[i])
        for _ in range(ROUNDS):
            bad = self.differ(pts)
            self.say('%d of %d points in place' % (len(pts) - len(bad), len(pts)))
            if not bad:
                return True
            if bad[0] == 0:                              # point 0 again would erase the rest
                return False
            for i in bad:
                self.send_point(i, pts[i])
        self.no_rows = bad == list(range(POINTS, len(pts)))
        return False                                     # a point that is there with another value stays

    def commit(self, pts):
        """0C, until the preset tells that it was taken"""
        for _ in range(3):
            self.send([0x0C])
            self.sleep(COMMIT_S)
            if self.get(VCP_PRESET) == PRESET_TABLE:
                return True
            # a missing point can hide behind an equal neighbour (differ()): the same point twice is harmless
            for i in range(1, len(pts)):
                self.send_point(i, pts[i])
        return False

    def leave_table(self):
        """away from the table in use: afterwards the preset tells whether the commit was taken"""
        for _ in range(3):
            self.set(VCP_PRESET, PRESET_NATIVE)
            if self.get(VCP_PRESET) == PRESET_NATIVE:
                return
        raise CalError('the colour preset cannot be changed')

    def upload(self, pts, commit=True):
        self.check()
        before = self.get(VCP_PRESET)
        if commit and before == PRESET_TABLE:
            self.leave_table()
        try:
            # a lost point 0 shows only later when the table in use has the same one: then all again
            sent = False
            for _ in range(UPLOADS):
                self.no_rows = False
                sent = self.send_all(pts)
                if sent and (not commit or self.commit(pts)):
                    break
            else:
                if self.no_rows:
                    raise CalError('this monitor takes no colour matrix: leave out --primaries')
                raise CalError('the monitor did not take the table; its old one is untouched' if sent else
                               'the points do not stay in the monitor; its old table is untouched')
        except CalError:
            if commit and before == PRESET_TABLE:
                self.set(VCP_PRESET, before)
            raise
        if commit and self.differ(pts):
            raise CalError('the stored table reads back wrong: upload it again')


def main():
    ap = argparse.ArgumentParser(epilog='The whole text: the head of %s.' % os.path.relpath(__file__))
    ap.add_argument('--bus', type=int, help='/dev/i2c-N of the display DDC')
    sub = ap.add_subparsers(dest='cmd', required=True)
    sub.add_parser('measure')
    for n in ('points', 'upload', 'compare'):
        p = sub.add_parser(n)
        p.add_argument('file')
        p.add_argument('--primaries', metavar='XR,YR,XG,YG,XB,YB', help='measured x, y of the panel: adds a colour matrix')
        p.add_argument('--white', metavar='X,Y', help='with --primaries: the white FILE makes (default D65)')
        if n == 'upload':
            p.add_argument('--no-commit', action='store_true')
    a = ap.parse_args()
    try:
        pts = None
        if a.cmd != 'measure':
            with open(a.file, encoding='latin-1') as f:
                pts = points(parse_cal(f.read()))
            if a.primaries:
                pts += rows(chromaticities(a.primaries, 6), chromaticities(a.white, 2) if a.white else D65)
            elif a.white:
                ap.error('--white goes with --primaries')
            for w in warnings(pts):
                print('warning: ' + w, file=sys.stderr)
        if a.cmd == 'points':
            for i, p in enumerate(pts):
                print('%3d %04X %04X %04X' % ((i,) + p))
                if i >= POINTS:
                    print('    %8.4f %8.4f %8.4f' % tuple((v - (v >> 15 << 16)) / ONE for v in p))
            return
        if a.bus is None:
            ap.error('--bus is needed')
        m = Monitor(S.I2cDev(a.bus), say=lambda msg: print(msg, flush=True))
        if a.cmd == 'measure':
            m.measure()
            print('ready to measure')
        elif a.cmd == 'compare':
            m.check()
            bad = m.differ(pts)
            if bad:
                raise CalError('%d points differ (first: point %d)' % (len(bad), bad[0]))
            if len(pts) == POINTS and m.has_matrix():
                raise CalError('the curves are the same, but the monitor has a colour matrix with them')
            print('the monitor has this table')
        else:
            m.upload(pts, not a.no_commit)
            print('sent, not committed' if a.no_commit else 'stored and shown')
    except (CalError, OSError) as e:
        sys.exit('silma_calib: %s' % e)


if __name__ == '__main__':
    main()
