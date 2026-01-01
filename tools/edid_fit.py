# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""edid_fit.py - the EDID list of timings for a panel of another size than the board's table was drawn up for.

The table spec/edid.tsv names the timings that one size of panel shows best (its line `#@ drawn_for WxH`). A
panel of that resolution that shows every one of them keeps the table as it is. For any other panel fitted() gives the rows
that change (spec/edid_m0.md "A panel of another size"):
  - DTD 1, the panel's own resolution: 160 pixels of H blank (80 when the picture needs it), the shortest V total the panel takes, at 60 Hz or the fastest
    whole rate below it that the panel and the HDMI input carry; the same at 50 Hz;
  - pictures wider than the panel (LETTERBOX): V totals tall enough for bars above and below in place of a stretched picture;
  - of the table's video formats, established and standard timings those the panel shows.
"Shows" is the question the firmware asks of every source: shown() is the line-buffer part of lib/mode_policy.c in the same
whole-number steps, with the limits of the panel's file. tests/host/test_panel_sizes.py lets the C policy judge the result.
Used by tools/edid_values.py (the bytes) and tools/gen_edid.py (the C description)."""
import collections
import csv
import math
import os
import re

POLICY = 'spec/video/policy_limits.tsv'
VICS = 'spec/video/cta_vics.tsv'
DMT = 'spec/video/dmt_timings.tsv'
DRAWN = re.compile(r'^#@ drawn_for (\d+)x(\d+)$', re.M)

LR, KHZ = 16, 16000              # lib/mode_policy.c LR_SCALE, LR_KHZ_SCALE: line rates in 1/16 Hz
TIERS = ('verified', 'nominal')  # the tiers a source gets without the experimental setting
NTSC = (1000, 1001)              # a format of the 60 Hz family runs at 1000/1001 of its clock too
# pictures that get a tall blank when the panel is less wide than they are [those of the first table first]:
# width, height, rate (0 = the table's refresh_hz, 1 = its refresh_low_hz), H blank, front porch, sync, V front porch, sync, flags
LETTERBOX = ((1920, 1200, 0, 160, 48, 32, 3, 6, 'dtd_hp_vn'), (1920, 1080, 0, 280, 88, 44, 3, 5, 'dtd_hp_vp'),
             (1920, 1080, 1, 280, 88, 44, 3, 5, 'dtd_hp_vp'), (1680, 1050, 0, 160, 48, 32, 3, 6, 'dtd_hp_vn'),
             (1600, 900, 0, 160, 48, 32, 3, 5, 'dtd_hp_vn'), (1280, 800, 0, 160, 48, 32, 3, 6, 'dtd_hp_vn'),
             (1280, 720, 0, 160, 48, 32, 3, 5, 'dtd_hp_vn'))
# H blank of a native timing made here: the one every computer takes, else the short one (design:edid-clocks); no native timing of the table is under the last
OWN_BLANKS = (160, 80)
SPARE = 25                       # a tall blank is 1/25 longer than the shortest one, as those of the first table
BACK = 1                         # least V back porch of a timing made here
ASPECTS = {(16, 10): 0, (4, 3): 1, (5, 4): 2, (16, 9): 3}     # 1.3, standard timing byte 2 bits 7:6
STD_W, STD_HZ = range(256, 2289, 8), range(60, 124)           # what a standard timing can say
STDS, CTA_DTDS = 8, 4
SLOWEST = 24                     # no list at all for a panel slower than film

Timing = collections.namedtuple('Timing', 'khz ht vt w h')


class FitError(ValueError):
    """no list of timings can be made for the panel"""


def table(root, rel):
    with open(os.path.join(root, rel), encoding='utf-8') as f:
        return list(csv.DictReader((ln for ln in f if not ln.startswith('#')), delimiter='\t'))


class Policy:
    """what lib/mode_policy.c shows on a panel w x h with the limits lim {name: value}; v_start: the lines of the panel's sync and
    back porch"""

    def __init__(self, root, w, h, v_start, lim):
        self.w, self.h, self.lim = w, h, lim
        have = {r['name']: r['value'] for r in table(root, POLICY)}
        num = {k: int(have[k], 0) for k in ('dt_min', 'vsd_max', 'dt_blank_margin', 'dt_dv_margin', 'dt_dv_slack',
                                            'dt_crop_min_pm', 'in_cap_w_max', 'in_cap_h_max', 'meas_clk', 'meas_hperiod_count')}
        self.num, self.disp_lines = num, h + v_start + lim['fp_min'] - num['dt_dv_slack']
        self.line_min = (num['meas_clk'] * 1000 + num['meas_hperiod_count'] - 1) // num['meas_hperiod_count']
        self.tiers = []
        for t in TIERS:
            top = lim[t + '_dclk_max'] * KHZ // lim['dh_min']
            if t == 'verified' and lim['verified_lr_cap']:
                top = min(top, lim['verified_lr_cap'] * LR)
            self.tiers.append({'lo': -(-lim[t + '_dclk_min'] * KHZ // lim[t + '_dh_max']), 'hi': top, 'ck_lo': lim[t + '_dclk_min'],
                               'ck_hi': lim[t + '_dclk_max'], 'dh_max': lim[t + '_dh_max'], 'blank': lim[t + '_vblank_max'],
                               'f_min': lim[t + '_f_min']})

    def dh(self, lr, t):
        """a display H total exists at the line rate"""
        step = lr * self.lim['dh_mult']
        lo = max(-(-t['ck_lo'] * KHZ // step) * self.lim['dh_mult'], self.lim['dh_min'])
        return lo <= min(t['ck_hi'] * KHZ // step * self.lim['dh_mult'], t['dh_max'])

    def takes(self, s, t, ch, h):
        """lb_violates() of the C file, turned round: ch lines of the source s fill h lines of the panel in the tier t"""
        n, lim, ihf = self.num, self.lim, s.khz * 1000 * LR // s.ht
        if ihf * 1000 // (s.vt * LR) < t['f_min'] or not 0 < h <= self.h or h * n['vsd_max'] < ch:
            return False
        if s.vt * h < (lim['dv_min_full'] if h == self.h else lim['dv_min_win']) * ch:
            return False
        lr = ihf * h // ch
        if not t['lo'] <= lr <= t['hi'] or not self.dh(lr, t):
            return False
        if s.vt * 1000 - self.h * ch * 1000 // h > ihf * t['blank'] // (1000 * LR):
            return False
        if h <= ch:
            return True
        if s.vt < ch + n['dt_min'] + n['dt_blank_margin']:
            return False
        return h < self.h or s.vt * h >= self.disp_lines * ch + (n['dt_min'] + n['dt_dv_margin']) * h

    def crops(self, s):
        """the line counts crop_lines() tries without the Integer settings"""
        n, lim, out = self.num, self.lim, [s.h]
        room = min(s.vt - n['dt_min'] - n['dt_blank_margin'],
                   self.h * (s.vt - n['dt_min'] - n['dt_dv_margin']) // self.disp_lines)
        if 0 < room < s.h and room * 1000 >= s.h * n['dt_crop_min_pm']:
            out.append(room)
        for c in tuple(out):
            if lim['dv_min_full'] * c > self.h * s.vt and lim['dv_min_win'] * c > (self.h - 2) * s.vt:
                out.append(max(self.h * s.vt // lim['dv_min_full'], (self.h - 2) * s.vt // lim['dv_min_win']))
        return out

    def shown(self, s):
        """the policy has a plan for the source"""
        if s.w > self.num['in_cap_w_max'] or s.h > self.num['in_cap_h_max'] or s.w >= s.ht or s.h >= s.vt or \
                s.khz * 1000 // s.ht < self.line_min:
            return False
        return any(self.takes(s, t, ch, h) for t in self.tiers for ch in self.crops(s) for h in range(self.h - self.h % 2, 1, -2))


def rate(s):
    return s.khz * 1000 / (s.ht * s.vt)


def edid_letter_mm(w_mm, ha, va):
    """EDID_LETTER_MM() of lib/edid_gen.h"""
    return (w_mm * va + ha // 2) // ha


def drawn_for(text):
    m = DRAWN.search(text)
    return (int(m.group(1)), int(m.group(2))) if m else None


def fitted(root, v, size, panel, limits):
    """{path: integer, '=row', or None for a row that goes} of what changes in the board's rows; {} when the table holds for the panel.
    v: the rows' values for this panel (tools/edid_values.py), size: drawn_for() of the table, panel, limits: {name: value}"""
    w, h = panel['h_active'], panel['v_active']
    pol, top_khz = Policy(root, w, h, panel['v_start'], limits), v['hdmi_max_tmds_5mhz'] * 5000
    span = (v['range_v_min'], v['range_v_max'])
    vics = {int(r['vic']): r for r in table(root, VICS)}
    dmt = [(Timing(int(r['pixel_khz']), int(r['h_total']), int(r['v_total']), int(r['h_active']), int(r['v_active'])), r)
           for r in table(root, DMT)]

    def good(s):
        return s.khz <= top_khz and span[0] <= round(rate(s)) <= span[1] and pol.shown(s)

    def vic_ok(vic):
        r = vics[vic]
        f = 2 if r['interlaced'] == '1' else 1
        s = Timing(int(r['pixel_khz']), int(r['h_total']), int(r['v_total']) // f, int(r['h_active']), int(r['v_active']) // f)
        slow = [s._replace(khz=(s.khz * NTSC[0] + NTSC[1] // 2) // NTSC[1])] if r['ntsc'] == '1' else []
        return all(good(x) for x in [s] + slow)

    def dtd_timing(pre):
        d = {k: v['%s.%s' % (pre, k)] for k in ('pclk_10khz', 'h_active', 'h_blank', 'v_active', 'v_blank')}
        return Timing(d['pclk_10khz'] * 10, d['h_active'] + d['h_blank'], d['v_active'] + d['v_blank'], d['h_active'], d['v_active'])

    def est(byte, bit):
        """the timing of an established timing bit, if the panel shows it"""
        return [s for s, r in dmt if (int(r['est_byte'], 0), int(r['est_bit'])) == (0x23 + byte, bit) and good(s)]

    listed = [v['vics.%d' % i] for i in range(v['n_vics_prog'] + v['n_vics_ilace'])]
    dtds = ['dtd.0', 'dtd.1'] + ['cta_dtd.%d' % i for i in range(v['n_cta_dtd'])]
    bits = [(i, b) for i in range(2) for b in range(8) if v['established.%d' % i] >> b & 1]
    if size == (w, h) and min(v['%s.h_blank' % p] for p in ('dtd.0', 'cta_dtd.2', 'cta_dtd.3')) >= OWN_BLANKS[-1] and \
            all(good(dtd_timing(p)) for p in dtds) and all(vic_ok(x) for x in listed) and \
            all(est(*b) for b in bits):
        return {}

    out, kept = {}, []                 # kept: the timings listed, for the fastest line
    # the panel's own resolution
    blank = max(limits['dv_min_full'] - h, limits['fp_min'] + v['dtd.0.v_sync'] + BACK)

    def native(hz):
        for hb in OWN_BLANKS:
            for b in range(blank, blank + max(h // 10, 8)):
                s = Timing(((w + hb) * (h + b) * hz + 5000) // 10000 * 10, w + hb, h + b, w, h)
                if good(s):
                    return s
        return None
    found = [(hz, s) for hz in range(v['refresh_hz'], SLOWEST - 1, -1) for s in [native(hz)] if s]
    if not found:
        raise FitError('the limits of the panel\'s file leave no picture of %d x %d pixels at %d to %d Hz' % (w, h, SLOWEST, v['refresh_hz']))
    first = found[0]
    low = [(hz, s) for hz, s in found if hz <= v['refresh_low_hz']][:1]

    def descriptor(s, hf, hs, vf, vs, flags):
        tall = '=img_v_mm' if (s.w, s.h) == (w, h) else edid_letter_mm(v['img_h_mm'], s.w, s.h)
        return collections.OrderedDict([
            ('pclk_10khz', s.khz // 10), ('h_active', s.w), ('h_blank', s.ht - s.w), ('h_front', hf), ('h_sync', hs), ('v_active', s.h),
            ('v_blank', s.vt - s.h), ('v_front', vf), ('v_sync', vs), ('h_mm', '=img_h_mm'), ('v_mm', tall), ('flags', '=' + flags)])

    def own(s):
        pre = 'dtd.0' if s.ht - s.w == OWN_BLANKS[0] else 'cta_dtd.2'        # the table's timing with the long and with the short blank
        return descriptor(s, v[pre + '.h_front'], v[pre + '.h_sync'], limits['fp_min'], v['dtd.0.v_sync'], 'dtd_hp_vn')
    wide = []
    for pw, ph, slow, blank_h, hf, hs, vf, vs, flags in LETTERBOX:
        win = round(w * ph / pw / 2) * 2              # the height of the picture at the panel's width
        if pw > w or pw * h <= ph * w or win >= h:
            continue
        hz, need = v['refresh_low_hz' if slow else 'refresh_hz'], math.ceil(limits['dv_min_win'] * ph / win)
        for vt in range(need + need // SPARE, need - 1, -1):
            s = Timing(((pw + blank_h) * vt * hz + 5000) // 10000 * 10, pw + blank_h, vt, pw, ph)
            if good(s) and pol.takes(s, pol.tiers[0], ph, win):
                wide.append(descriptor(s, hf, hs, vf, vs, flags))
                break
    rest = [own(s) for _, s in low if s != first[1]]
    order = wide[:1] + rest + wide[1:] if wide else rest or [own(first[1])]
    for i in range(v['n_cta_dtd']):
        out.update({p: None for p in v if p.startswith('cta_dtd.%d.' % i)})
    names = ['dtd.0', 'dtd.1'] + ['cta_dtd.%d' % i for i in range(CTA_DTDS)]
    placed = list(zip(names, [own(first[1])] + order))
    for pre, d in placed:
        out.update({'%s.%s' % (pre, k): x for k, x in d.items()})
    out['n_cta_dtd'] = len(placed) - 2

    # the formats of the table the panel shows
    keep = [[x for x in part if vic_ok(x)] for part in (listed[:v['n_vics_prog']], listed[v['n_vics_prog']:])]
    if not keep[0]:
        raise FitError('the limits of the panel\'s file leave none of the usual video formats')
    out.update({'vics.%d' % i: None for i in range(len(listed))})
    out.update({'vics.%d' % i: x for i, x in enumerate(keep[0] + keep[1])})
    out.update({'n_vics_prog': len(keep[0]), 'n_vics_ilace': len(keep[1])})
    for i in range(2):
        out['established.%d' % i] = sum(1 << b for k, b in bits if k == i and est(k, b))
    kept += [s for b in bits for s in est(*b)]
    std, ratio = [], [a for a in ASPECTS if a[0] * h == a[1] * w]
    if ratio and w in STD_W and first[0] in STD_HZ:
        std.append((w, ASPECTS[ratio[0]], first[0]))
    for i in range(1, STDS):
        k = 'std.%d.' % i
        if k + 'h_active' not in v:
            break
        x = tuple(v[k + n] for n in ('h_active', 'aspect', 'refresh'))
        fit = [s for s, r in dmt if s.w == x[0] and int(r['refresh_hz']) == x[2] and
               any(a == x[1] and n[0] * s.h == n[1] * s.w for n, a in ASPECTS.items())]
        if fit and fit[0].w <= w and fit[0].h <= h and good(fit[0]) and x not in std:
            std.append(x)
            kept.append(fit[0])
    for i in range(STDS):
        for j, n in enumerate(('h_active', 'aspect', 'refresh')):
            k = 'std.%d.%s' % (i, n)
            if i < len(std):
                out[k] = std[i][j]
            elif k in v:
                out[k] = None
    # the fastest line of a listed format may be over the panel's own line rate: the chip makes those smaller
    lines = [s.khz / s.ht for s in kept] + [int(vics[x]['pixel_khz']) / int(vics[x]['h_total']) for x in keep[0]] + \
        [d['pclk_10khz'] * 10 / (d['h_active'] + d['h_blank']) for _, d in placed]
    out['range_h_max'] = max(v['range_h_max'], math.ceil(max(lines)))
    return out
