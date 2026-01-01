#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""Refresh ceiling chain (BL-128, spec/edp/link_training.md row "link ceiling above 60 Hz", open fact OF-HIREFRESH):
the limits that decide the highest refresh the image may show or invite agree with each other.

  R1 LINK    the eDP link (lanes x link rate x 8 data bits per symbol / bits per pixel, hw/panels/lp097qx1.conf)
             carries every tier's highest display clock (the limits of the same file): a tier cap above the link
             would plan a stream the link cannot send
  R2 RANGE   the EDID range limits (spec/edid.tsv) invite no refresh above what tier 0 (verified) has
             shown at full panel height: range_v_max <= floor(min(dclk_max / (dv_min_full x dh_min), lr_cap /
             dv_min_full)) of tier 0
  R3 LISTED  every listed timing (DTDs, CTA DTDs, VICs, standard timings) lies inside the range limits: V rate,
             H rate, pixel clock; and no pixel clock above the HDMI max TMDS
  R4 TMDS    the range pixel clock is the HDMI max TMDS rounded up to the next 10 MHz step (EDID range unit)

The range rows are formulas over the panel's limits (design:edid-caps), so R2 and R4 hold by derivation: the mutations
that break them put a number in the place of the formula.

The EDID range H rate and pixel clock are INPUT limits (receiver side): with frame sync the panel line rate is
f x DV whatever the input's line count, so they are judged against the listed timings and the max TMDS (R3, R4),
not against a tier's lr_cap / dclk_max. Interlaced timings are not judged here (test_edid_caps refuses them).
Units as spec/video/panel_limits.tsv states them: *_dclk_max in kHz, *_lr_cap in Hz.

The real tree must pass; copies of the spec with one limit moved past another must fail (mutations), each with exactly
the one rule it names. The table of refresh tops per tier is printed so a raised experimental cap (BL-128 stage 2)
shows its effect; the two value pins after the real-tree check move with the rows (a raised verified edge or link
rate is a deliberate test edit)."""
import glob, os, shutil, sys, tempfile
from fractions import Fraction as F

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import edid_values, gen_edid  # noqa: E402
from silmalib import conf, values  # noqa: E402
PANEL = 'hw/panels/lp097qx1.conf'
UNITS = 'spec/edp/panel_profile.tsv'       # bits per byte, colours per pixel, link symbol rate per rate code
EDID = 'spec/edid.tsv'
VICS = 'spec/video/cta_vics.tsv'
PAIR = ('hw/boards/pcb800869.conf', 'hw/tested.conf', 'spec/panel/panels.tsv') + tuple(
    os.path.relpath(p, ROOT) for p in sorted(glob.glob(os.path.join(ROOT, 'hw', 'chips', '*.conf'))))    # tools/target.py: which panel
MACROS = gen_edid.header_macros(open(os.path.join(ROOT, gen_edid.HEADER)).read())
TIERS = ('verified', 'nominal', 'experimental')
VIC_MASK = 0x7F              # CTA video data block: bit 7 = native flag
NATIVE_LO, NATIVE_HI = 129, 192

fails = 0


def check(cond, msg):
    global fails
    print('%s %s' % ('ok  ' if cond else 'FAIL', msg))
    if not cond:
        fails += 1


def rows(root, rel):
    """name -> value text of a spec table (first two columns; comment and header lines left out)."""
    out = {}
    with open(os.path.join(root, rel)) as fh:
        for ln in fh:
            if not ln.strip() or ln.startswith('#'):
                continue
            f = ln.rstrip('\n').split('\t')
            out[f[0]] = f[1] if len(f) > 1 else ''
    return out


def panel_rows(root):
    """(the numbers of the panel file and the units of the profile, the limits of the panel file)"""
    c = values.read(root, 'panel', os.path.basename(PANEL)[:-len('.conf')])
    return (dict(rows(root, UNITS), **{k: n.value for k, n in values.panel(c).items()}),
            {k: n.value for k, n in values.limits(c).items()})


def num(tab, key):
    """integer value of a row (the EDID rows come resolved from edid_rows())"""
    v = tab[key]
    return v if isinstance(v, int) else int(v, 0)


def edid_rows(root):
    """path -> value of the board's EDID description, formulas worked out with the panel tables under root"""
    return edid_values.values(root, gen_edid.image(MACROS))


def vic_table(root):
    with open(os.path.join(root, VICS)) as fh:
        lines = [ln.rstrip('\n').split('\t') for ln in fh if ln.strip() and not ln.startswith('#')]
    head = lines[0]
    return {int(r[0]): dict(zip(head, r)) for r in lines[1:]}


