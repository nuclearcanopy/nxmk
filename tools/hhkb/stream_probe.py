#!/usr/bin/env python3
"""Stall watchdog and live demo for the HHKB analog depth stream.

Enables the 500 Hz depth stream (VIA id 40, capability probe id 41) and
reads 32-byte stream frames from the VIA raw HID interface
(interface_number 1), timestamping each frame on the host. Reports on
exit: frame count, mean/median/p99 arrival interval, the maximum gap
with its timestamp, an interval histogram, and counts of gaps above
3/5/10/20 ms. A live 0..100 depth bar shows the active key
(--plain prints lines instead of ANSI redraws).

Frame layout (12 meaningful bytes in a 32-byte report, LE):

  [0] 0xA5 magic   [1] version   [2] pressed flag   [3] col   [4] row
  [5..6] raw ADC   [7..8] travel per-mille   [9..10] actuation per-mille
  [11] sequence (wraps)

Needs root (hidapi libusb backend). The stream is RAM-only in firmware:
off at boot and after every replug. See tools/hhkb/README.md.
"""

from __future__ import annotations

import argparse
import csv
import math
import sys
import time
from dataclasses import dataclass
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import hhkb_via
from hhkb_via import SYSTEM_CLOCK, STREAM_MAGIC

GAP_THRESHOLDS_MS = (3.0, 5.0, 10.0, 20.0)
HISTOGRAM_BUCKETS = (
    (0, 1), (1, 2), (2, 3), (3, 5), (5, 10), (10, 20), (20, 50), (50, 100), (100, None),
)
TRAVEL_MAX = 1000


@dataclass
class Sample:
    ver: int
    pressed: bool
    col: int
    row: int
    raw: int
    travel_pm: int
    act_pm: int
    seq: int


def decode_frame(data):
    """Decode one stream frame; None for a bad magic or short buffer."""
    if data is None or len(data) < 12 or data[0] != STREAM_MAGIC:
        return None
    travel = data[7] | (data[8] << 8)
    return Sample(
        ver=data[1],
        pressed=bool(data[2] & 1),
        col=data[3],
        row=data[4],
        raw=data[5] | (data[6] << 8),
        travel_pm=min(travel, TRAVEL_MAX),
        act_pm=data[9] | (data[10] << 8),
        seq=data[11],
    )


def encode_frame(sample):
    """Build a 32-byte report from a Sample (for tests and logs)."""
    body = bytes([
        STREAM_MAGIC, sample.ver, 1 if sample.pressed else 0, sample.col, sample.row,
        sample.raw & 0xFF, (sample.raw >> 8) & 0xFF,
        sample.travel_pm & 0xFF, (sample.travel_pm >> 8) & 0xFF,
        sample.act_pm & 0xFF, (sample.act_pm >> 8) & 0xFF,
        sample.seq & 0xFF,
    ])
    return body + b"\x00" * (32 - len(body))


class GapStats:
    """Arrival interval statistics over monotonically timestamped frames."""

    def __init__(self, thresholds_ms=GAP_THRESHOLDS_MS):
        self.thresholds_ms = tuple(thresholds_ms)
        self.arrivals = []  # (mono, wall) per frame
        self.intervals_ms = []  # one per gap, gap i starts at arrivals[i]

    def add(self, mono, wall):
        if self.arrivals:
            self.intervals_ms.append((mono - self.arrivals[-1][0]) * 1000.0)
        self.arrivals.append((mono, wall))

    @staticmethod
    def _percentile(ordered, fraction):
        """Nearest-rank percentile of a non-empty sorted list."""
        rank = max(1, math.ceil(fraction * len(ordered)))
        return ordered[rank - 1]

    def summary(self):
        ordered = sorted(self.intervals_ms)
        out = {
            "frames": len(self.arrivals),
            "gaps": len(self.intervals_ms),
            "mean_ms": None,
            "median_ms": None,
            "p99_ms": None,
            "max_gap_ms": None,
            "max_gap_at": None,
            "histogram": [],
            "above": {t: 0 for t in self.thresholds_ms},
        }
        if not ordered:
            out["histogram"] = [(self._label(b), 0) for b in HISTOGRAM_BUCKETS]
            return out
        out["mean_ms"] = sum(ordered) / len(ordered)
        out["median_ms"] = self._percentile(ordered, 0.5)
        out["p99_ms"] = self._percentile(ordered, 0.99)
        out["max_gap_ms"] = max(self.intervals_ms)
        gap_index = self.intervals_ms.index(out["max_gap_ms"])
        out["max_gap_at"] = self.arrivals[gap_index][1]
        for threshold in self.thresholds_ms:
            out["above"][threshold] = sum(1 for g in self.intervals_ms if g > threshold)
        for bucket in HISTOGRAM_BUCKETS:
            lo, hi = bucket
            count = sum(1 for g in self.intervals_ms if g >= lo and (hi is None or g < hi))
            out["histogram"].append((self._label(bucket), count))
        return out

    @staticmethod
    def _label(bucket):
        lo, hi = bucket
        return f"{lo}-{hi} ms" if hi is not None else f"{lo}+ ms"

    def format_summary(self, extra_lines=()):
        s = self.summary()
        out = ["=== stream probe summary ==="]
        out.extend(extra_lines)
        out.append(f"frames: {s['frames']} ({s['gaps']} intervals)")
        if s["gaps"]:
            out.append(
                f"interval: mean={s['mean_ms']:.3f} median={s['median_ms']:.3f} "
                f"p99={s['p99_ms']:.3f} ms"
            )
            stamp = time.strftime("%H:%M:%S", time.gmtime(s["max_gap_at"]))
            frac = f"{s['max_gap_at'] % 1:.3f}"[1:]
            out.append(f"max gap: {s['max_gap_ms']:.3f} ms starting at {stamp}{frac}Z")
            out.append("gaps above threshold: " + "  ".join(
                f">{t:g} ms: {s['above'][t]}" for t in self.thresholds_ms))
            width = max(count for _, count in s["histogram"]) or 1
            out.append("interval histogram:")
            for label, count in s["histogram"]:
                bar = "#" * round(40 * count / width)
                out.append(f"  {label:>10} | {count:>7} | {bar}")
        return "\n".join(out) + "\n"


