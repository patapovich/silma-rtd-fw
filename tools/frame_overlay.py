#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""frame_overlay.py --in DIR --out DIR --allow FILE --as SDAS8051 --inc DIR --lib FILE [--jobs N] MODULE ...
                 [--check]

The frames of the functions at shared places (docs/banking.md, "Frames at shared places"): a step between the compiler and
the linker. In the compiler's large model every parameter, local and temporary of every function has bytes of its own for
the whole run, although two functions that are never active together could use the same ones. This tool reads the assembly
of all modules of an image (--in, the list MODULE ... is what the image links), makes the call graph, and writes each file
again into --out with the frame of a function where the longest chain of its callers ends:

  XDATA            parameters and locals (area XSEG) into the overlaid area XFRAME, which the linker puts behind XSEG
                   (kernel/crt0.s does not clear it: rule UNSET below is why nobody needs that)
  internal RAM     temporaries (area DSEG) into the area OSEG, above what the compiler's library keeps there (--lib)
  bits             parameters and temporaries (area BSEG) into one block of bits, the module frame_bits written here

No instruction changes, only the places in the operands. What stays where the compiler put it: file scope objects, static
locals, objects of hand-written modules, objects of the paged area PSEG, the library's own.

The step is right only when the call graph is whole and a frame is dead after the return. So the tool refuses (exit 1,
nothing written, the function and the file named) when
  POINTER     a call goes through a pointer: no constant target, or the address of a function is taken as a value
  CYCLE       functions call each other in a circle
  TARGET      a call goes to a routine that is neither in the image nor a library routine known to call nothing (LEAVES)
  WAITING     another function is called between the write of a parameter and the call it belongs to
  STRAY       a parameter is written and its function is not called before the return
  SHARED      a function with a frame runs both in the main loop and in an interrupt handler
  UNSET       a local is read on a path on which nothing wrote it: it would find what another function left there
  ADDRESS     the address of a local or a parameter is handed on (to a function, or into a variable) by a function that is
              not in the list --allow. In C the address is dead after the return; the list says that somebody looked
A function that only an interrupt handler reaches has places of its own, which nothing else uses.

