# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""layout_view.py - the link gates' view of a LAYOUT=l1b build (spec/update/layout.md UP.R.LINK, UP.R.GATE).

An l1b link is the layout L0 link one bank up: the main area stays at 0x0000-0x6FFF (the common area of every bank),
HICODE lies at 0x18000-0x1FDFF instead of 0x8000-0xFDFF and code bank N at bank N + 1. The link gates (gate_xbank,
gate_image, gate_memory) check an l1b build on its L0 addresses: logical(address) takes every code address at or
above 0x18000 down by one bank, so HICODE is resident again and code bank N is bank N, and the L0 rules and budgets
apply unchanged, but for the code banks: in l1b every one is whole, bank 5 included, and may begin at 0x7000
(UP.R.LOW); budget_of() takes their ranges from the budget's tables areas_l1b and code_l1b. No linked byte may lie at
0x10000-0x17FFF in l1b (the home bank's common area copy is the packer's, tools/pack.py --layout l1b): logical()
refuses it.
"""
import sys

BANK = 0x10000
LAYOUTS = ('l0', 'l1b')
L1B_HOME_BANK = 1        # the image's home bank in l1b: always 1 (bank 0 is the loader's; Makefile HOME_BANK)


def layout_arg(argv):
    """the value after --layout in argv (default l0); exits on another value"""
    v = argv[argv.index('--layout') + 1] if '--layout' in argv else 'l0'
    if v not in LAYOUTS:
        sys.exit('--layout %r: one of %s (spec/update/layout.md)' % (v, ', '.join(LAYOUTS)))
    return v


def logical(addr, layout):
    """the layout L0 address of a code address of a `layout` link"""
    if layout == 'l0' or addr < BANK:
        return addr
    if addr < BANK + 0x8000:
        sys.exit('layout l1b: a linked code byte at 0x%05X, in the low half of the home bank (UP.R.LINK: the main area is '
                 'linked at 0x0000-0x6FFF, HICODE at 0x18000)' % addr)
    return addr - BANK


def budget_of(budget, layout):
    """the budget (budget.toml as a dict) for a `layout` link: in l1b the rows of [areas_l1b] and [code_l1b] in place of
    those of [areas] and [code]"""
    if layout == 'l0':
        return budget
    out = dict(budget)
    for t in ('areas', 'code'):
        new = budget.get(t + '_l1b', {})
        bad = sorted(k for k in new if k not in budget.get(t, {}))
        if bad:
            sys.exit('budget: [%s_l1b] %s is not in [%s]' % (t, ', '.join(bad), t))
        out[t] = dict(budget.get(t, {}), **new)
    return out
