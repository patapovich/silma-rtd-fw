#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_image.py LINK_DIR NAME BUDGET_TOML [--marker ADDR=HEX] [--xram FIRST:LAST] [--debug 0|1] [--lab 0|1]
[--variant NAME] [--board NAME] [--obj DIR] [--layout l0|l1b] [--report OUT]

Linked-image gates of design:memory-map, design:build-gates on the linker outputs (NAME.map, NAME.noi, NAME.ihx):
  DATA      direct IRAM (register bank 0, DATA, bits, overlays) ends at or below budget [data] limit_end
            (0x80); IDATA variables (ISEG) lie in budget [idata] start..0xFF, above the stack (0x80 up to there)
  XRAM      the linker XRAM starts at the chip's window (--xram, default 0xE800:0xFCFF) with the paged XDATA page
            (PSEG, the PDATA objects: at most 256 bytes, inside the window's first page, which crt0 gives MPAGE),
            XSEG right after it, then XFRAME, the shared frames of tools/frame_overlay.py, where an image has them;
            together they fit budget [xram] and the window
  XABS      absolute XDATA objects lie in D700-DFFF and are all defined in xram_abs; nothing is linked in
            the DDC RAM window E000-E7FF or anywhere else below 0xE800
  NOINIT    no initialised RAM data: GSINIT*, GSFINAL, XINIT and XISEG are empty (crt0 runs no initialisers)
  SYMBOLS   no generic-pointer helpers, no string/memory library calls, no printf, no float, no banked calls
  BANK1     (docs/banking.md) bytes linked at 0x10000 and up lie in [areas] bank1_start..bank1_end and count against
            bank1_limit_bytes (warning at 85 %); BANK2 the same for bytes at 0x20000 and up (the OSD data bank,
            bank2_start..bank2_end, bank2_limit_bytes); BANK3 the same for bytes at 0x30000 and up (the
            second OSD data bank, bank3_start..bank3_end, bank3_limit_bytes); BANK4 the same for bytes at 0x40000 and up
            (the third OSD data bank, bank4_start..bank4_end, bank4_limit_bytes); BANK5 for bytes at 0x50000 and up
            (bank5_start..bank5_end = 0x58000-0x5EFFF, below the HDCP key sector); BANK6 at 0x60000 and up; BANK7 at
            0x70000 and up (flash bank 8 in layout l1b); bytes above the last code bank fail BANKS
  CODE      bank 0 (the resident image) ends below budget [code] limit_bytes. A DEBUG image (--debug 1) holds at most
            milestone_debug_bytes there, warning at 85 %. A release image has one limit for its code in all banks
            together, the number of its --board in [image.limit_bytes], warning [image] warn_below_bytes below it; the
            menu's pictures (PICTURES, sizes from the modules in --obj) are not counted, a board without a number has
            no such limit. A [[waiver]] row naming the --variant lets an image pass up to the row's cap as a WARN (the
            boot marker bytes, if the linker holds them, are not code)
  WAIVER    a [[waiver]] row fails when a second row names the same variant, when its cap is missing or at or
            below the limit of its image, when its expires_on date (YYYY-MM-DD) is past (today = $SILMA_GATE_TODAY,
            which must be an ISO date too), and when any row names no build variant (name of a board + -debug, -lab,
            -xtal), so a mistyped row cannot stay unchecked
  BOOTMARK  (--marker; spec/image.md BM1, BM3) the reserve symbol _silma_boot_marker (kernel/bootmark.s) is at ADDR,
            no relocatable code area covers ADDR..ADDR+len-1, and the linked image holds no byte there other than
            the marker bytes (tools/pack.py writes them; gate_bootmark.py checks the packed bank 0); no relocatable
            code area reaches into the marker's 4 KB sector at all and the linked image holds no byte in that
            sector but the marker, absolute areas included (decision 2026-12-06, refactor B1: the sector holds only
            the marker; code that does not fit below it goes to the area HICODE above it). --marker none (a chip that
            starts without one): the reserve symbol is not linked and address 0 holds a jump
  PANEL     (spec/edp/panel_block.md) the data of the panel (_panel, an object of the common area) start at budget [areas]
            main_end + 1, the block there has the head, the size and the sum that the image checks at its start, and
            nothing else is linked between its end and the boot marker's sector
  BLPWM     (spec/backlight.md "Release slice") the backlight PWM (isr_timer1, bl_pwm_*) in a LAB image or a
            crystal-clock image (--variant ending in -xtal)
  LAB       (spec/edp/lab.md, build rules; rules M1A.LABOPT, M1A.LAB) a LAB image (--lab 1) that is not a DEBUG
            build, or whose image name (--variant) lacks '-debug' or '-lab', so it can never be taken for the
            release image; an image without LAB (--lab 0) that holds any LAB code or table (a symbol _lab_*: the LAB
            module svc/svc_lab.c, the AUX probe, lab_tab)