--check: refusals and figures only, nothing is written. OUT/frames.txt: the figures, the deepest chain, every place.
"""
import argparse
import collections
import concurrent.futures
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'gates'))
import asmscan  # noqa: E402

XFRAME, BITS = 'XFRAME', 'frame_bits'
KINDS = ('XSEG', 'DSEG', 'BSEG')        # the areas whose frame objects move
UNIT = {'XSEG': 'B', 'DSEG': 'B', 'BSEG': 'bits'}
SPACE = {'XSEG': 'XDATA', 'DSEG': 'internal RAM', 'BSEG': 'bits'}
# library routines that call nothing outside the library, and no routine of the image
LEAVES = re.compile(r'^___(mul|div[us]|mod[us])(int|long)$')
BANKED = 'sdcc_banked_call'             # kernel/bankcall.s: the target is in R0, R1, R2
BANKED_RET = 'sdcc_banked_ret'
AREA = re.compile(r'^\s*\.area\s+(\w+)')
LABEL = re.compile(r'^([A-Za-z_]\w*)::?\s*$')
SPACE_OF = re.compile(r'^\s*\.ds\s+(0x[0-9A-Fa-f]+|\d+)')
GLOBAL = re.compile(r'^\s*\.globl\s+(\w+)')
ALLOC_FN = re.compile(r"^;Allocation info for local variables in function '(\w+)'")
ALLOC = re.compile(r"^;\S+\s+Allocated with name '(\w+)'")
PARAM = re.compile(r'^_(\w+)_PARM_\d+$')
NAME = re.compile(r'\b_\w+')
DATA = re.compile(r'^\s*\.(?:dw|db|byte|word)\s+(.*)$')
LOCAL_NAME = re.compile(r'^(.+?)_[0-9a-f]+_\d+$')
Obj = collections.namedtuple('Obj', 'area name size line')


class Refused(Exception):
    """the reasons why the frames of this image cannot share places"""


class Routine:
    """a function of the image: its instructions (asmscan) and its frame, per area a list of (name, size)"""

    def __init__(self, mod, func):
        self.mod, self.name, self.ins = mod, func.name, func.ins
        self.func = func
        self.frame = {a: [] for a in KINDS}
        self.calls, self.taken = {}, []         # instruction index -> Routine or None (library); indirect call sites
        self.handler = False

    def size(self, area):
        return sum(n for _, n in self.frame[area])

    def text(self):
        return '%s (%s)' % (self.name.lstrip('_'), self.mod.name)


class Module:
    """one .asm file: its objects in the frame areas, which function each belongs to, its global names"""

    def __init__(self, path, root):
        self.name = os.path.basename(path)[:-4]
        with open(path, errors='replace') as fh:
            self.lines = fh.read().split('\n')
        self.objs, self.owner, self.globals, self.data_refs = [], {}, set(), []
        self.compiled = False
        self.scan()
        self.statics = self.static_names(root) if self.compiled else set()

    def scan(self):
        area = fn = label = None
        for no, ln in enumerate(self.lines):
            m = GLOBAL.match(ln)
            if m:
                self.globals.add(m.group(1))
                continue
            m = ALLOC_FN.match(ln)
            if m:
                fn, self.compiled = m.group(1), True
                continue
            if ln.startswith(';'):
                m = ALLOC.match(ln) if fn else None
                if m:
                    self.owner[m.group(1)] = '_' + fn
                continue
            m = AREA.match(ln)
            if m:
                area, label = m.group(1), None
                continue
            m = LABEL.match(ln)
            if m:
                label = m.group(1)
                if '::' in ln:
                    self.globals.add(label)
                continue
            m = SPACE_OF.match(ln)
            if m and area in KINDS and label:
                self.objs.append(Obj(area, label, int(m.group(1), 0), no))
                label = None
            m = DATA.match(ln.split(';')[0])
            if m:
                self.data_refs += NAME.findall(m.group(1))

    def static_names(self, root):
        """every word of a 'static' declaration inside a function, in the C files this module was made from. The assembly
        does not tell a static local from another one. Inside a function = not in the first column: the word may stand
        behind a brace or another word. A word too many only keeps a local where it was"""
        names = set()
        for src in sorted({m.group(1) for m in (re.match(r'^;\s+(\S+\.[ch]):\d+:', ln) for ln in self.lines) if m}):
            path = os.path.join(root, src)
            if not os.path.isfile(path):
                raise Refused('SOURCE      %s names %s, which is not there: its static locals are not known' % (self.name, src))
            with open(path, errors='replace') as fh:
                text = re.sub(r'/\*.*?\*/|//[^\n]*', ' ', fh.read(), flags=re.S)
            for m in re.finditer(r'(?m)(?!^)\bstatic\b([^;]*)', text):
                names |= set(re.findall(r'\w+', m.group(1)))
        return names

    def is_static(self, name, fn):
        m = LOCAL_NAME.match(name[len(fn) + 1:])
        return bool(m) and m.group(1) in self.statics


class Image:
    """the modules of one image, their routines and the call graph"""

    def __init__(self, folder, names, root='.'):
        self.mods = [Module(os.path.join(folder, n + '.asm'), root) for n in names]
        by = {m.name: m for m in self.mods}
        self.routines, self.local, self.glob = [], {}, {}
        for f in asmscan.load(folder):
            if f.module not in by or not f.ins:     # (a label without an instruction is a table)
                continue
            r = Routine(by[f.module], f)
            self.routines.append(r)
            self.local[(r.mod, r.name)] = r
            if r.name in r.mod.globals:
                self.glob[r.name] = r
        self.errs = []
        self.param = {}                         # (module or None, name of a parameter) -> its routine
        self.frames()
        self.graph()

    def find(self, mod, name):
        return self.local.get((mod, name)) or self.glob.get(name)

    def owner_of(self, mod, name):
        return self.param.get((mod, name)) or self.param.get((None, name))

    def frames(self):
        for m in self.mods:
            for o in m.objs:
                p = PARAM.match(o.name)
                fn = m.owner.get(o.name) or (p and '_' + p.group(1))
                r = self.local.get((m, fn)) if fn and m.compiled else None
                if r is None or m.is_static(o.name, fn):
                    continue
                r.frame[o.area].append((o.name, o.size))
                if p:
                    self.param[(m, o.name)] = r
                    if o.name in m.globals:
                        self.param[(None, o.name)] = r

    def bad(self, kind, r, text):
        self.errs.append('%-11s %s: %s' % (kind, r.text() if r else '-', text))

    def graph(self):
        """the target of every call; the address of a function anywhere else is a pointer to it"""
        for m in self.mods:
            for n in m.data_refs:
                if self.find(m, n):
                    self.bad('POINTER', self.find(m, n), 'its address is in a table of %s' % m.name)
        for r in self.routines:
            r0, used = None, {}
            for k, i in enumerate(r.ins):
                if i.op in ('label', 'reti'):
                    r0 = None
                    r.handler |= i.op == 'reti'
                    continue
                target = i.args[0] if i.args else ''
                if i.op in ('lcall', 'ljmp', 'acall', 'ajmp', 'sjmp') and re.match(r'^[A-Za-z_]\w*$', target):
                    if target == BANKED:
                        g = self.find(r.mod, r0) if r0 else None
                        if g is None:
                            self.bad('POINTER', r, 'a banked call without a constant target (line %d)' % i.line)
                            continue
                        used.pop(r0)
                        r.calls[k] = g
                    elif target != BANKED_RET:
                        g = self.find(r.mod, target)
                        if g is None and not LEAVES.match(target):
                            self.bad('TARGET', r, 'calls %s, which is not in the image and not known to call nothing' % target)
                        r.calls[k] = g
                    r0 = None
                    continue
                if i.op == 'jmp' and not self.switch(r, k):
                    self.bad('POINTER', r, 'a jump to an address it reckons (line %d)' % i.line)
                if i.op == 'mov' and len(i.args) == 2 and i.args[0] in ('r0', 'r1', 'r2'):
                    m = re.match(r'^#\(?(_\w+)(?: >> (?:8|16)\))?$', i.args[1])
                    n = m.group(1) if m and self.find(r.mod, m.group(1)) else None
                    if i.args[0] == 'r0':
                        r0 = n
                    if n:
                        used[n] = i
                        continue
                for a in i.args:
                    for n in NAME.findall(a) if '#' in a else ():
                        if self.find(r.mod, n):
                            self.bad('POINTER', r, 'takes the address of %s (line %d)' % (n, i.line))
            for n, i in used.items():
                self.bad('POINTER', r, 'takes the address of %s (line %d)' % (n, i.line))

    @staticmethod
    def switch(r, k):
        """the labels the jump of a switch can reach, None when the jump is not one: behind it lies the table of their
        addresses ('.db 00121$', later '.db 00121$>>8'), or one ljmp for each, to which DPTR points"""
        out = []
        for ln in r.mod.lines[r.ins[k].line:]:
            m = re.match(r'^\s*\.db\s+(\d+\$)(?:>>8)?\s*$', ln)
            if m:
                out.append(m.group(1))
            elif not re.match(r'^(;|\d+\$:\s*$)', ln):
                break
        if not out and any(re.match(r'^mov\s+dptr,#\d+\$$', i.text) for i in r.ins[max(0, k - 6):k]):
            out = [i.args[0] for i in r.ins if i.op == 'label']
        return sorted(set(out)) or None

    def paths(self, r):
        """the successors of every instruction: asmscan's, with only the labels of its table behind the jump of a switch"""
        succ, _ = asmscan.cfg(r.func)
        label = {i.args[0]: k for k, i in enumerate(r.ins) if i.op == 'label'}
        for k, i in enumerate(r.ins):
            if i.op == 'jmp':
                succ[k] = [label[n] for n in self.switch(r, k) or () if n in label]
        return succ

    # ---- the rules of one function

    def rules(self, allowed):
        for r in self.routines:
            succ = self.paths(r)
            self.waiting(r, succ)
            self.unset(r, succ)
            if (r.mod.name, r.name) not in allowed:
                self.handed_on(r)

    def flow(self, r, succ, step, meet, start):
        """the state before every instruction that can be reached: step(k, state) -> state after it"""
        state, todo = {0: start}, [0]
        while todo:
            k = todo.pop()
            after = step(k, state[k])
            for n in succ[k]:
                new = after if n not in state else meet(state[n], after)
                if n not in state or new != state[n]:
                    state[n] = new
                    todo.append(n)
        return state

    def waiting(self, r, succ):
        """a parameter that is written waits for its call; no other routine of the image may run before that"""
        gen = {}
        for k, i in enumerate(r.ins):
            for n in (n for a in i.args for n in NAME.findall(a)):
                x = self.owner_of(r.mod, n)
                if x is not None and x is not r:
                    gen.setdefault(k, set()).add(x)
        if not gen:
            return

        def step(k, s):
            return (s | gen.get(k, frozenset())) - {r.calls.get(k)}

        for k, s in self.flow(r, succ, step, frozenset.union, frozenset()).items():
            g = r.calls.get(k)
            if g is not None:
                for x in s - {g}:
                    self.bad('WAITING', r, 'calls %s while the parameters of %s wait' % (g.name, x.name))
            if not succ[k]:
                for x in step(k, s):
                    self.bad('STRAY', r, 'writes a parameter of %s and does not call it' % x.name)

    def walk(self, r):
        """per instruction the frame object of r whose address DPTR holds before it: (name, offset) or None. Straight on
        only: knowledge ends at a label"""
        mine = {n for a in KINDS for n, _ in r.frame[a]}
        at, out = None, []
        for i in r.ins:
            out.append(at)
            if i.op == 'mov' and i.args[0] == 'dptr':
                m = re.match(r'^#\(?(_\w+)(?: \+ (0x[0-9a-fA-F]+|\d+)\))?$', i.args[1])
                at = (m.group(1), int(m.group(2) or '0', 0)) if m and m.group(1) in mine else None
            elif i.op == 'inc' and i.args[0] == 'dptr':
                at = at and (at[0], at[1] + 1)
            elif i.op in ('label', 'lcall', 'acall', 'ret', 'ljmp', 'sjmp', 'jmp') or i.args and i.args[0] in ('dpl', 'dph'):
                at = None
        return out

    def handed_on(self, r):
        """the address of a frame object as a value: anywhere but in DPTR, or in DPTR at a call that takes a pointer"""
        mine = {n for a in KINDS for n, _ in r.frame[a]}
        where = self.walk(r)
        for k, i in enumerate(r.ins):
            for a in i.args:
                m = re.match(r'^#\(*(_\w+)', a)
                if m and m.group(1) in mine and i.args[0] != 'dptr' and not self.index(r, k):
                    self.bad('ADDRESS', r, 'the address of %s is a value (line %d): %s' % (m.group(1), i.line, i.text))
            if k in r.calls and where[k] and self.takes_pointer(r.calls[k]):
                self.bad('ADDRESS', r, 'the address of %s goes to %s (line %d)' % (
                    where[k][0], r.calls[k].name if r.calls[k] else i.args[0], i.line))

    @staticmethod
    def index(r, k):
        """an address that is only the base of an index: the sum goes into DPL and DPH, or the low byte of such a sum"""
        for i in r.ins[k + 1:k + 8]:
            if i.op == 'mov' and i.args[0] == 'dph':
                return i.args[1] == 'a'
            if i.op in ('movx', 'lcall', 'ljmp', 'ret'):
                break
        return False

    @staticmethod
    def takes_pointer(g):
        """the routine reads DPH before anything else gives it a value: its first argument has 16 bits or more"""
        if g is None:
            return True
        for i in g.ins:
            if len(i.args) == 2 and i.args[1] == 'dph' or i.op == 'push' and i.args[0] == 'dph' or \
                    i.op == 'movx' and '@dptr' in i.args or i.op == 'inc' and i.args[0] == 'dptr':
                return True
            if i.args and i.args[0] in ('dptr', 'dph') or i.op in ('lcall', 'ljmp', 'ret'):
                return False
        return False

    def unset(self, r, succ):
        """a local that is read where no path has written it yet. Only plain reads are judged: an object whose address is
        reckoned or handed on is not"""
        size = {n: s for a in KINDS for n, s in r.frame[a] if not PARAM.match(n)}
        if not size:
            return
        where, reads, writes, loose = self.walk(r), {}, {}, set()
        for k, i in enumerate(r.ins):
            if i.op == 'movx' and '@dptr' in i.args and where[k]:
                (writes if i.args[0] == '@dptr' else reads).setdefault(k, set()).add(where[k][0])
                continue
            if k in r.calls and where[k]:
                loose.add(where[k][0])
            for pos, a in enumerate(i.args):
                for n in NAME.findall(a):
                    if n not in size:
                        continue
                    if '#' in a:
                        if i.args[0] != 'dptr':
                            loose.add(n)
                    elif i.op in ('mov', 'clr', 'setb', 'pop') and pos == 0:
                        writes.setdefault(k, set()).add(n)
                    else:
                        reads.setdefault(k, set()).add(n)

        def step(k, s):
            return s | writes.get(k, frozenset())

        for k, s in sorted(self.flow(r, succ, step, frozenset.intersection, frozenset()).items()):
            for n in reads.get(k, set()) - s - loose:
                if n in size:
                    self.bad('UNSET', r, '%s may be read before it is written (line %d)' % (n, r.ins[k].line))

    # ---- the places

    def order(self):
        """the routines, callers first; a circle is refused"""
        done, active, out = set(), [], []

        def visit(r):
            stack = [(r, iter(self.callees(r)))]
            active.append(r)
            while stack:
                v, it = stack[-1]
                for w in it:
                    if w in active:
                        self.bad('CYCLE', w, ' > '.join(x.name for x in active[active.index(w):] + [w]))
                    elif w not in done:
                        active.append(w)
                        stack.append((w, iter(self.callees(w))))
                        break
                else:
                    stack.pop()
                    active.pop()
                    done.add(v)
                    out.append(v)

        for r in self.routines:
            if r not in done:
                visit(r)
        return out[::-1]

    @staticmethod
    def callees(r):
        seen = []
        for g in r.calls.values():
            if g is not None and g not in seen:
                seen.append(g)
        return seen

    def reach(self, roots):
        seen, todo = set(), list(roots)
        while todo:
            r = todo.pop()
            if r not in seen:
                seen.add(r)
                todo += self.callees(r)
        return seen

    def places(self):
        """{area: ({routine: offset}, size of the shared region, frame bytes in all)}"""
        order = self.order()
        handler = self.reach(r for r in self.routines if r.handler)
        main = self.reach(r for r in self.routines if r not in handler and not any(r in self.callees(q) for q in handler))
        for r in sorted(handler & main, key=lambda r: r.name):
            if any(r.frame.values()):
                self.bad('SHARED', r, 'runs in the main loop and in an interrupt handler')
        out = {}
        for area in KINDS:
            at = dict.fromkeys(self.routines, 0)
            for r in order:
                for g in self.callees(r):
                    if r not in handler:
                        at[g] = max(at[g], at[r] + r.size(area))
            end = max([at[r] + r.size(area) for r in order if r not in handler and r.size(area)] or [0])
            for r in order:
                if r in handler:
                    at[r] = end
                    end += r.size(area)
            out[area] = (at, end, sum(r.size(area) for r in self.routines))
        return out

    def chain(self, area, at):
        """the deepest chain of the main loop, from its last routine back to the first"""
        r = max((r for r in self.routines if r.size(area)), key=lambda r: at[r] + r.size(area), default=None)
        out = []
        while r is not None:
            out.append('%s %d' % (r.name.lstrip('_'), r.size(area)))
            r = next((q for q in self.routines if r in self.callees(q) and at[r] and at[q] + q.size(area) == at[r]), None)
        return ' > '.join(out[::-1])


