"""HHKB analog depth viewer: host side, 60 fps redraw over VIA raw HID."""
from __future__ import annotations

import argparse
import re
import sys
import time

from keymap_labels import label_for
from render import ACT_PM, decay_peak, render_to_string
from replay import load_replay, synthetic_demo
from stream_decode import Sample, Tracker

ID_ACTUATION = 1
ID_DEBUG_FEED = 19
ID_LAST_KEY = 20
ID_RAW = 21
ID_TRAVEL = 22
ID_STREAM_ENABLE = 40
ID_STREAM_CAP = 41

POLL_INTERVAL = 0.020  # firmware debug feed gate
KEY_RE = re.compile(r"C(\d+) R(\d+) \((Pressed|Released)\)")
RAW_RE = re.compile(r"Raw:(\d+) \(B:(\d+) P:(\d+)\)")
TRAVEL_MM_RE = re.compile(r"Travel: (\d+)\.(\d{3}) mm")
TRAVEL_PCT_RE = re.compile(r"Travel: (\d+(?:\.\d+)?)%")

HIDE_CURSOR = "\x1b[?25l"
SHOW_CURSOR = "\x1b[?25h"
CURSOR_HOME = "\x1b[H"
CLEAR_END = "\x1b[J"


def parse_poll(key_str, travel_str, seq=0, act_pm=ACT_PM):
    """Build a Sample from the id 20 and id 22 strings."""
    key = KEY_RE.search(key_str or "")
    if key is None:
        return None
    col, row = int(key.group(1)), int(key.group(2))
    pressed = key.group(3) == "Pressed"
    travel = TRAVEL_MM_RE.search(travel_str or "")
    if travel is not None:
        travel_pm = int(round((int(travel.group(1)) + int(travel.group(2)) / 1000.0) * 250))
    else:
        pct = TRAVEL_PCT_RE.search(travel_str or "")
        if pct is None:
            return None
        # id 22 percent is a share of the full 4 mm range: pm = percent * 10.
        travel_pm = int(round(float(pct.group(1)) * 10))
    return Sample(
        magic_ok=True,
        ver=1,
        pressed=pressed,
        col=col,
        row=row,
        raw=0,
        travel_pm=max(0, min(1000, travel_pm)),
        act_pm=act_pm,
        seq=seq,
    )


def make_state(sample, travel_pm, peak_pm):
    if sample is None:
        return {"label": "-", "travel_pm": travel_pm, "act_pm": ACT_PM, "peak_pm": peak_pm}
    return {
        "label": label_for(sample.col, sample.row),
        "travel_pm": travel_pm,
        "act_pm": sample.act_pm or ACT_PM,
        "peak_pm": peak_pm,
    }


def run_poll(args, handle=None):
    import via_hid

    if handle is None:
        handle = via_hid.open_via()
    original = via_hid.get(handle, ID_DEBUG_FEED)
    if original != 1:
        via_hid.set(handle, ID_DEBUG_FEED, 1)
    # id 1 is the actuation point in VIA units (0.1 mm); 14 = 1.4 mm = 350 pm.
    act_pm = via_hid.get(handle, ID_ACTUATION) * 25
    tracker = Tracker()
    travel = 0.0
    peak = 0.0
    target = 0
    sample = None
    last_poll = 0.0
    seq = 0
    try:
        while True:
            started = time.monotonic()
            if started - last_poll >= POLL_INTERVAL:
                last_poll = started
                key_str = via_hid.get_str(handle, ID_LAST_KEY)
                raw_str = via_hid.get_str(handle, ID_RAW)
                travel_str = via_hid.get_str(handle, ID_TRAVEL)
                sample = parse_poll(key_str, travel_str, seq, act_pm)
                seq = (seq + 1) & 0xFF
                if sample is not None:
                    raw = RAW_RE.search(raw_str or "")
                    if raw is not None:
                        sample.raw = int(raw.group(1))
                    tracker.update(sample)
                    target = sample.travel_pm
            travel += (target - travel) * 0.35
            peak = decay_peak(peak, travel)
            # The id 20 label maps through keymap_labels right away: no press
            # is required to show the key name, released keys included.
            state = make_state(sample, int(round(travel)), int(round(peak)))
            sys.stdout.write(CURSOR_HOME + render_to_string(state, args.height) + CLEAR_END)
            sys.stdout.flush()
            if args.seconds is not None and started - START >= args.seconds:
                break
            delay = (1.0 / args.fps) - (time.monotonic() - started)
            if delay > 0:
                time.sleep(delay)
    finally:
        if original != 1:
            via_hid.set(handle, ID_DEBUG_FEED, original)


