#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""toolchain.py SDCC_BIN [--files] [--store DIR] [--fresh]

Prints the toolchain id of the SDCC installation SDCC_BIN belongs to: SHA-256 over 'sdcc --version' and the
contents of every file a compile, assemble or link of this project reads (common.toolchain_files: sdcc, sdcpp and
its back end, sdas8051, sdld, the headers, the mcs51-large libraries). Part of every cache key and of the build
reuse key (tools/build_cache/README.md). --files lists those files. The id is kept in the cache store under the
files' stat signature (common.toolchain_id); --fresh hashes the files again (make FORCE_FULL=1)."""
import os, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import common as C

if len(sys.argv) < 2:
    raise SystemExit(__doc__)
if '--files' in sys.argv:
    print('\n'.join(C.toolchain_files(os.path.join(sys.argv[1], 'sdcc'))))
else:
    a = sys.argv
    store = a[a.index('--store') + 1] if '--store' in a else C.default_store()
    try:
        print(C.toolchain_id(a[1], store, '--fresh' in a))
    except OSError as e:
        # no SDCC here (a machine that only formats or runs host tools): one line, no id; make stops the build
        raise SystemExit('toolchain.py: no SDCC toolchain in %s (%s)' % (a[1], e.strerror))
