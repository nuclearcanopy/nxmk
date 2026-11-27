"""Replay and synthetic frame sources for the depth viewer."""
from __future__ import annotations

import json
import struct

from stream_decode import MAGIC, decode_frame


def encode_frame(col, row, raw, travel_pm, act_pm=350, pressed=True, seq=0, ver=1):
    """Build one 12-byte stream frame (used by replay files and the demo)."""
    flags = 1 if pressed else 0
    travel_pm = max(0, min(1000, int(travel_pm)))
    act_pm = max(0, min(65535, int(act_pm)))
    return struct.pack(
        "<BBBBBHhhB",
        MAGIC,
        ver & 0xFF,
        flags,
        col & 0xFF,
        row & 0xFF,
        raw & 0xFFFF,
        travel_pm,
        act_pm,
        seq & 0xFF,
    )


def _frame_bytes(value):
    if not isinstance(value, str):
        raise ValueError("frame must be a hex string")
    value = value.strip().replace(" ", "")
    if value.startswith("0x"):
        value = value[2:]
    return bytes.fromhex(value)


def load_replay(path):
    """Yield decoded samples from a jsonl file of frames or plain hex lines."""
    with open(path, "r", encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if not line:
                continue
            try:
                if line.startswith("{"):
                    entry = json.loads(line)
                    data = _frame_bytes(entry["frame"])
                else:
                    data = _frame_bytes(line)
            except (ValueError, KeyError, json.JSONDecodeError):
                continue
            sample = decode_frame(data)
            if sample is not None:
                yield sample


def _ramp(start, end, frames):
    if frames <= 1:
        return [int(end)]
    step = (end - start) / float(frames - 1)
    return [int(round(start + step * i)) for i in range(frames)]


def synthetic_demo():
    """Loop a slow press, a deeper press, a release, then a fast tap."""
    key = (5, 0)  # F
    tap = (6, 0)  # Space
    while True:
        seq = 0
        series = []
        series += [(key, t, True) for t in _ramp(0, 400, 25)]
        series += [(key, 400, True)] * 8
        series += [(key, t, True) for t in _ramp(400, 950, 15)]
        series += [(key, 950, True)] * 8
        series += [(key, t, True) for t in _ramp(950, 0, 45)]
        series += [(key, 0, False)] * 8
        series += [(tap, t, True) for t in _ramp(0, 600, 3)]
        series += [(tap, t, False) for t in _ramp(600, 0, 10)]
        for (col, row), travel, pressed in series:
            yield decode_frame(
                encode_frame(col, row, 3000 - travel, travel, pressed=pressed, seq=seq)
            )
            seq = (seq + 1) & 0xFF
