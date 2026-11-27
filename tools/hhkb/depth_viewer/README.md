# HHKB analog depth viewer

Host-side demo that shows the last pressed key's analog travel as a vertical
bar from 0 to 100 percent, redrawn at 60 fps. It talks to the currently
flashed firmware over the VIA raw HID interface, so it needs no firmware
change or reflash.

## Run

```sh
uv run --with hidapi python3 tools/hhkb/depth_viewer/viewer.py
```

The device is `0xCAFE:0x4014`. The tool opens the VIA interface (usage page
`0xFF60`, usage `0x61`, or interface 1 when hidapi reports zero usage values),
enables the firmware EC debug feed (VIA id 19), samples it, and restores the
previous debug state on exit.

Options:

- `--height N`: bar height in rows (default 24)
- `--fps N`: redraw rate (default 60)
- `--seconds N`: exit automatically, useful for smoke tests

Ctrl+C exits cleanly and restores the cursor and debug flag.

## Backends

- `--backend poll` (default): live device. Reads VIA id 20 (last key),
  id 21 (raw/base/peak) and id 22 (travel) and interpolates between samples
  so the bar moves smoothly at the display rate.
- `--backend stream`: live device on the 500 Hz depth stream (VIA ids 40/41,
  see [`via-debug.md`](../../../keyboards/hhkb/docs/en/via-debug.md)). The
  viewer enables the stream in a try, disables it in a finally, and drives the
  bar straight from the frames without interpolation.
- `--backend auto`: live device; probes id 41 and picks `stream` when the
  firmware answers 1, otherwise `poll`.
- `--backend replay --replay FILE`: plays a jsonl file where each line is
  `{"t": ms, "frame": "hex"}` or a plain hex frame. No device needed.
- `--backend demo`: built-in synthetic timeline (slow press to 40 percent,
  hold, deeper press to 95 percent, hold, release, then a fast tap), looping.

All backends use the same renderer, so replay and demo are hardware free.

## Sampling limit

The poll backend samples at 50 Hz. The firmware debug feed only emits a new
sample every 20 ms, so faster polling returns no new data; the viewer smooths
between updates to keep the 60 fps bar fluid. For full-rate data use
`--backend stream` with a firmware image that provides the depth stream.