Exit 1 on any failure.
"""
import binascii, datetime, glob, os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import layout_view  # noqa: E402

try:
    import tomllib
except ImportError:          # Python < 3.11
    tomllib = None

BANNED = re.compile(r'^(__?gptr\w*|_mem\w+|_str\w+|_printf\w*|_sprintf\w*|_puts|_malloc|_free|___fs\w+|___fl\w+|'
                    r'__sdcc_banked_\w+|_atof|_ato[il]|sdcc_atomic_\w+|___sdcc_atomic\w*)$')


LJMP = 0x02                         # opcode of the reset vector's jump
XRAM_DEFAULT = '0xE800:0xFCFF'     # without --xram: the RL6492 window (spec/chip/rl6492/boot.tsv)
# the modules tools/gen_osd_page.py makes: tiles, letters and lines of the menu's pages, no code
PICTURES = re.compile(r'(^|_)ip_osd_osd_(tiles|pool\d*|letters|linetab)\.rel$')
CODE_AREA = re.compile(r'^A (HOME|CSEG|CONST|HICODE|HICONST|BANK\d) size ([0-9A-F]+)', re.M)


def picture_bytes(obj):
    """bytes of the menu's pictures in the image whose linked modules are in the folder @obj"""
    size = 0
    for f in sorted(os.listdir(obj)):
        if PICTURES.search(f):
            with open(os.path.join(obj, f), errors='replace') as fh:
                size += sum(int(n, 16) for _, n in CODE_AREA.findall(fh.read()))
    return size


def areas(mapf):
    out = {}
    lines = open(mapf, errors='replace').read().split('\n')
    for k, ln in enumerate(lines):
        if ln.startswith('Area') and k + 2 < len(lines):
            m = re.match(r'^(\S+)\s+([0-9A-F]{8})\s+([0-9A-F]{8})\s+=\s+(\d+)\. bytes \(([^)]*)\)', lines[k + 2])
            if m:
                name = m.group(1)
                a, s = int(m.group(2), 16), int(m.group(3), 16)
                prev = out.get(name)
                if prev is None or s > prev[1]:
                    out[name] = (a, s, m.group(5))
    return out


def map_symbols(mapf):
    """symbol -> (area, address, module) from the map's per-area symbol listings"""
    out = {}
    lines = open(mapf, errors='replace').read().split('\n')
    area = None
    for k, ln in enumerate(lines):
        if ln.startswith('Area') and k + 2 < len(lines):
            m = re.match(r'^(\S+(?:\s\S+)?)\s+[0-9A-F]{8}\s', lines[k + 2])
            area = lines[k + 2].split()[0] if lines[k + 2].strip() else None
            if lines[k + 2].startswith('.  .ABS.'):
                area = '.ABS.'
            continue
        m = re.match(r'^\s*(?:[CDIX]:)?\s*([0-9A-F]{8})\s+(\S+)\s+(\S+)\s*$', ln)
        if m and area:
            out[m.group(2)] = (area, int(m.group(1), 16), m.group(3))
    return out


def ihx_mem(path):
    mem, base = {}, 0
    for ln in open(path):
        ln = ln.strip()
        if not ln.startswith(':'):
            continue
        b = bytes.fromhex(ln[1:])
        n, a, t = b[0], (b[1] << 8) | b[2], b[3]
        if t == 0:
            for i in range(n):
                mem[base + a + i] = b[4 + i]
        elif t == 4:
            base = ((b[4] << 8) | b[5]) << 16
        elif t == 1:
            break
    return mem


def noi_defs(path):
    out = {}
    if os.path.exists(path):
        for ln in open(path, errors='replace'):
            m = re.match(r'^DEF\s+(\S+)\s+0x([0-9A-Fa-f]+)', ln)
            if m:
                out[m.group(1)] = int(m.group(2), 16)
    return out


