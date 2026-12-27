#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Host test: the calibration host tool (tools/silma_calib.py) against a model of the monitor's side of spec/ddcci/README.md
"Calibration table" (point 0 erases, a point that is there stays, the commit wants all points, busy times on a clock of its own).

  * the file: values, order of columns, a second table, fewer rows than points, and files that must be refused
  * measure: every value that stands between the picture and the panel, over a bus that loses messages
  * upload: a clean bus; a bad one (no acknowledge, lost messages, broken and old replies); a flat curve that hides a lost point;
    the rest of an upload that was broken off; a second table; --no-commit
  * the matrix: its numbers (unit, the preset sRGB's own way, sums, refused primaries), an upload with it over the bad bus, a
    monitor without it
  * refusals: a monitor without the table, one that never keeps a point: the old table and the preset stay

usage: test_silma_calib.py
"""
import os
import random
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import fwupd_proto as U  # noqa: E402
import silma_calib as C  # noqa: E402

fails = 0
IDENT = [(257 * i,) * 3 for i in range(256)]


def check(cond, msg):
    global fails
    if not cond:
        fails += 1
        print('FAIL: ' + msg)


def refused(call, word):
    try:
        call()
    except C.CalError as e:
        return word in str(e)
    return False


def cal(rows, head='CAL', cls='DISPLAY', fields='RGB_I RGB_R RGB_G RGB_B', sets=None, tail='END_DATA\n'):
    return ('%s    \n\nDESCRIPTOR "Calibration # 1"\nDEVICE_CLASS "%s"\nCOLOR_REP "RGB"\n# a comment\n\nNUMBER_OF_FIELDS 4\nBEGIN_DATA_FORMAT\n'
            '%s \nEND_DATA_FORMAT\n\nNUMBER_OF_SETS %d\nBEGIN_DATA\n' % (head, cls, fields, len(rows) if sets is None else sets)
            + ''.join(' '.join('%.7f' % v for v in r) + ' \n' for r in rows) + tail)


def curve(n, *exps):
    return [(i / (n - 1),) + tuple((i / (n - 1)) ** e for e in exps) for i in range(n)]


class Monitor:
    """the monitor: transport (write / read) and clock (sleep) in one"""

    def __init__(self, seed=0, lose=0.0, nack=0.0, broken=0.0, table=True, keep=True, matrix=True):
        self.r = random.Random(seed)
        self.lose, self.nack, self.broken, self.has, self.keep, self.matrix = lose, nack, broken, table, keep, matrix
        self.t = self.busy = 0.0
        self.vcp = {0x12: 70, 0x14: 5, 0x72: 0x7800, 0x8A: 60, 0x90: 40}
        self.used, self.up, self.name, self.reply = None, None, 0, U.reply(b'')
        self.erases = self.lost = self.commits = 0
        self.lose_points = set()

    def sleep(self, s):
        self.t += s

    def write(self, frame):
        self.t += 0.002
        if self.t < self.busy or self.r.random() < self.nack:
            raise OSError('no acknowledge')
        p = U.parse_request(frame)
        assert p is not None and len(frame) <= 16
        if self.r.random() < self.lose:
            self.lost += 1
            return
        self.reply = U.reply(self.serve(p) or b'')

    def read(self, n):
        if self.t < self.busy or self.r.random() < self.nack:
            raise OSError('no acknowledge')
        d = bytearray(self.reply + b'\xFF' * n)[:n]
        if self.r.random() < self.broken:
            d[self.r.randrange(4)] ^= 0x11
        return bytes(d)

    def serve(self, p):
        if p[0] == 0x01:
            v = self.vcp.get(p[1])
            return bytes([2, 1, p[1], 0, 0, 0, 0, 0]) if v is None else bytes([2, 0, p[1], 0, 0, 255, v >> 8, v & 255])
        if p[0] == 0x03:
            v = p[2] << 8 | p[3]
            if p[1] != 0x14 or v != 0x0C or self.used:
                self.vcp[p[1]] = v
        elif p[0] == 0x0C and self.up is not None:
            self.commits += 1
            if len(self.up) in (256, 259) and all(i in self.up for i in range(256)):
                self.used, self.up, self.vcp[0x14] = [self.up[i] for i in sorted(self.up)], None, 0x0C
            self.busy = self.t + 0.2
        elif self.has and p[:4] == b'\xE2\x73\0\0':
            return bytes([0xE4, 0, 0] + [1, 0] * 3 + [16] * 3)
        elif self.has and p[:4] == b'\xE2\x74\0\0':
            tab = self.up if self.up is not None else dict(enumerate(self.used or []))
            v = tab.get(self.name)
            return None if v is None else b'\xE4\0\0' + b''.join(x.to_bytes(2, 'big') for x in v)
        elif self.has and p[:5] == b'\xE7\x74\0\0\x02':
            n = p[5] << 8 | p[6]
            if n < (259 if self.matrix else 256):        # else ignored: the point named before is read
                self.name = n
        elif self.has and p[:5] == b'\xE7\x74\0\0\x01':
            self.point(p[5] << 8 | p[6], tuple(p[k] << 8 | p[k + 1] for k in (7, 9, 11)))
        return None

    def point(self, i, v):
        if i > 258 or (i > 255 and not self.matrix):
            return
        if i in self.lose_points:
            self.lose_points.remove(i)
            return
        if i == 0 and (self.up is None or 1 in self.up):
            self.up, self.busy = {}, self.t + 0.3
            self.erases += 1
        if self.up is not None and self.keep:
            self.up.setdefault(i, v)


def tool(m):
    return C.Monitor(m, sleep=m.sleep)


def t_file():
    pts = C.points(C.parse_cal(cal(curve(256, 1, 1, 1))))
    check(pts == IDENT, 'the straight line is 257 x i')
    check(C.warnings(pts) == ['the curves change nothing'], 'and is named')
    text = cal(curve(256, 1.1, 0.9, 2.2))
    pts = C.points(C.parse_cal(text))
    check(all(p == tuple(int(float('%.7f' % (i / 255) ** e) * 65535 + 0.5) for e in (1.1, 0.9, 2.2)) for i, p in enumerate(pts)),
          'three curves, each its own channel')
    check(C.points(C.parse_cal(text + text.replace('"DISPLAY"', '"OTHER"'))) == pts, 'a second table is left alone')
    check(C.points(C.parse_cal(text.replace('\n', '\r\n'))) == pts, 'line ends of another system')
    turned = cal([(b, g, r, i) for i, r, g, b in curve(256, 1.1, 0.9, 2.2)], fields='RGB_B RGB_G RGB_R RGB_I')
    check(C.points(C.parse_cal(turned)) == pts, 'columns by their names')
    check(C.points(C.parse_cal(cal([(0, 0, 1, 0.5), (1, 1, 0, 0.5)]))) == [(257 * i, 65535 - 257 * i, 32768) for i in range(256)],
          'two rows: straight lines between them')
    w = C.warnings([(200, 65535, 0)] + [(257 * i, 257 * (255 - i), 0) for i in range(1, 256)])
    check(len(w) == 3 and w[0].startswith('red of black is 0.8') and w[1].startswith('green falls at 255') and
          w[2].startswith('green of black'), 'warnings: %s' % w)
    check(C.warnings([(200 * i,) * 3 for i in range(256)]) == ['no channel reaches full: white gets darker than it has to'], 'a dark white')
    ok = curve(5, 1, 1, 1)
    for text, word, what in (
            ('', 'first word', 'empty'), (cal(ok, head='CTI3'), 'first word', 'another kind'),
            (cal(ok, cls='OUTPUT'), 'RGB display', 'a printer'), (cal(ok, tail=''), 'ends inside', 'cut off'),
            (cal(ok, sets=6), 'not whole', 'a row missing'), (cal(ok[:-1]), '0 to 1', 'the end missing'),
            (cal(ok[::-1]), '0 to 1', 'backwards'), (cal(ok, fields='RGB_I RGB_R RGB_G CMYK_K'), 'no RGB_I', 'no blue'),
            (cal([(0, 0, 0, 0), (1, 1, 1.2, 1)]), 'value from 0', 'over 1'),
            (cal(ok).replace('0.2500000', 'nan', 1), 'value from 0', 'not a number'),
            (cal(ok).replace('# 1"', '# 1'), 'end quote', 'an open text')):
        check(refused(lambda t=text: C.parse_cal(t), word), 'refused: ' + what)


def t_measure():
    m = Monitor(1, lose=0.05, nack=0.3, broken=0.05)
    tool(m).measure()
    check(m.vcp == {0x12: 50, 0x14: 2, 0x72: 5, 0x8A: 50, 0x90: 50}, 'measure: %s' % m.vcp)


def t_upload():
    pts = C.points(C.parse_cal(cal(curve(256, 1.1, 0.9, 1.3))))
    m = Monitor()
    tool(m).upload(pts)
    check(m.used == pts and m.vcp[0x14] == 0x0C and m.erases == 1 and m.commits == 1, 'a clean bus: one erase, one commit')
    check(tool(m).differ(pts) == [] and len(tool(m).differ(IDENT)) > 250, 'compare')
    tool(m).upload(IDENT, commit=False)
    check(m.used == pts and m.vcp[0x14] == 0x0C and m.commits == 1, 'no commit: the old table stays')
    tool(m).upload(IDENT)
    check(m.used == IDENT and m.vcp[0x14] == 0x0C, 'a second table over the rest of the upload before')
    lost = 0
    for seed in range(30):
        m = Monitor(seed, lose=0.03, nack=0.4, broken=0.03)
        if seed % 3 == 0:                                # an upload broken off, with other values and the same point 0
            m.up = {i: (i, i, i) for i in range(seed * 4 + 1)}
        tool(m).upload(pts)
        lost += m.lost
        check(m.used == pts and m.vcp[0x14] == 0x0C, 'a bad bus, seed %d' % seed)
    check(lost > 300, 'the bad bus lost %d messages' % lost)
    for seed in range(20):                               # the same table again: a lost point 0 reads as the one of the table in use
        m = Monitor(seed, lose=0.03, nack=0.4, broken=0.03)
        m.used, m.vcp[0x14] = list(pts), 0x0C
        tool(m).upload(pts)
        check(m.used == pts and m.vcp[0x14] == 0x0C and m.erases > 0, 'the same table again, seed %d' % seed)


def t_flat():
    """points 100 and 101 are equal: 101 lost, and every message that names it for a read lost too"""
    pts = list(IDENT)
    pts[101] = pts[100]
    m = Monitor()
    m.lose_points = {101}
    serve = m.serve
    m.serve = lambda p: None if p[:5] == b'\xE7\x74\0\0\x02' and p[6] == 101 and not m.commits else serve(p)
    tool(m).upload(pts)
    check(m.used == pts and m.commits == 2, 'a lost point behind its equal neighbour: found by the commit')


def t_matrix():
    one = [(2048, 0, 0), (0, 2048, 0), (0, 0, 2048)]
    check(C.rows(C.SRGB) == one and C.rows(C.SRGB, (0.3457, 0.3585)) == one, 'an sRGB panel: the unit matrix, for any white')
    prim = (0.642, 0.325, 0.315, 0.609, 0.154, 0.054)    # spec/colour/matrices.tsv mtx_panel_*
    got = [[v - (v >> 15 << 16) for v in r] for r in C.rows(prim)]
    check(all(sum(r) == 2048 for r in got), 'rows sum to 1')
    # the light of each sRGB primary through matrix and panel is the light of that primary
    panel, srgb = C.rgb_to_xyz(prim, C.D65), C.rgb_to_xyz(C.SRGB, C.D65)
    far = max(abs(sum(panel[r][k] * got[k][c] / 2048 for k in range(3)) - srgb[r][c]) for r in range(3) for c in range(3))
    check(far < 0.0006, 'panel x matrix = sRGB: %.5f off' % far)
    for call, word in ((lambda: C.rows((0.3, 0.3, 0.4, 0.4, 0.5, 0.5)), 'one line'), (lambda: C.rows(prim, (0.7, 0.2)), 'not inside'),
                       (lambda: C.rows((0.40, 0.33, 0.31, 0.40, 0.26, 0.26)), 'too far'), (lambda: C.chromaticities('1,2', 2), 'CIE'),
                       (lambda: C.chromaticities('0.3,0.3,0.3', 2), 'CIE'), (lambda: C.chromaticities('a', 2), 'CIE')):
        check(refused(call, word), 'refused: ' + word)
    pts = C.points(C.parse_cal(cal(curve(256, 1.1, 0.9, 1.3)))) + C.rows(prim)
    for seed in range(10):
        m = Monitor(seed, lose=0.03, nack=0.4, broken=0.03)
        tool(m).upload(pts)
        check(m.used == pts and m.vcp[0x14] == 0x0C, 'a matrix over a bad bus, seed %d' % seed)
    check(tool(m).differ(pts) == [] and tool(m).has_matrix(), 'compare with a matrix')
    tool(m).upload(pts[:256])
    check(not tool(m).has_matrix(), 'no matrix left')
    check(m.used == pts[:256], 'the next table without a matrix')
    m = Monitor(matrix=False)
    m.used, m.vcp[0x14] = list(IDENT), 0x0C
    check(not tool(m).has_matrix(), 'no matrix in a monitor that does not know it')
    check(refused(lambda: tool(m).upload(pts), 'no colour matrix') and m.used == IDENT and m.vcp[0x14] == 0x0C and m.commits == 0,
          'a monitor without the matrix: old table, old preset')


def t_refusals():
    m = Monitor(table=False)
    check(refused(lambda: tool(m).upload(IDENT), 'no calibration table') and m.vcp[0x14] == 5, 'a monitor without the table')
    m = Monitor(nack=1.0)
    check(refused(lambda: tool(m).upload(IDENT), 'does not answer'), 'no monitor')
    m = Monitor(keep=False)
    m.used, m.vcp[0x14] = list(IDENT), 0x0C
    pts = [(i, i, i) for i in range(256)]
    check(refused(lambda: tool(m).upload(pts), 'do not stay') and m.used == IDENT and m.vcp[0x14] == 0x0C and m.commits == 0,
          'a monitor that keeps no point: old table, old preset')


def main():
    for t in (t_file, t_measure, t_upload, t_flat, t_matrix, t_refusals):
        t()
    print('%s: test_silma_calib (%d failures)' % ('FAIL' if fails else 'PASS', fails))
    sys.exit(fails != 0)


if __name__ == '__main__':
    main()
