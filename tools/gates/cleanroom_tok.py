#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 The Silma authors
"""cleanroom_tok.py - the one tokenizer of the clean-room lint and of its private index builder.

Both sides must split text the same way, so it lives in one module:
  identifiers(text)  C identifiers (code and comments alike)
  code_shaped(name)  True for an identifier that cannot be a plain word: it has an underscore or a digit, or a
                     lower-case letter followed by a capital (camelCase, PascalCase with a second capital).
                     Plain words ('register', 'between'), capitalised words and all-capital acronyms are not
                     code-shaped: they are shared with any English text and say nothing about copying
  ngrams(text, n=6)  hashes of n consecutive normalised tokens (identifiers and words lower-cased, numbers kept,
                     punctuation dropped); only n-grams with at least 3 'content' tokens (identifiers or words of
                     3+ characters that are not C keywords or very common English words) are kept, so generic
                     code shapes ('for i = 0 i n i') do not count as copies
"""
import hashlib, re

TOKEN = re.compile(r'[A-Za-z_][A-Za-z0-9_]*|0[xX][0-9A-Fa-f]+|\d+')
IDENT = re.compile(r'\b[A-Za-z_][A-Za-z0-9_]*\b')
KEYWORDS = set('''auto break case char const continue default do double else enum extern float for goto if inline int
long register restrict return short signed sizeof static struct switch typedef union unsigned void volatile while
define include ifdef ifndef endif elif undef pragma defined uint8_t uint16_t uint32_t int8_t int16_t int32_t
the and for with that this from are not but was its into than then when which while have has had been will can
all any each one two use used set get see also only more most such may must out off per via bit bits byte bytes
value values code data true false null'''.split())


CAMEL = re.compile(r'[a-z][A-Z]')


def identifiers(text):
    return set(IDENT.findall(text))


def code_shaped(name):
    core = name.strip('_')
    if not core:
        return False
    return '_' in core or any(c.isdigit() for c in core) or CAMEL.search(core) is not None


def norm_tokens(text):
    out = []
    for t in TOKEN.findall(text):
        out.append(t.lower() if not t[0].isdigit() else t.lower())
    return out


def content(t):
    return len(t) >= 3 and not t[0].isdigit() and t not in KEYWORDS


def ngram_hash(toks):
    return hashlib.sha256(' '.join(toks).encode()).hexdigest()[:16]


def ngrams(text, n=6):
    toks = norm_tokens(text)
    out = set()
    for i in range(len(toks) - n + 1):
        w = toks[i:i + n]
        if sum(1 for t in w if content(t)) >= 3:
            out.add(ngram_hash(w))
    return out
