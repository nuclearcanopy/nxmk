"""Decode the 32-byte analog depth stream frame (first 12 bytes carry the
fields; no hid import)."""
from __future__ import annotations

from dataclasses import dataclass

MAGIC = 0xA5
FRAME_SIZE = 12
TRAVEL_MAX = 1000


@dataclass
class Sample:
    magic_ok: bool
    ver: int
    pressed: bool
    col: int
    row: int
    raw: int
    travel_pm: int
    act_pm: int
    seq: int


def decode_frame(data):
    """Decode one frame, or return None for a bad magic/short buffer."""
    if data is None or len(data) < FRAME_SIZE:
        return None
    if data[0] != MAGIC:
        return None
    travel = data[7] | (data[8] << 8)
    if travel > TRAVEL_MAX:
        travel = TRAVEL_MAX
    return Sample(
        magic_ok=True,
        ver=data[1],
        pressed=bool(data[2] & 0x01),
        col=data[3],
        row=data[4],
        raw=data[5] | (data[6] << 8),
        travel_pm=travel,
        act_pm=data[9] | (data[10] << 8),
        seq=data[11],
    )


class Tracker:
    """Last-pressed-key rule for the depth bar."""

    def __init__(self):
        self.active = None
        self.sample = None

    def update(self, sample):
        if sample is None:
            return self.sample
        if self.active is None:
            # Adopt the first sample as-is: a released key still has a label.
            self.active = (sample.col, sample.row)
            self.sample = sample
            return self.sample
        if (sample.col, sample.row) == self.active:
            self.sample = sample
            return self.sample
        if sample.pressed and not self.sample.pressed:
            self.active = (sample.col, sample.row)
            self.sample = sample
        return self.sample