def allow_list(path):
    """the functions of the list: module, function, reason, one a line"""
    out = set()
    with open(path) as fh:
        for no, ln in enumerate(fh, 1):
            f = ln.split(None, 2)
            if not f or ln.startswith('#'):
                continue
            if len(f) < 3:
                sys.exit('frame_overlay: %s:%d: MODULE FUNCTION REASON' % (path, no))
            out.add((f[0], '_' + f[1]))
    return out


def library_oseg(path):
    """the most bytes a module of the compiler's library keeps in the overlaid area of the internal RAM"""
    with open(path, 'rb') as fh:
        sizes = [int(n, 16) for n in re.findall(rb'(?m)^A OSEG size ([0-9A-Fa-f]+)', fh.read())]
    if not sizes:
        sys.exit('frame_overlay: %s: no library of the compiler' % path)
    return max(sizes)


def rewrite(m, image, places, base):
    """the text of a module with the frame objects at their places"""
    moved = {}
    for r in (r for r in image.routines if r.mod is m):
        for a in KINDS:
            moved.update({(a, n): r for n, _ in r.frame[a]})
    drop = {no for o in m.objs if (o.area, o.name) in moved for no in (label_line(m, o), o.line)}
    bits = {}
    for r in image.routines:
        at = places['BSEG'][0][r]
        for n, s in r.frame['BSEG']:
            if r.mod is m or n in r.mod.globals:
                bits.setdefault(n, at)
                if r.mod is m:
                    bits[n] = at
            at += s
    out, names, used = [], re.compile(r'(?<![#\w])_\w+'), False
    for no, ln in enumerate(m.lines):
        if no in drop:
            continue
        g = GLOBAL.match(ln)
        if g and g.group(1) in bits:
            continue
        code, semi, note = ln.partition(';')
        if bits and code[:1] in ' \t' and '_' in code:
            new = names.sub(lambda x: '(__%s + %d)' % (BITS, bits[x.group(0)]) if x.group(0) in bits else x.group(0), code)
            used |= new != code
            ln = new + semi + note
        out.append(ln)
    while out and not out[-1].strip():
        out.pop()
    if used:
        out.insert(next(k for k, ln in enumerate(out) if re.match(r'^\s*\.module', ln)) + 1, '\t.globl __%s' % BITS)
    head = {'XSEG': '\t.area %s  (OVR,XDATA)' % XFRAME, 'DSEG': '\t.area OSEG    (OVR,DATA)'}
    out.append('; the frames of the functions (tools/frame_overlay.py)')
    for a in head:
        for r in (r for r in image.routines if r.mod is m and r.frame[a]):
            at = places[a][0][r] + base[a]
            out += [head[a]] + (['\t.ds %d' % at] if at else [])
            for n, s in r.frame[a]:
                out += ['%s:' % n, '\t.ds %d' % s]
    return '\n'.join(out) + '\n'


