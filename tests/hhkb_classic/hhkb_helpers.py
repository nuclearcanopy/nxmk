"""Shared helpers for source-extraction tests."""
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