def waiver_errors(rows, variant, mb):
    """Return the failures of the [[waiver]] rows that name @variant: one row at most, an integer cap above the
    limit @mb of that image, and an ISO date expires_on that is not past (today = $SILMA_GATE_TODAY or the clock),
    so a TEMPORARY waiver cannot outlive its stage unnoticed."""
    errs = []
    if len(rows) > 1:
        errs.append('WAIVER   %d [[waiver]] rows name %s: one row per variant' % (len(rows), variant))
    for w in rows:
        cap = w.get('cap')
        if not isinstance(cap, int) or not mb or cap <= mb:
            errs.append('WAIVER   %s: cap %r must be an integer above the limit %r' % (variant, cap, mb))
        exp = w.get('expires_on')
        try:
            end = datetime.date.fromisoformat(str(exp))
        except ValueError:
            errs.append('WAIVER   %s: expires_on %r must be an ISO date (YYYY-MM-DD)' % (variant, exp))
            continue
        try:
            today = datetime.date.fromisoformat(os.environ.get('SILMA_GATE_TODAY') or datetime.date.today().isoformat())
        except ValueError:
            errs.append('WAIVER   %s: SILMA_GATE_TODAY %r must be an ISO date (YYYY-MM-DD)' % (
                variant, os.environ.get('SILMA_GATE_TODAY')))
            continue
        if today > end:
            errs.append('WAIVER   %s: the TEMPORARY waiver expired on %s (%s): remove it or shrink the image' % (
                variant, end, w.get('expires', '?')))
    return errs


def waiver_variant_errors(rows, root):
    """Return a failure for every [[waiver]] row whose variant is no build name: a board of @root/hw/boards/ with
    the build's suffixes in Makefile order (-debug, -lab, -xtal). The image gate checks the rows of its own
    variant only, so a typo would leave a row that no build ever checks or expires."""
    boards = {os.path.basename(f)[:-len('.conf')] for f in glob.glob(os.path.join(root, 'hw', 'boards', '*.conf'))}
    errs = []
    for w in rows:
        v = str(w.get('variant'))
        m = re.match(r'^(.+?)(-debug)?(-lab)?(-xtal)?$', v)
        if not m or m.group(1) not in boards:
            errs.append('WAIVER   [[waiver]] variant %r is no build variant (board + -debug, -lab, -xtal): '
                        'no build would check it' % v)
    return errs


