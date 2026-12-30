#!/usr/bin/env python3
"""Delay sweep for the EC scan path. Needs a HHKB_SCAN_PHASE_DIAG build.

Why this exists: the one-pass scanner runs the per-key logic inside the
discharge window, and that logic takes longer than the window, so the
real discharge is about 7 us rather than the nominal 4 us. Two
consequences the sweep measures directly:

1. Shortening the nominal window alone cannot speed the scan up, and
   lowering it below the processing time changes nothing at all.
2. Restructuring into two passes shortens the REAL discharge, which is
   an analog change. Whether that is safe depends on where the analog
   floor is, and nobody has published a waveform for this board.

The dev build exposes three knobs over VIA channel 0:

    160  discharge window, microseconds
    161  row settle, microseconds
    162  defer per-key logic out of the window (two-pass prototype)

For each point this reports the scan counters, so the output answers
both "does two-pass pay" and "where does the analog floor sit". With
--readings it also samples raw ADC values per cell through the EC
telemetry stream, which is what detects an analog shift.

Needs no root: it talks to /dev/hidraw through via_hidraw.py.

    python3 keyboards/hhkb_pro/tools/scan_sweep.py
    python3 keyboards/hhkb_pro/tools/scan_sweep.py --readings

Tests: none. This drives firmware knobs and prints what the firmware
reports; the logic worth testing lives in the firmware and in
tests/hhkb_classic/test_scan_pipeline.py.
"""

from __future__ import annotations

import argparse
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from via_hidraw import ViaHidraw, ConsoleHidraw, hidraw_nodes

ID_TOPRE, ID_RATE = 19, 24
ID_DISCHARGE, ID_SETTLE, ID_DEFER = 160, 161, 162


def open_retry(factory, tries=12, delay=3.0):
    """The node can take a few seconds to reappear after a reboot."""
    for attempt in range(tries):
        try:
            return factory()
        except Exception:
            if attempt == tries - 1:
                raise
            time.sleep(delay)


def collect(console, seconds, prefixes):
    """Drain the console for a window and return matching lines."""
    return [l for l in console.lines(seconds) if any(p in l for p in prefixes)]


def point(via, console, discharge, settle, defer, seconds):
    via.set(ID_DISCHARGE, discharge)
    via.set(ID_SETTLE, settle)
    via.set(ID_DEFER, 1 if defer else 0)
    time.sleep(1.5)  # let the cache and the rate counter settle
    console.lines(0.8)  # discard the transition
    scans = collect(console, seconds, ("[SCAN]",))
    label = f"discharge={discharge:2d} settle={settle:2d} defer={int(defer)}"
    print(f"{label}: {scans[-1] if scans else 'no [SCAN] line'}")
    return scans[-1] if scans else None


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--seconds", type=float, default=6.0,
                        help="console window per sweep point (default 6)")
    parser.add_argument("--readings", action="store_true",
                        help="also stream per-cell raw ADC values at each point")
    args = parser.parse_args(argv)

    nodes = hidraw_nodes()
    via = open_retry(lambda: ViaHidraw(nodes=nodes))
    saved = {i: via.get(i) for i in (ID_TOPRE, ID_RATE, ID_DISCHARGE,
                                     ID_SETTLE, ID_DEFER)}
    print("saved:", saved)
    if saved[ID_TOPRE]:
        print("NOTE: EC telemetry (19) was ON. It costs about 55 Hz and adds a "
              "~700 us outlier every 20 ms; turning it off for the sweep.")
    console = None
    try:
        via.set(ID_TOPRE, 1 if args.readings else 0)
        via.set(ID_RATE, 1)
        console = open_retry(lambda: ConsoleHidraw(nodes=nodes))
        if not via.handled(ID_DISCHARGE):
            raise SystemExit(
                "VIA id 160 is not implemented by the running firmware: this "
                "needs a HHKB_SCAN_PHASE_DIAG build. An unimplemented id "
                "echoes the request, so it would otherwise read as 0."
            )

        print("\n== one-pass: nominal window below the processing time ==")
        print("Expect no change: the logic already overruns the window.")
        for discharge in (2, 4, 6):
            point(via, console, discharge, 3, False, args.seconds)

        print("\n== one-pass: window above the processing time ==")
        print("Expect raw to grow once the window exceeds the logic.")
        for discharge in (8, 10, 12):
            point(via, console, discharge, 3, False, args.seconds)

        print("\n== two-pass prototype: logic moved out of the window ==")
        print("This is the only way to probe a real discharge under ~7 us.")
        for discharge in (2, 3, 4, 6, 8):
            point(via, console, discharge, 3, True, args.seconds)

        print("\n== two-pass: settle sweep at the chosen discharge ==")
        for settle in (2, 3, 4):
            point(via, console, 4, settle, True, args.seconds)

        if args.readings:
            print("\n== raw readings, two-pass, short vs long discharge ==")
            print("A shift here means the analog path noticed: recalibrate "
                  "before trusting any rate from the short setting.")
            for discharge in (2, 4, 8):
                via.set(ID_DISCHARGE, discharge)
                via.set(ID_DEFER, 1)
                time.sleep(2.0)
                ec = collect(console, args.seconds, ("[ANALOG]",))
                print(f"discharge={discharge}: " +
                      ("; ".join(ec[-4:]) if ec else "no [ANALOG] lines"))
    finally:
        for value_id, value in saved.items():
            try:
                via.set(value_id, value)
            except Exception:
                print(f"WARNING: could not restore id {value_id}", file=sys.stderr)
        if console is not None:
            console.close()
        via.close()
        print("\nrestored:", saved)
    return 0


if __name__ == "__main__":
    sys.exit(main())