def timings(edid, vics):
    """(label, pixel clock Hz, H total, V total) of every listed progressive timing with totals."""
    out = []
    for pre in ('dtd', 'cta_dtd'):
        n = 0
        while '%s.%d.pclk_10khz' % (pre, n) in edid:
            k = '%s.%d.' % (pre, n)
            if num(edid, k + 'pclk_10khz'):
                ht = num(edid, k + 'h_active') + num(edid, k + 'h_blank')
                vt = num(edid, k + 'v_active') + num(edid, k + 'v_blank')
                out.append(('%s %d %dx%d' % (pre, n + 1, num(edid, k + 'h_active'), num(edid, k + 'v_active')),
                            num(edid, k + 'pclk_10khz') * 10000, ht, vt))
            n += 1
    n = 0
    while 'vics.%d' % n in edid:
        v = num(edid, 'vics.%d' % n)
        if NATIVE_LO <= v <= NATIVE_HI:
            v &= VIC_MASK
        r = vics.get(v)
        if r is not None and r['interlaced'] == '0':
            out.append(('VIC %d' % v, int(r['pixel_khz']) * 1000, int(r['h_total']), int(r['v_total'])))
        n += 1
    return out


def tops(panel, pol):
    """refresh top at full panel height per tier (Fraction Hz), and the link ceiling (display clock kHz, Hz)."""
    dv, dh = num(pol, 'dv_min_full'), num(pol, 'dh_min')
    pixel_bits = num(panel, 'bpc') * num(panel, 'colour_parts')
    link_khz = num(panel, 'lanes') * num(panel, 'link_rate') * num(panel, 'ls_unit_khz') * num(panel, 'byte_bits')
    link_dclk = F(link_khz, pixel_bits)
    out = {}
    for t in TIERS:
        dclk = num(pol, t + '_dclk_max') * 1000
        lr = num(pol, t + '_lr_cap') if t + '_lr_cap' in pol else F(dclk, dh)
        out[t] = (num(pol, t + '_dclk_max'), min(F(dclk, dv * dh), F(lr) / dv))
    return out, link_dclk, link_dclk * 1000 / (dv * dh)


