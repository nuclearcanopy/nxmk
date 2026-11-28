"""Shared C-source helpers for the hhkb_classic host tests.

Upstream's hybrid power/BT test module also exports ROOT and function()
used by the shared test modules. The hybrid power/BT tests themselves are
removed in this fork (bluetooth keep-out); only these helpers remain so
the shared tests import unchanged.
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def function(source, signature):
    start = source.index(signature)
    pos = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[pos] == '{') - (source[pos] == '}')
        pos += 1
    return source[start:pos]