def depth_percent(sample):
    """0..100 depth from the per-mille travel value."""
    return max(0, min(100, round(sample.travel_pm * 100 / TRAVEL_MAX)))


def render_depth_bar(sample, width=24):
    """Plain-text 0..100 depth bar for one sample (no ANSI escapes)."""
    percent = depth_percent(sample)
    filled = round(width * percent / 100)
    bar = "#" * filled + "-" * (width - filled)
    state = "pressed" if sample.pressed else "up"
    return (f"R{sample.row}C{sample.col} [{bar}] {percent:3d}% "
            f"raw={sample.raw:4d} act={sample.act_pm:4d} {state} seq={sample.seq}")


class DepthBar:
    """Stateful bar: ANSI redraw per frame, or plain lines on change."""

    def __init__(self, plain=False, width=24, stream=None):
        self.plain = plain
        self.width = width
        self.stream = stream if stream is not None else sys.stdout
        self._last = None

    def update(self, sample):
        text = render_depth_bar(sample, self.width)
        if self.plain:
            # Plain mode prints at most one line per depth percent change.
            key = (sample.row, sample.col, depth_percent(sample), sample.pressed)
            if key == self._last:
                return
            self._last = key
            self.stream.write(text + "\n")
        else:
            color = "\033[32m" if sample.pressed else "\033[2m"
            self.stream.write(f"\r\033[K{color}{text}\033[0m")
        self.stream.flush()

    def close(self):
        if not self.plain:
            self.stream.write("\n")
            self.stream.flush()


def run(args):
    clock = SYSTEM_CLOCK
    try:
        handle = hhkb_via.open_via()
    except hhkb_via.HHKBError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    via = hhkb_via.ViaDevice(handle)
    if not hhkb_via.stream_supported(via):
        print("error: this firmware build does not expose the analog depth stream "
              "(VIA id 41 probe failed); flash a stream-capable image first.",
              file=sys.stderr)
        via.close()
        return 1

    stats = GapStats()
    bar = None if args.no_bar else DepthBar(plain=args.plain)
    csv_stream = Path(args.out).open("w", newline="") if args.out else None
    writer = csv.writer(csv_stream) if csv_stream else None
    if writer:
        writer.writerow(["mono_s", "wall_s", "seq", "col", "row",
                         "raw", "travel_pm", "act_pm", "pressed"])
    lost = 0
    prev_seq = None
    return_code = 0
    print(f"stream enabled; probing {args.seconds:.0f} s (Ctrl-C stops early) ...")
    try:
        hhkb_via.set_stream_enabled(via, True)
        end = clock.mono() + args.seconds
        while clock.mono() < end:
            data = handle.read(32, 250)
            if not data:
                continue
            mono, wall = clock.mono(), clock.wall()
            sample = decode_frame(bytes(data))
            if sample is None:
                continue  # VIA echo or corrupt frame
            if prev_seq is not None and sample.seq != (prev_seq + 1) & 0xFF:
                lost += ((sample.seq - prev_seq - 1) & 0xFF)
            prev_seq = sample.seq
            stats.add(mono, wall)
            if writer:
                writer.writerow([f"{mono:.6f}", f"{wall:.6f}", sample.seq,
                                 sample.col, sample.row, sample.raw,
                                 sample.travel_pm, sample.act_pm,
                                 int(sample.pressed)])
            if bar is not None:
                bar.update(sample)
    except KeyboardInterrupt:
        print("\nstopped.")
    except hhkb_via.HHKBError as error:
        print(f"\nerror: {error}", file=sys.stderr)
        return_code = 1
    finally:
        if bar is not None:
            bar.close()
        if csv_stream:
            csv_stream.close()
        try:
            hhkb_via.set_stream_enabled(via, False)
        except hhkb_via.HHKBError:
            pass
        via.close()
    extra = []
    if writer:
        extra.append(f"frame log: {args.out}")
    extra.append(f"frames lost by sequence: {lost}")
    print(stats.format_summary(extra), end="")
    return return_code


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seconds", type=float, default=30.0,
                        help="probe duration (default 30)")
    parser.add_argument("--plain", action="store_true",
                        help="print bar lines instead of ANSI redraws")
    parser.add_argument("--no-bar", action="store_true",
                        help="statistics only, no live bar")
    parser.add_argument("--out", default=None,
                        help="write per-frame CSV (mono_s, wall_s, seq, col, row, "
                             "raw, travel_pm, act_pm, pressed)")
    args = parser.parse_args()
    sys.exit(run(args))


if __name__ == "__main__":
    main()
