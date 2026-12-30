#!/usr/bin/env python3
"""Capture the HHKB debug console with host timestamps and a prefix summary.

Reads the console HID interface (interface_number 2) for N seconds
(default 240: the console drains about one 32-byte packet per USB
report-complete callback, so shorter runs are inconclusive), writes a
raw timestamped log plus a summary: counts per distinct bracketed
prefix such as [VIA], [STALL], [SCAN], [LAT], first and last timestamp
per prefix, and per-prefix arrival interval stats.

The diagnostic flags (VIA telemetry 23, polling rate 24 by default) are
enabled over VIA channel 0 first and restored afterwards, so the
capture leaves the keyboard as it found it.

Needs root (hidapi libusb backend). See keyboards/hhkb_pro/tools/README.md.
"""

from __future__ import annotations

import argparse
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import hhkb_via
from hhkb_via import (
    ID_RATE_DIAG,
    ID_VIA_DIAG,
    LineAssembler,
    SYSTEM_CLOCK,
)

DEFAULT_FLAGS = (ID_VIA_DIAG, ID_RATE_DIAG)
DEFAULT_SECONDS = 240
PREFIX_RE = re.compile(r"\[([^\]]+)\]")


def prefix_of(line):
    """Bracketed prefix of a console line, including brackets, else '<none>'."""
    match = PREFIX_RE.search(line)
    return f"[{match.group(1)}]" if match else "<none>"


class Line:
    """One completed console line with its arrival timestamps."""

    __slots__ = ("wall", "mono", "text")

    def __init__(self, wall, mono, text):
        self.wall = wall
        self.mono = mono
        self.text = text


class PrefixSummary:
    """Counts, first/last arrival and interval stats per bracketed prefix."""

    def __init__(self):
        self._lines = {}

    def add(self, line):
        self._lines.setdefault(prefix_of(line.text), []).append(line)

    def entries(self):
        """[(prefix, count, first_wall, last_wall, intervals_ms)] sorted by prefix."""
        out = []
        for prefix in sorted(self._lines):
            lines = self._lines[prefix]
            intervals = [
                (b.mono - a.mono) * 1000.0 for a, b in zip(lines, lines[1:])
            ]
            out.append((prefix, len(lines), lines[0].wall, lines[-1].wall, intervals))
        return out

    @staticmethod
    def _stats(intervals):
        if not intervals:
            return "no intervals"
        ordered = sorted(intervals)
        mean = sum(ordered) / len(ordered)
        mid = len(ordered) // 2
        if len(ordered) % 2:
            median = ordered[mid]
        else:
            median = (ordered[mid - 1] + ordered[mid]) / 2.0
        return (f"n={len(ordered)} mean={mean:.1f} median={median:.1f} "
                f"max={ordered[-1]:.1f} min={ordered[0]:.1f} ms")

    def format(self, started_wall, ended_wall, duration_s, raw_path):
        total = sum(len(v) for v in self._lines.values())
        none_count = len(self._lines.get("<none>", ()))
        out = [
            "=== console capture summary ===",
            f"capture: {time.strftime('%Y-%m-%dT%H:%M:%S', time.gmtime(started_wall))}Z .. "
            f"{time.strftime('%Y-%m-%dT%H:%M:%S', time.gmtime(ended_wall))}Z ({duration_s:.1f} s)",
            f"lines: {total} ({none_count} without a [prefix]); raw log: {raw_path}",
            f"{'prefix':<12} {'count':>6}  {'first':<8} {'last':<8}  arrival intervals",
        ]
        for prefix, count, first, last, intervals in self.entries():
            first_s = time.strftime("%H:%M:%S", time.gmtime(first)) + f"{first % 1:.3f}"[1:]
            last_s = time.strftime("%H:%M:%S", time.gmtime(last)) + f"{last % 1:.3f}"[1:]
            out.append(f"{prefix:<12} {count:>6}  {first_s:<8} {last_s:<8}  {self._stats(intervals)}")
        return "\n".join(out) + "\n"


