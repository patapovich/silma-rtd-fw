#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""gate_cleanroom.py REPO_ROOT [--allow FILE]

Clean-room and publication lint of every file of the repository (except .git and build/):
  always (public checks)
    PRIVATE-PATH   absolute paths of a home or root directory, or of a temporary work area
    PRIVATE-IP     private IPv4 addresses (10/8, 172.16/12, 192.168/16)
    TERM           a word on the project's blocked list (stored as SHA-256 hashes only)
    VENDORREF      the word for a vendor's development kit in spec/ or in firmware code (README, CONTRIBUTING, docs/
                   and the rules may state the policy): a fact from there carries an opaque tag
    SPDX           a source file (.c .h .s .py .sh .mk Makefile) without an SPDX-License-Identifier line
  with the private index (environment variable SILMA_CLEANROOM_INDEX = a directory made by cleanroom_index.py)
    IDENT          a code-shaped identifier (cleanroom_tok.code_shaped: underscore, digit or camelCase) of the
                   protected sources appears in Silma code or comments (spec/ excluded: facts name registers and
                   source files by their tags). Plain words are never compared: an index built from commented
                   sources holds most of the English language. Register names are facts (refactor decision
                   SC-17): an identifier that is a register or field name of spec/chip/*/regs.tsv (columns
                   key and field, any case) or a name generated from a row (tools/gen_regs.py: P9D_63,
                   MCU_FFEA_CLR_WDT, ... and their suffixes) passes; vendor function and file names never do
    NGRAM6         six consecutive tokens equal a sequence of the protected sources (spec/ included)
  Without the index the private checks are skipped with a warning (the public CI has no index).
--allow FILE: 'IDENT name' or 'NGRAM6 path' lines for audited exceptions (reason after '#').
Exit 1 on any finding, and when no file was read (NOFILES).
"""
import hashlib, os, re, subprocess, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cleanroom_tok as T

BLOCKED = {
    '24fe314859c44d145ef5fb2d41df985f934464cdf7c62446a27cad988c75f55e',
    'eabfed31121d5c43be1c4078d3d89ef7d87d2d5d05146e896e0c380ab70c91a7',
    'a47eaa72e7c567860abc50371606463a62705b7ad679396497e6b2f156810b75',
}
PRIV_PATH = re.compile(r'(?<![\w.])/(?:home/[a-z]|root/)')
PRIV_IP = re.compile(r'\b(?:10\.\d{1,3}|172\.(?:1[6-9]|2\d|3[01])|192\.168)\.\d{1,3}\.\d{1,3}\b')
VENDORREF = re.compile(r'\bSDK\b', re.I)
VENDORREF_DIRS = ('spec/', 'chip/', 'board/', 'panel/', 'kernel/', 'hal/', 'ip/', 'lib/', 'svc/', 'port/')
SRC_EXT = ('.c', '.h', '.s', '.py', '.sh', '.mk', '.pl')
TEXT_EXT = SRC_EXT + ('.md', '.tsv', '.toml', '.lock', '.txt', '.json', '.hex', '', '.cfg', '.conf', '.filter',
                      '.checkpatch')


def files(root):
    """git's tracked and untracked-not-ignored files, or a walk where the tree has no .git of its own: a tree inside
    another repository would get that repository's list, empty when it ignores the folder"""
    try:
        if not os.path.exists(os.path.join(root, '.git')):
            raise OSError('no work tree')
        out = subprocess.run(['git', '-C', root, 'ls-files', '-co', '--exclude-standard'], capture_output=True, text=True,
                             check=True).stdout.split('\n')
        return sorted(f for f in out if f and not f.startswith('build/'))
    except (OSError, subprocess.CalledProcessError):
        res = []
        for r, ds, fs in os.walk(root):
            ds[:] = [d for d in ds if d not in ('.git', 'build')]
            for f in fs:
                res.append(os.path.relpath(os.path.join(r, f), root))
        return sorted(res)


def words(text):
    w = [x.lower() for x in re.findall(r'[A-Za-z]+', text)]
    return set(w) | {a + ' ' + b for a, b in zip(w, w[1:])} | {a + b for a, b in zip(w, w[1:])}


def register_facts(root):
    """(names, prefixes): register and field names of spec/chip/*/regs.tsv in lower case, and the generated C names
    of every row (register and field macro bases); an identifier is a register fact when it is one of the names or
    a generated base followed by '_' and a suffix"""
    import csv, glob
    names, bases = set(), set()
    for p in glob.glob(os.path.join(root, 'spec', 'chip', '*', 'regs.tsv')):
        for r in csv.DictReader(open(p, newline=''), delimiter='\t'):
            for v in (r.get('field') or '',):
                for part in v.split('.'):
                    if part:
                        names.add(part.lower())
            k = r.get('key') or ''
            c = re.sub(r'\[([0-9A-Fa-fx]+)\]', lambda m: '_I' + m.group(1).upper().replace('0X', ''), k)
            c = re.sub(r'[^A-Za-z0-9]+', '_', c).strip('_').upper()
            if c:
                bases.add(c)
            try:
                a = int(r.get('addr') or '', 16)
            except ValueError:
                continue
            pg = r.get('page') or ''
            if pg == 'SFR':
                names.add(k.split('.')[1].lower())
                bases.add('SFR_' + re.sub(r'[^A-Za-z0-9]+', '_', k.split('.')[1]).upper())
            elif pg == 'MCU':
                bases.add('MCU_%04X' % a)
            elif pg != 'XDATA':
                bases.add('P%s_%02X' % (pg.upper(), a & 0xFF) + ('_I%02X' % int(r['port'], 16) if r.get('port') else ''))
    return names, bases


def is_fact(i, names, bases):
    if i.lower() in names or i in bases:
        return True
    k = i.find('_')
    while k > 0:
        if i[:k] in bases:
            return True
        k = i.find('_', k + 1)
    return False


def main():
    args = sys.argv[1:]
    allow_p = args[args.index('--allow') + 1] if '--allow' in args else None
    root = [x for i, x in enumerate(args) if not x.startswith('--') and (i == 0 or args[i - 1] != '--allow')][0]
    allow = set()
    if allow_p and os.path.exists(allow_p):
        for ln in open(allow_p):
            ln = ln.split('#', 1)[0].strip()
            if ln:
                allow.add(tuple(ln.split(None, 1)))
    idx = os.environ.get('SILMA_CLEANROOM_INDEX')
    ids = grams = None
    if idx:
        try:
            ids = {i for i in open(os.path.join(idx, 'identifiers.txt')).read().split() if T.code_shaped(i)}
            grams = set(open(os.path.join(idx, 'ngrams6.txt')).read().split())
        except OSError as e:
            print('WARN  SILMA_CLEANROOM_INDEX=%s cannot be read (%s): private checks skipped' % (idx, e))
            ids = grams = None
    else:
        print('WARN  SILMA_CLEANROOM_INDEX not set: identifier and 6-gram checks skipped (public checks only)')
    errs = []
    n = 0
    nfact = 0
    fnames, fbases = register_facts(root) if ids is not None else (set(), set())
    for rel in files(root):
        p = os.path.join(root, rel)
        base = os.path.basename(rel)
        ext = os.path.splitext(base)[1]
        if ext not in TEXT_EXT and base != 'Makefile':
            continue
        try:
            text = open(p, encoding='utf-8', errors='replace').read()
        except OSError:
            continue
        n += 1
        for no, ln in enumerate(text.split('\n'), 1):
            if PRIV_PATH.search(ln):
                errs.append('PRIVATE-PATH %s:%d' % (rel, no))
            if PRIV_IP.search(ln):
                errs.append('PRIVATE-IP   %s:%d' % (rel, no))
            if rel.startswith(VENDORREF_DIRS) and VENDORREF.search(ln):
                errs.append('VENDORREF    %s:%d' % (rel, no))
        for w in words(text):
            if hashlib.sha256(w.encode()).hexdigest() in BLOCKED:
                errs.append('TERM         %s: a blocked term' % rel)
                break
        if (ext in SRC_EXT or base == 'Makefile') and 'SPDX-License-Identifier:' not in text[:400]:
            errs.append('SPDX         %s: no SPDX-License-Identifier in the first lines' % rel)
        if ids is not None and not rel.startswith('spec/'):
            for i in sorted(i for i in T.identifiers(text) & ids if T.code_shaped(i)):
                if is_fact(i, fnames, fbases):
                    nfact += 1
                elif ('IDENT', i) not in allow:
                    errs.append('IDENT        %s: %s' % (rel, i))
        if grams is not None and ('NGRAM6', rel) not in allow:
            hit = T.ngrams(text) & grams
            if hit:
                errs.append('NGRAM6       %s: %d six-token sequences of the protected sources' % (rel, len(hit)))
    if n == 0:
        errs.append('NOFILES      %s: no file read' % root)
    for e in errs:
        print(e)
    print('# gate_cleanroom: %d files, index %s, %d findings%s' % (
        n, 'used' if ids is not None else 'absent', len(errs),
        ', %d register-name facts passed' % nfact if ids is not None else ''))
    sys.exit(1 if errs else 0)


if __name__ == '__main__':
    main()
