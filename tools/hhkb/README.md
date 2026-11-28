# HHKB flash tooling

Checked-in, hardware-free-testable tooling for nxmk HHKB Hybrid flash
sessions. One command per task; no copy-pasted notes, no /tmp scripts.
Everything imports and tests on a machine with no keyboard; HID access
needs root (hidapi libusb backend on this host reports `usage_page 0`
for every interface, so the tools select by `interface_number`:
1 = VIA raw HID, 2 = debug console).

| Tool | Task |
| --- | --- |
| `make_image.py` | build and name the `.hfb` from a built `.bin` |
| `flash_and_verify.py` | preflight, arm Bank 1, flash, verify version |
| `console_capture.py` | timestamped console log plus prefix summary |
| `stream_probe.py` | depth-stream stall watchdog and live depth bar |
| `hhkb_via.py` | shared library (VIA framing, console lines) |
| `hhkb_flasher.py` | the existing PFU-protocol flasher (called by the flow) |
| `patch_hybrid_hfb.py` | container assembly and checks (called by the flow) |

## Prerequisites

The HID python (hidapi is not in the repo venv):

```bash
PY=$(nix shell --impure --expr 'let pkgs = import (builtins.getFlake "nixpkgs") {}; in pkgs.python3.withPackages (p: [ p.hidapi ])' -c which python3)
```

`sudo -A` supplies the password through the desktop askpass. Do not run
any of this over a hub that powers the keyboard off when the machine
suspends; a 240 s capture must run uninterrupted.

## Flash window runbook

All commands from the repo root.

### 0. Build and name the image (before the window)

```bash
python3 tools/hhkb/make_image.py build/hhkb-script/nxmk_hhkb_stm32l072.bin \
    --stock HHKB800_FW_A048.hfb --tag my-change
```

It prints the bin sha256, image sha256 and size, names the file
`nxmk-my-change-<sha8>.hfb`, and ends with the exact `flash_and_verify.py`
command to run next. The factory template is not in the repo (pass
`--stock` or set `HHKB_STOCK_HFB`). Use `--stm32-only` only for the
experimental container with a blank nRF image.

### 1. Dry run (preflight without touching the keyboard)

```bash
sudo -A "$PY" tools/hhkb/flash_and_verify.py nxmk-my-change-<sha8>.hfb \
    --expect-sha256 <image sha256> --expect-version <version substring> --dry-run
```

Prints the full command plan. Preflight checks the file, its sha256, the
282,672-byte Hybrid size, the `AHUX01` model, the Bank 2 vector table
exactly as `patch_hybrid_hfb.py` checks it, and both container CRCs. Any
failure aborts before anything is armed.

### 2. Flash and verify (the one command)

```bash
sudo -A "$PY" tools/hhkb/flash_and_verify.py nxmk-my-change-<sha8>.hfb \
    --expect-sha256 <image sha256> --expect-version <version substring>
```

What it does, in order: preflight; checks the keyboard answers and
records the current version (id 28); arms Bank 1 (VIA `37=1` then
`64=1`, the keyboard restarts into the stock PFU Bank 1 firmware); waits
for the PFU interface; runs `tools/hhkb/hhkb_flasher.py` (about 165 s);
waits for `CAFE:4014` to come back; reads id 28 and compares it to
`--expect-version`. Exit 3 means the version does not match: do not
trust the flash.

Always pass `--expect-version`. The flasher itself only verifies
enumeration; the version read is the only proof the image booted. Use
the version substring printed by the build, e.g. the date component of
`DMK_FW_VERSION`.

### 3. Console capture (always after a flash)

```bash
sudo -A "$PY" tools/hhkb/console_capture.py --seconds 240 \
    --out console-$(date +%Y%m%d-%H%M%S).log \
    --summary console-$(date +%Y%m%d-%H%M%S).summary.txt
```

Enables VIA telemetry (id 23) and polling-rate diagnostics (id 24),
restores both afterwards, and writes `<epoch> <text>` per line plus a
summary: counts per bracketed prefix (`[VIA]`, `[SCAN]`, `[LAT]`, ...),
first/last arrival per prefix and arrival interval stats (mean, median,
max, min). Add flags with `--flag ID` (19, 25, 62, 67); `--no-restore`
keeps them on.

The console drains about one 32-byte packet per USB report-complete, so
long lines arrive slowly and any run under 240 s is inconclusive. Lines
that span packets are reassembled; a trailing partial line is kept and
marked `<partial>`.

What to look for (details: `keyboards/hhkb/docs/en/via-debug.md`):
`[SCAN] ... work_max=<us>` headroom below the scan period, `miss=0`,
`q_full=0`; `[LAT] age_max` and `err` stable; `[VIA] ... tx_fail` and
`pend` flat at 0; no `[EEPROM] write failed`. The first interval after
changing settings is meaningless (threshold cache rebuild).

### 4. Stream probe (stall watchdog and depth demo)

```bash
sudo -A "$PY" tools/hhkb/stream_probe.py --seconds 30 \
    --out stream-$(date +%Y%m%d-%H%M%S).csv
```

Enables the 500 Hz depth stream (id 40, capability probe id 41), decodes
the 12-byte frames (magic `0xA5`, version, pressed, col, row, raw,
travel per-mille, actuation per-mille, sequence), draws a live 0..100
depth bar for the active key (`--plain` for line output, `--no-bar` for
statistics only) and reports frame count, mean/median/p99 interval, the
maximum gap with its timestamp, an interval histogram, and counts of
gaps above 3, 5, 10 and 20 ms. A 21 ms gap is a stall worth filing.

The stream is RAM-only in firmware: off at boot and after every replug.
If the id 41 probe fails the running firmware has no stream; flash a
stream-capable image first.

## What to record

- image name (contains the bin sha8), image sha256, `--expect-version`
  used, and the versions read before and after flashing.
- the console summary file (not the raw log) per session, plus any
  `[STALL]`, `[EEPROM]` or `tx_fail` lines from the raw log.
- stream probe summary when measured; note scan rate (id 13) and whether
  the SOF lock (id 61) was on, since they change timing.

## Rollback

1. **Return to stock Bank 1** (keeps nxmk EEPROM, erases the first
   128-byte page of Bank 2): with SW6 OFF, arm `37=1` then `64=1` (VIA
   **Settings -> Debug**, or `hhkb_via`'s `arm_bank1`). Arming is
   consumed on use and reads `Ready`/`Armed`/`Returning to Bank 1...`.
2. **SW6 recovery** is the power-loss-proof path
   (`keyboards/hhkb/docs/en/backup-restore.md`).
3. Then flash a known-good `.hfb` again with
   `flash_and_verify.py --expect-sha256 ...`; keep the last verified
   image and its sha256 in the session notes.

If a flash is interrupted, the keyboard stays in stock Bank 1: rerun
`flash_and_verify.py`, it waits for either state.

## Troubleshooting

- `DeviceNotFound` or permission errors: the keyboard is absent or the
  process is not root. `lsusb` must show `cafe:4014` (nxmk) or `04fe`
  (stock Bank 1).
- Flasher cannot find a device: the Bank 1 transition needs a few
  seconds; `flash_and_verify.py --wait-pfu` polls up to `--timeout`.
- Console log is empty: diagnostics flags default off, and the capture
  only enables 23/24; add `--flag` for the rest.
- Tests (no hardware needed): `bash tests/run_all_tests.sh`, or just the
  tooling tests: `uv run python3 -m unittest discover -s tests -p "test_*.py"`.
