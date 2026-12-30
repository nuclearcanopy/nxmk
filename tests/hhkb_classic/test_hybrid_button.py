"""Shared C-source helpers for the hhkb_classic host tests.

Upstream's hybrid power/BT test module also exports ROOT and function()
used by the shared test modules. The hybrid power/BT tests themselves are
removed in this fork (bluetooth keep-out); only these helpers remain so
the shared tests import unchanged.
"""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def function(source, signature):
    pattern = r'\s+'.join(re.escape(part) for part in signature.split())
    match = re.search(pattern, source)
    if match is None:
        raise ValueError(f'C signature not found: {signature}')
    start = match.start()
    pos = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[start:pos]