def write_raw_log(path, lines):
    """Write '<epoch> <text>' per line; returns the byte count written."""
    with Path(path).open("w", encoding="utf-8") as stream:
        for line in lines:
            stream.write(f"{line.wall:.6f} {line.text}\n")
    return Path(path).stat().st_size


def collect(read_report, seconds, clock=SYSTEM_CLOCK, on_line=None):
    """Read console reports for N seconds; return (lines, partial_text).

    read_report(timeout_ms) must return (wall, mono, report) or None on
    timeout. Lines may span reports; the trailing partial line is
    returned separately instead of being invented or dropped silently.
    """
    assembler = LineAssembler()
    lines = []
    end = clock.mono() + seconds
    while True:
        remaining = end - clock.mono()
        if remaining <= 0:
            break
        item = read_report(min(250, max(1, int(remaining * 1000))))
        if item is None:
            continue
        wall, mono, report = item
        for _, text in assembler.feed((wall, mono), report):
            line = Line(wall, mono, text)
            lines.append(line)
            if on_line is not None:
                on_line(line)
    return lines, assembler.flush()


class FlagSession:
    """Enable diagnostic flags over VIA and restore them afterwards."""

    def __init__(self, via, flags):
        self.via = via
        self.flags = list(flags)
        self._saved = {}

    def enable(self):
        for value_id in self.flags:
            self._saved[value_id] = self.via.get(value_id)
            self.via.set(value_id, 1)

    def restore(self):
        for value_id, old in reversed(list(self._saved.items())):
            try:
                self.via.set(value_id, old)
            except hhkb_via.HHKBError as error:
                print(f"warning: could not restore id {value_id}={old}: {error}",
                      file=sys.stderr)
        self._saved.clear()


def run(args):
    clock = SYSTEM_CLOCK
    try:
        via = hhkb_via.ViaDevice(hhkb_via.open_via())
        console = hhkb_via.open_console()
    except hhkb_via.HHKBError as error:
        print(f"error: {error}", file=sys.stderr)
        return 1

    flags = list(args.flags) if args.flags else []
    if not args.no_default_flags:
        flags = list(dict.fromkeys(list(DEFAULT_FLAGS) + flags))

    session = FlagSession(via, flags)
    try:
        session.enable()
    except hhkb_via.HHKBError as error:
        print(f"error: cannot set diagnostic flags: {error}", file=sys.stderr)
        via.close()
        return 1

    read_report = hhkb_via.ConsoleReader(console, clock).read_report
    print(f"capturing console for {args.seconds:.0f} s "
          f"(flags: {', '.join(str(f) for f in flags) or 'none'}) ...")
    started = clock.wall()
    try:
        lines, partial = collect(read_report, args.seconds, clock)
    finally:
        if not args.no_restore:
            session.restore()
        try:
            console.close()
        except Exception:
            pass
        via.close()
    ended = clock.wall()

    if partial is not None:
        lines.append(Line(ended, clock.mono(), partial + " <partial>"))
        print(f"note: trailing partial line kept and marked <partial>", file=sys.stderr)

    write_raw_log(args.out, lines)
    summary = PrefixSummary()
    for line in lines:
        summary.add(line)
    text = summary.format(started, ended, args.seconds, args.out)
    if args.summary:
        Path(args.summary).write_text(text, encoding="utf-8")
    print(text, end="")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seconds", type=float, default=DEFAULT_SECONDS,
                        help=f"capture duration (default {DEFAULT_SECONDS}; "
                             "runs below 240 s are inconclusive)")
    parser.add_argument("--out", default="console-capture.log",
                        help="raw log path ('<epoch> <text>' per line)")
    parser.add_argument("--summary", default=None,
                        help="summary path (default: print only)")
    parser.add_argument("--flag", type=int, action="append", dest="flags", metavar="ID",
                        help="extra diagnostic flag to enable (19, 23, 24, 25, 62, 67); "
                             "repeatable")
    parser.add_argument("--no-default-flags", action="store_true",
                        help="do not enable ids 23 and 24")
    parser.add_argument("--no-restore", action="store_true",
                        help="leave the flags as set instead of restoring them")
    args = parser.parse_args()
    sys.exit(run(args))


if __name__ == "__main__":
    main()