def chain_errors(root, show=False):
    """the errors of the refresh ceiling chain in the spec under root (empty = consistent)."""
    (panel, pol), edid, vics = panel_rows(root), edid_rows(root), vic_table(root)
    errs = []
    top, link_dclk, link_hz = tops(panel, pol)
    if show:
        print('     link ceiling %.1f MHz display clock = %.2f Hz at full height' % (link_dclk / 1000, link_hz))
        for t in TIERS:
            print('     tier %-12s dclk_max %6.1f MHz -> top %.2f Hz at full height' % (
                t, top[t][0] / 1000, top[t][1]))
    for t in TIERS:                                                   # R1
        if top[t][0] > link_dclk:
            errs.append('R1 LINK   %s_dclk_max %d kHz above the eDP link ceiling %.0f kHz' % (t, top[t][0], link_dclk))
    vmin, vmax = num(edid, 'range_v_min'), num(edid, 'range_v_max')
    hmin, hmax = num(edid, 'range_h_min') * 1000, num(edid, 'range_h_max') * 1000
    pmax, tmds = num(edid, 'range_pclk_10mhz') * 10000000, num(edid, 'hdmi_max_tmds_5mhz') * 5000000
    if vmax > int(top['verified'][1]):                                # R2
        errs.append('R2 RANGE  range_v_max %d Hz above the tier 0 top %.2f Hz at full height' % (
            vmax, top['verified'][1]))
    listed = timings(edid, vics)
    kinds = {lb.split(' ')[0] for lb, _, _, _ in listed}
    if not {'dtd', 'cta_dtd', 'VIC'} <= kinds or 'std.0.refresh' not in edid:
        errs.append('R3 LISTED found timings of %s only: a renamed row would leave the check empty' % sorted(kinds))
    for label, pclk, ht, vt in listed:                                # R3
        v, h = F(pclk, ht * vt), F(pclk, ht)
        if not vmin <= v <= vmax:
            errs.append('R3 LISTED %s: V %.3f Hz outside the range %d-%d Hz' % (label, v, vmin, vmax))
        if not hmin <= h <= hmax:
            errs.append('R3 LISTED %s: H %.3f kHz outside the range %d-%d kHz' % (label, h / 1000, hmin // 1000,
                                                                                 hmax // 1000))
        if pclk > pmax or pclk > tmds:
            errs.append('R3 LISTED %s: pixel clock %.2f MHz above the range %d MHz or the max TMDS %d MHz' % (
                label, pclk / 1e6, pmax // 1000000, tmds // 1000000))
    n = 0
    while 'std.%d.refresh' % n in edid:
        r = num(edid, 'std.%d.refresh' % n)
        if num(edid, 'std.%d.h_active' % n) and not vmin <= r <= vmax:
            errs.append('R3 LISTED standard timing %d: %d Hz outside the range %d-%d Hz' % (n + 1, r, vmin, vmax))
        n += 1
    if not tmds <= pmax < tmds + 10000000:                             # R4
        errs.append('R4 TMDS   range pixel clock %d MHz is not the max TMDS %d MHz rounded up to 10 MHz' % (
            pmax // 1000000, tmds // 1000000))
    return errs


def mutated(rel, key, value):
    """a temporary root holding a copy of the panel file and the spec tables (and of what names the panel) with one value
    changed: a row of a table ('row/column' of the boards' own values), or 'part/line' of the panel file"""
    d = tempfile.mkdtemp(prefix='refresh_caps_')
    for r in (PANEL, UNITS, EDID, edid_values.MONITORS, VICS) + PAIR:
        os.makedirs(os.path.dirname(os.path.join(d, r)), exist_ok=True)
        shutil.copy(os.path.join(ROOT, r), os.path.join(d, r))
    p = os.path.join(d, rel)
    with open(p) as fh:
        lines = fh.readlines()
    hit, part, head = 0, '', []
    for i, ln in enumerate(lines):
        f = ln.split('\t')
        part = ln.strip()[1:-1] if ln.startswith('[') else part
        if rel == PANEL and '%s/%s' % (part, ln.split('=')[0].strip()) == key:
            lines[i] = '%s = %s\n' % (key.split('/')[1], value)
            hit += 1
        elif rel == edid_values.MONITORS and not ln.startswith('#'):
            head = head or ln.rstrip('\n').split('\t')
            if f[0] == key.split('/')[0]:
                f[head.index(key.split('/')[1])] = value
                lines[i] = '\t'.join(f)
                hit += 1
        elif f[0] == key and not ln.startswith('#'):
            f[1] = value
            lines[i] = '\t'.join(f)
            hit += 1
    with open(p, 'w') as fh:
        fh.writelines(lines)
    return d, hit


errs = chain_errors(ROOT, show=True)
for e in errs:
    print('     ' + e)
check(not errs, 'refresh ceiling chain of the real spec: link, tiers, EDID range and listed timings agree')
top, link_dclk, _ = tops(*panel_rows(ROOT))
check(top['verified'][1] < 66, 'tier 0 top at full height under 66 Hz (OF-HIREFRESH open: the bench edge is 65.5 Hz)')
check(link_dclk == 360000, 'eDP link ceiling 4 x 2.7 Gb/s at 24 bit = 360 MHz (link_training.md, BL-128)')

# (table, row, new value, the rules that must fire and no other, text one error must hold, what it shows)
MUTATIONS = (
    (EDID, 'range_v_max', '66', {'R2'}, 'range_v_max', 'EDID range 66 Hz above the tier 0 top'),
    (PANEL, 'limits experimental/pixel clock', '30 .. 380 MHz', {'R0'}, 'more than the firmware can count', 'experimental cap no image can count with'),
    (PANEL, 'connection/use lane speed', '1.62 Gb/s', {'R1'}, 'verified_dclk_max', 'link at the advertised 1.62 Gb/s under the tier caps'),
    (EDID, 'dtd.0.pclk_10khz', '26500', {'R3'}, 'dtd 1 2048x1536: pixel clock', 'DTD 1 at 265 MHz above the range'),
    (edid_values.MONITORS, 'pcb800869/max_tmds_5mhz', '39', {'R3'}, 'max TMDS 195 MHz', 'max TMDS 195 MHz under the 204.68 MHz DTD 1'),
    (EDID, 'range_pclk_10mhz', '28', {'R4'}, 'range pixel clock 280 MHz', 'range pixel clock two steps over the TMDS'),
    (EDID, 'std.0.refresh', '75', {'R3'}, 'standard timing 1: 75 Hz', 'standard timing 75 Hz above the range'),
    (EDID, 'cta_dtd.0.pclk_10khz', '0', set(), '', 'a CTA DTD left out is still consistent (control)'),
)
for rel, key, value, rules, text, what in MUTATIONS:
    d, hit = mutated(rel, key, value)
    try:
        m = chain_errors(d) if hit == 1 else ['row %s not found once' % key]
    except conf.ConfError as e:
        m = ['R0 FILE   %s' % e]
    finally:
        shutil.rmtree(d)
    ok = hit == 1 and {e[:2] for e in m} == rules and (not rules or any(text in e for e in m))
    if not ok:
        for e in m:
            print('     ' + e)
    check(ok, 'mutation %s: %s' % ('passes' if not rules else 'fails with %s only' % '+'.join(sorted(rules)), what))

# the range limits follow the panel's limits (design:edid-caps): a lower verified line-rate edge moves them
d, hit = mutated(PANEL, 'seen working/line rate', 'up to 95 kHz')
try:
    m, e = chain_errors(d), edid_rows(d)
finally:
    shutil.rmtree(d)
check(hit == 1 and not m and (e['range_v_max'], e['range_h_max']) == (61, 95),
      'a tier 0 line-rate edge of 95 kHz gives an EDID range of 61 Hz, 95 kHz: %d Hz, %d kHz' % (
          e['range_v_max'], e['range_h_max']))

print('%s: test_refresh_caps (%d failures)' % ('PASS' if fails == 0 else 'FAIL', fails))
sys.exit(1 if fails else 0)