def run_stream_hid(args, handle=None):
    """Live 500 Hz stream backend: frames drive the bar without interpolation."""
    import via_hid

    if handle is None:
        handle = via_hid.open_via()
    tracker = Tracker()
    peak = 0.0
    current = None
    travel = 0
    last_draw = 0.0
    try:
        via_hid.set(handle, ID_STREAM_ENABLE, 1)
        while True:
            started = time.monotonic()
            result = via_hid.read_dispatch(handle, 20)
            if isinstance(result, Sample):
                tracker.update(result)
                current = tracker.sample
                travel = current.travel_pm if current is not None else 0
                peak = max(peak, travel)
            if started - last_draw >= 1.0 / args.fps:
                last_draw = started
                peak = decay_peak(peak, travel)
                state = make_state(current, travel, int(round(peak)))
                sys.stdout.write(CURSOR_HOME + render_to_string(state, args.height) + CLEAR_END)
                sys.stdout.flush()
            if args.seconds is not None and started - START >= args.seconds:
                break
    finally:
        via_hid.set(handle, ID_STREAM_ENABLE, 0)


def run_stream(args, samples):
    tracker = Tracker()
    peak = 0.0
    for sample in samples:
        started = time.monotonic()
        tracker.update(sample)
        current = tracker.sample
        travel = current.travel_pm if current is not None else 0
        peak = decay_peak(peak, travel)
        state = make_state(current, travel, int(round(peak)))
        sys.stdout.write(CURSOR_HOME + render_to_string(state, args.height) + CLEAR_END)
        sys.stdout.flush()
        if args.seconds is not None and started - START >= args.seconds:
            break
        delay = (1.0 / args.fps) - (time.monotonic() - started)
        if delay > 0:
            time.sleep(delay)


START = time.monotonic()


def main(argv=None):
    global START
    parser = argparse.ArgumentParser(description="HHKB analog depth viewer")
    parser.add_argument("--backend", choices=("poll", "stream", "auto", "replay", "demo"),
                        default="poll",
                        help="poll: VIA id polling, stream: 500 Hz depth frames, "
                             "auto: probe id 41 and pick stream when available")
    parser.add_argument("--replay", metavar="FILE", help="jsonl replay file for --backend replay")
    parser.add_argument("--height", type=int, default=24, help="bar height in rows (default 24)")
    parser.add_argument("--fps", type=float, default=60.0, help="redraw rate (default 60)")
    parser.add_argument("--seconds", type=float, help="auto-exit after this many seconds")
    args = parser.parse_args(argv)

    if args.backend == "replay" and not args.replay:
        parser.error("--backend replay requires --replay FILE")

    START = time.monotonic()
    sys.stdout.write(HIDE_CURSOR)
    sys.stdout.flush()
    try:
        if args.backend in ("poll", "stream", "auto"):
            import via_hid

            handle = via_hid.open_via()
            backend = args.backend
            if backend == "auto":
                try:
                    backend = "stream" if via_hid.get(handle, ID_STREAM_CAP) == 1 else "poll"
                except Exception:
                    backend = "poll"
            if backend == "stream":
                run_stream_hid(args, handle)
            else:
                run_poll(args, handle)
        elif args.backend == "replay":
            run_stream(args, load_replay(args.replay))
        else:
            run_stream(args, synthetic_demo())
    except KeyboardInterrupt:
        pass
    finally:
        sys.stdout.write(SHOW_CURSOR + "\n")
        sys.stdout.flush()
    return 0


if __name__ == "__main__":
    sys.exit(main())