def label_line(m, o):
    return next(no for no in range(o.line - 1, -1, -1) if LABEL.match(m.lines[no]))


def report(image, places, base):
    out = []
    for a in KINDS:
        at, end, total = places[a]
        out.append('# %s: frames of %d functions, %d %s, in %d %s' % (
            SPACE[a], sum(1 for r in image.routines if r.frame[a]), total, UNIT[a], end, UNIT[a]))
        out.append('deepest chain, %s: %s' % (SPACE[a], image.chain(a, at)))
    for r in sorted(image.routines, key=lambda r: (r.mod.name, r.name)):
        for a in KINDS:
            at = places[a][0][r] + base.get(a, 0)
            for n, s in r.frame[a]:
                out.append('%s\t%s\t%s\t%s\t%d\t%d' % (r.mod.name, r.name, n, SPACE[a], at, s))
                at += s
    return out


def main():
    ap = argparse.ArgumentParser(usage=__doc__)
    ap.add_argument('modules', nargs='+')
    ap.add_argument('--in', dest='src', required=True)
    ap.add_argument('--out')
    ap.add_argument('--allow', required=True)
    ap.add_argument('--as', dest='asm')
    ap.add_argument('--inc')
    ap.add_argument('--lib', required=True)
    ap.add_argument('--root', default='.')
    ap.add_argument('--jobs', type=int, default=1)
    ap.add_argument('--check', action='store_true')
    a = ap.parse_args()
    base = {'XSEG': 0, 'DSEG': library_oseg(a.lib), 'BSEG': 0}
    try:
        image = Image(a.src, a.modules, a.root)
    except Refused as e:
        sys.exit('frame_overlay: %s' % e)
    image.rules(allow_list(a.allow))
    places = image.places()
    if image.errs:
        for e in sorted(set(image.errs)):
            print('frame_overlay: ' + e)
        return 1
    lines = report(image, places, base)
    print('\n'.join(ln[2:] for ln in lines if ln.startswith('#')))
    if a.check:
        return 0
    os.makedirs(a.out, exist_ok=True)
    for m in image.mods:
        with open(os.path.join(a.out, m.name + '.asm'), 'w') as fh:
            fh.write(rewrite(m, image, places, base))
    with open(os.path.join(a.out, BITS + '.asm'), 'w') as fh:
        n = places['BSEG'][1]
        fh.write('; made by tools/frame_overlay.py: the shared bits of the functions\n\t.module %s\n\t.globl __%s\n'
                 '\t.area BSEG    (BIT)\n__%s:\n%s' % (BITS, BITS, BITS, '\t.ds %d\n' % n if n else ''))
    with open(os.path.join(a.out, 'frames.txt'), 'w') as fh:
        fh.write('\n'.join(lines) + '\n')

    def assemble(name):
        stem = os.path.join(a.out, name)
        return subprocess.run([a.asm, '-plosgffw', '-I' + a.inc, stem + '.rel', stem + '.asm'], capture_output=True, text=True)

    with concurrent.futures.ThreadPoolExecutor(max(1, a.jobs)) as ex:
        for r in ex.map(assemble, [m.name for m in image.mods] + [BITS]):
            if r.returncode:
                sys.exit('frame_overlay: %s' % (r.stdout + r.stderr))
    return 0


if __name__ == '__main__':
    sys.exit(main())