def main():
    argv = sys.argv[1:]
    opt = lambda k: argv[argv.index(k) + 1] if k in argv else None
    report, marker = opt('--report'), opt('--marker')
    debug, lab, variant = opt('--debug') == '1', opt('--lab') == '1', opt('--variant')
    a = [x for i, x in enumerate(argv) if not x.startswith('--') and (i == 0 or not argv[i - 1].startswith('--'))]
    link, name, budget_p = a[0], a[1], a[2]
    if tomllib is None:
        sys.exit('gate_image: Python 3.11+ (tomllib) needed')
    mapf = os.path.join(link, name + '.map')
    layout = layout_view.layout_arg(argv)      # an l1b link on its L0 addresses (layout_view.py)
    budget = layout_view.budget_of(tomllib.load(open(budget_p, 'rb')), layout)
    ar = {k: (layout_view.logical(v[0], layout) if 'CODE' in v[2].split(',') else v[0], v[1], v[2])
          for k, v in areas(mapf).items()}
    syms = {k: (v[0], layout_view.logical(v[1], layout) if v[0] in ar and 'CODE' in ar[v[0]][2].split(',') else v[1], v[2])
            for k, v in map_symbols(mapf).items()}
    errs, warns, info = [], [], []

    # DATA
    end = 0
    for nm in ('REG_BANK_0', 'REG_BANK_1', 'REG_BANK_2', 'REG_BANK_3', 'DSEG', 'OSEG', 'BSEG_BYTES', 'BIT_BANK',
               'IABS', 'DABS'):
        if nm in ar and ar[nm][1]:
            end = max(end, ar[nm][0] + ar[nm][1])
    lim = int(str(budget['data']['limit_end']), 0) if isinstance(budget['data']['limit_end'], str) else budget['data']['limit_end']
    if end > lim:
        errs.append('DATA     direct IRAM ends at 0x%02X, limit 0x%02X' % (end, lim))
    ia, isz = ar.get('ISEG', (0, 0, ''))[:2]
    istart = budget.get('idata', {}).get('start')
    istart = int(str(istart), 0) if istart is not None else None
    if isz and (istart is None or ia < istart or ia + isz > 0x100):
        errs.append('DATA     ISEG 0x%02X-0x%02X (%d bytes) is not inside budget [idata] start..0xFF (%s): IDATA '
                    'variables would sit in the stack' % (ia, ia + isz - 1, isz,
                                                          'none' if istart is None else '0x%02X' % istart))
    info.append('DATA     IRAM used up to 0x%02X (limit 0x%02X); IDATA %d bytes' % (end, lim, isz))

    # XRAM: the paged XDATA page (PSEG) first, at the start of the chip's window, inside one page (crt0 gives
    # MPAGE that page), XSEG after it
    xf, xl = (int(x, 0) for x in (opt('--xram') or XRAM_DEFAULT).split(':'))
    xlim = min(budget['xram']['limit_bytes'], xl + 1 - xf)
    pa, ps = ar.get('PSEG', (xf, 0, ''))[:2]
    if ps and pa != xf:
        errs.append('XRAM     PSEG (paged XDATA) at 0x%04X, expected 0x%04X' % (pa, xf))
    if ps > 0x100:
        errs.append('XRAM     PSEG (paged XDATA) %d bytes, more than one 256-byte page' % ps)
    xa, xs = ar.get('XSEG', (xf + ps, 0, ''))[:2]
    if xs and xa != xf + ps:
        errs.append('XRAM     XSEG at 0x%04X, expected 0x%04X (0x%04X + PSEG %d bytes)' % (xa, xf + ps, xf, ps))
    # the frames of the functions at shared places (tools/frame_overlay.py) behind XSEG; no such area in other images
    fa, fs = ar.get('XFRAME', (xf + ps + xs, 0, ''))[:2]
    if fs and fa != xf + ps + xs:
        errs.append('XRAM     XFRAME at 0x%04X, expected 0x%04X (behind XSEG)' % (fa, xf + ps + xs))
    xt = ps + xs + fs
    names = 'PSEG + XSEG' + (' + XFRAME' if fs else '')
    if xt > xlim:
        errs.append('XRAM     %s %d bytes, limit %d' % (names, xt, xlim))
    if xt > 0.85 * xlim:
        warns.append('XRAM     %s %d bytes is above 85 %% of %d' % (names, xt, xlim))
    info.append('XRAM     PSEG 0x%04X + %d bytes, XSEG 0x%04X + %d bytes%s (limit %d)' % (
        pa, ps, xa, xs, ', XFRAME 0x%04X + %d bytes' % (fa, fs) if fs else '', xlim))

    # XABS: absolute XDATA symbols (Silma uses __at only for SFRs and XDATA objects)
    n_abs = 0
    for s_, (ar_, addr, mod) in sorted(syms.items(), key=lambda x: x[1][1]):
        if ar_ in ('XSEG', 'PSEG', 'XFRAME'):
            a0, n0 = {'XSEG': (xa, xs), 'PSEG': (pa, ps), 'XFRAME': (fa, fs)}[ar_]
            if not (a0 <= addr < a0 + max(n0, 1)):
                errs.append('XRAM     %s at 0x%04X lies outside %s' % (s_, addr, ar_))
            continue
        if ar_ != '.ABS.' or addr < 0x100:
            continue
        n_abs += 1
        if 0xE000 <= addr <= 0xE7FF:
            errs.append('XABS     %s at 0x%04X (%s) lies in the DDC RAM window E000-E7FF' % (s_, addr, mod))
        elif not (0xD700 <= addr <= 0xDFFF):
            errs.append('XABS     %s at 0x%04X (%s) lies outside D700-DFFF' % (s_, addr, mod))
        elif mod != 'xram_abs':
            errs.append('XABS     %s at 0x%04X is defined in %s, not in xram_abs' % (s_, addr, mod))
    info.append('XABS     %d absolute XDATA objects, all in D700-DFFF' % n_abs)

    # NOINIT
    for nm in ('GSINIT', 'GSINIT0', 'GSINIT1', 'GSINIT2', 'GSINIT3', 'GSINIT4', 'GSINIT5', 'GSFINAL', 'XINIT', 'XISEG'):
        if ar.get(nm, (0, 0, ''))[1]:
            errs.append('NOINIT   area %s holds %d bytes: initialised RAM data (crt0 runs no initialisers)' % (nm, ar[nm][1]))

    # SYMBOLS
    for s_ in sorted(syms):
        if BANNED.match(s_):
            errs.append('SYMBOLS  %s is linked (%s)' % (s_, syms[s_][2]))

    # BLPWM: the backlight PWM runs in release and DEBUG images with the RUN clock, never in LAB or crystal-clock
    # images (spec/backlight.md "Release slice", rule BLD.PIN)
    blsyms = sorted(s_ for s_ in syms if s_ == '_isr_timer1' or s_.startswith('_bl_pwm_'))
    if blsyms and (lab or (variant is not None and variant.endswith('-xtal'))):
        errs.append('BLPWM    backlight PWM code (%s) in a LAB or crystal-clock image' % ', '.join(blsyms))
    info.append('BLPWM    %s' % ('backlight PWM linked' if blsyms else 'no backlight PWM in this image'))
    # LAB: a LAB image is a DEBUG image under its own name; every other image holds no LAB symbol
    labsyms = sorted(s_ for s_ in syms if s_.startswith('_lab_'))
    if lab:
        if not debug:
            errs.append('LAB      a LAB image (SILMA_LAB=1) must be a DEBUG build (DEBUG=1): never a release image')
        if variant is None or '-debug' not in variant or '-lab' not in variant:
            errs.append('LAB      LAB image name %r: it must carry -debug and -lab, never the release name' % variant)
        if not labsyms:
            errs.append('LAB      --lab 1 but the image has no LAB symbol (the LAB module is not linked)')
        info.append('LAB      LAB image %s: %d LAB symbols' % (variant, len(labsyms)))
    else:
        for s_ in labsyms:
            errs.append('LAB      %s is linked (%s) in an image without LAB' % (s_, syms[s_][2]))
        info.append('LAB      no LAB symbol in this image')

    # BOOTMARK
    mem = {layout_view.logical(x, layout): v for x, v in ihx_mem(os.path.join(link, name + '.ihx')).items()}
    mk = set()
    if marker == 'none':
        if '_silma_boot_marker' in noi_defs(os.path.join(link, name + '.noi')):
            errs.append('BOOTMARK the reserve symbol _silma_boot_marker is linked for a chip without a boot marker')
        if mem.get(0) != LJMP:
            errs.append('BOOTMARK no jump at address 0: a chip without a boot marker runs what bank 0 starts with')
        info.append('BOOTMARK none: the chip starts at address 0 of bank 0')
    elif marker:
        maddr, mb = int(marker.split('=')[0], 0), bytes.fromhex(marker.split('=')[1])
        mk = set(range(maddr, maddr + len(mb)))
        lo, hi = maddr, maddr + len(mb)
        d = noi_defs(os.path.join(link, name + '.noi')).get('_silma_boot_marker')
        if d != maddr:
            errs.append('BOOTMARK reserve symbol _silma_boot_marker %s, expected at 0x%04X (kernel/bootmark.s, BM1)' % (
                'not linked' if d is None else 'at 0x%04X' % d, maddr))
        for nm, (aa, ss, fl) in sorted(ar.items()):
            f = fl.split(',')
            if 'CODE' in f and 'REL' in f and ss and aa < hi and lo < aa + ss:
                errs.append('BOOTMARK code area %s 0x%04X-0x%04X covers the boot marker 0x%04X-0x%04X (BM1)' % (
                    nm, aa, aa + ss - 1, lo, hi - 1))
        linked = [mem.get(x) for x in range(lo, hi)]
        if any(x is not None for x in linked) and linked != list(mb):
            errs.append('BOOTMARK the linked image holds %s at 0x%04X: only nothing or the marker %s may be there (BM2)' % (
                ' '.join('--' if x is None else '%02X' % x for x in linked), lo, mb.hex(' ').upper()))
        slo = lo - lo % 0x1000
        for nm, (aa, ss, fl) in sorted(ar.items()):
            f = fl.split(',')
            if 'CODE' in f and 'REL' in f and ss and aa < slo + 0x1000 and slo < aa + ss:
                errs.append('BOOTMARK code area %s 0x%04X-0x%04X reaches into the marker sector 0x%04X-0x%04X (decision '
                            '2026-12-06: the sector holds only the marker)' % (nm, aa, aa + ss - 1, slo, slo + 0xFFF))
        # B1: no linked byte anywhere in the marker sector but the marker itself (absolute areas included)
        held = sorted(x for x in mem if slo <= x < slo + 0x1000 and x not in mk)
        if held:
            errs.append('BOOTMARK the linked image holds %d byte(s) in the marker sector 0x%04X-0x%04X (first at 0x%04X): '
                        'only the marker %s may be there (BM1)' % (len(held), slo, slo + 0xFFF, held[0],
                                                                    mb.hex(' ').upper()))
        rel_end = max([aa + ss for nm, (aa, ss, fl) in ar.items() if 'CODE' in fl.split(',') and 'REL' in fl.split(',')
                       and aa < lo] + [0])
        info.append('BOOTMARK 0x%04X-0x%04X reserved for %s (%s); relocatable code below it ends at 0x%04X' % (
            lo, hi - 1, mb.hex(' ').upper(), 'linked bytes' if any(x is not None for x in linked) else 'written by the packer',
            rel_end))

    # PANEL: the block of the panel's data; the learner has the panel in RAM and none in its image
    at = noi_defs(os.path.join(link, name + '.noi')).get('_panel')
    want = budget['areas']['main_end'] + 1
    if at is None or at >= 0x8000:
        info.append('PANEL    no data of a panel in the common area')
    else:
        blk = [mem.get(x) for x in range(want, 0x7000)]
        size = blk[3] or 0
        body, rest = blk[:size], [want + i for i in range(size, len(blk)) if blk[i] is not None]
        if at != want:
            errs.append('PANEL    the data of the panel start at 0x%04X, expected 0x%04X' % (at, want))
        elif size < 6 or None in body or bytes(body[:2]) != b'SP' or \
                binascii.crc_hqx(bytes(body[:-2]), 0xFFFF) != body[-2] | body[-1] << 8:
            errs.append('PANEL    the block at 0x%04X has no good head, size and sum: the image would keep the panel dark' % want)
        elif rest:
            errs.append('PANEL    %d byte(s) linked behind the block of the panel (first at 0x%04X)' % (len(rest), rest[0]))
        else:
            info.append('PANEL    0x%04X-0x%04X, the data of the panel, sum %04X' % (want, want + size - 1, body[-2] | body[-1] << 8))

    # CODE: bank 0 (the resident image) against the variant budget and the bank 0 limit; bank 1 (flash 0x10000 up,
    # docs/banking.md, 23:59) against its own budget and its area [bank1_start, bank1_end]
    # bank 2 = the OSD data bank (flash 0x20000 up, docs/banking.md "Bank 2") the same way with its own budget,
    # bank 3 (the second OSD data bank, flash 0x30000 up, "Bank 3") and bank 4 (the third, 0x40000 up, "Bank 4") too
    # bank 5 ("Bank 5") the same; its area ends at bank5_end = 0x5EFFF, below the board's HDCP key sector 0x5F000;
    # bank 6 (M3, flash 0x60000 up, "Bank 6") too; bank 7 (growth, flash 0x70000 up, "Bank 7"; an l1b link's
    # flash bank 8, here on its L0 address) too
    top_bank = 7
    for n in range(1, top_bank + 1):
        bn = sorted(x for x in mem if n * 0x10000 <= x < (n + 1) * 0x10000)
        tag = 'BANK%d   ' % n
        if not bn:
            info.append('%s no bank %d bytes in this image' % (tag, n))
            continue
        bs, be = budget['areas']['bank%d_start' % n], budget['areas']['bank%d_end' % n]
        blim = budget['code']['bank%d_limit_bytes' % n]
        out = [x for x in bn if not bs <= x <= be]
        if out:
            errs.append('%s %d byte(s) outside 0x%05X-0x%05X (first at 0x%05X)' % (tag, len(out), bs, be, out[0]))
        if len(bn) > blim:
            errs.append('%s %d bytes exceed the bank %d budget of %d' % (tag, len(bn), n, blim))
        elif len(bn) > 0.85 * blim:
            warns.append('%s %d bytes is above 85 %% of the bank %d budget %d' % (tag, len(bn), n, blim))
        info.append('%s 0x%05X-0x%05X, %d bytes (%.1f %% of the bank %d budget %d, %s)' % (
            tag, bn[0], bn[-1], len(bn), 100.0 * len(bn) / blim, n, blim, budget['code'].get('bank%d_source' % n, '')))
    past = [x for x in mem if x >= (top_bank + 1) * 0x10000]
    if past:
        errs.append('BANKS    %d byte(s) above code bank %d (first at 0x%05X)' % (len(past), top_bank, min(past)))
    code = [x for x in mem if x not in mk and x < 0x10000]
    top = max(code) if code else -1
    size = len(code)                # bytes held (code areas may sit apart: HICODE above the marker sector)
    if size > budget['code']['limit_bytes']:
        errs.append('CODE     image ends at 0x%04X: %d bytes, limit %d' % (top, size, budget['code']['limit_bytes']))
    # the limit of the kind of image (budget.toml): DEBUG images (LAB or not) their bytes in bank 0, release images the
    # code of all banks together; a [[waiver]] row lets its variant pass up to cap with a WARN
    if debug:
        mb, held, mname = budget['code'].get('milestone_debug_bytes'), size, 'DEBUG bank 0'
        warn_at = int(0.85 * mb) if mb else 0
        warn_say = 'above 85 % of'
    else:
        pictures = picture_bytes(opt('--obj')) if opt('--obj') else 0
        mb, held = budget['image']['limit_bytes'].get(opt('--board')), len([x for x in mem if x not in mk]) - pictures
        mname, warn_at = 'whole release image', (mb or 0) - budget['image']['warn_below_bytes']
        warn_say = 'less than %d bytes below' % budget['image']['warn_below_bytes']
        info.append('CODE     whole image %d bytes of code and %d of the menu\'s pictures, %s' % (held, pictures,
                    '%.1f %% of the limit %d of the board %s (%d free)' % (100.0 * held / mb, mb, opt('--board'), mb - held) if mb else
                    'no limit: budget.toml [image.limit_bytes] has no row for the board %s' % opt('--board')))
    wv = [w for w in budget.get('waiver', []) if w.get('variant') == variant]
    werrs = waiver_errors(wv, variant, mb)
    werrs += waiver_variant_errors(budget.get('waiver', []), os.path.dirname(os.path.abspath(budget_p)))
    errs += werrs
    w = wv[0] if len(wv) == 1 and not werrs else None
    if mb:
        if held > mb and w and held <= w['cap']:
            warns.append('CODE     %d bytes exceed the %s budget of %d under the TEMPORARY waiver (cap %d, '
                         'expires %s, %s): %s' % (held, mname, mb, w['cap'], w['expires_on'],
                                                  w.get('expires', '?'), w.get('reason', '')))
        elif held > mb and w:
            errs.append('CODE     %d bytes exceed the %s budget of %d and the waiver cap %d' % (held, mname, mb, w['cap']))
        elif held > mb:
            errs.append('CODE     %d bytes exceed the %s budget of %d' % (held, mname, mb))
        elif held > warn_at:
            warns.append('CODE     %d bytes is %s the %s budget %d' % (held, warn_say, mname, mb))
    if top >= budget['code']['limit_bytes']:
        errs.append('CODE     image reaches 0x%04X, bank 0 limit 0x%04X' % (top, budget['code']['limit_bytes']))
    if 'HICODE' in ar and ar['HICODE'][1]:
        info.append('CODE     area HICODE 0x%04X-0x%04X (%d bytes, above the marker sector)' % (
            ar['HICODE'][0], ar['HICODE'][0] + ar['HICODE'][1] - 1, ar['HICODE'][1]))
    info.append('CODE     bank 0 0x0000-0x%04X, %d bytes (%s%.1f %% of bank 0 limit %d)' % (
        top, size, '%.1f %% of %s budget %d, ' % (100.0 * size / mb, mname, mb) if debug and mb else '',
        100.0 * size / budget['code']['limit_bytes'], budget['code']['limit_bytes']))

    out = ['FAIL ' + e for e in errs] + ['WARN ' + w for w in warns] + ['INFO ' + i for i in info]
    if report:
        open(report, 'w').write('\n'.join(out) + '\n')
    for l in out:
        print(l)
    print('# gate_image: %d failures, %d warnings' % (len(errs), len(warns)))
    sys.exit(1 if errs else 0)


if __name__ == '__main__':
    main()
