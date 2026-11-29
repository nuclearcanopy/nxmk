# Scan deadline saturation at 1 kHz (measured 2026-11-29)

The raw EC scan takes ~1085-1133 us on the Hybrid ANSI unit, over the 1 ms
period: actual rate 774-786 Hz, `miss` grows ~210-220/s, `q_full=0`. Typing
still works; reports just arrive at ~780 Hz.

## What it is NOT (A/B flashed, same unit/host/settings, flag 24 only)

- Not the 2026-11 perf audit: audit image 1101 us / 781 Hz vs baseline
  d3ca326e 1102-1133 us / 774 Hz (audit marginally better).
- Not the upstream dmk merge: pre-merge fc177189 measures 1084-1100 us.
- Not settings: SOF lock on/off (id 61), RT mode on/off (id 3), EC telemetry
  on/off (id 23) all change nothing; oversampling (id 18) confirmed 0.
- Not console/VIA load: identical with all diagnostics output off.

## Reference points

- 2026-11-26 session (opencode-handoff.md): best recorded state was
  work_max 968 us with idle misses 25-50/s already a known-open issue
  ("unexplained ~21 ms periodic stall"), built from perf/hhkb-sof-lead
  overlays with the PINNED arm-gcc 15.3.1, not nix 15.2.rel1.
- Code-derived budget (2026-11 audit) says ~530-570 us/scan: measured is
  ~18 us/key vs ~9 us/key budgeted. The gap is unexplained; the budget may
  miss per-key waits, or per-key overhead is real and instrumentable.
- RESUME.md: "raw max 1494 us ... miss climbs linearly" was already seen.

## Open leads (next hardware session)

1. Build with the pinned arm-gcc 15.3.1 and compare raw (toolchain delta).
2. Per-phase scan instrumentation: timestamp acquisition vs processing vs
   publish inside hhkb_matrix_scan_raw to find the extra ~9 us/key.
3. [LAT] lines never arrive while [SCAN] prints (console ring 127 B drops
   the second line); shorten [SCAN] or alternate lines to get lock data.
4. The ~21 ms periodic stall from the Nov-26 notes was never root-caused.
5. Consider scan rate id 13 = 3 (2 kHz period 500 us? no: rate 3 = 2 ms)
   as a stopgap if 780 Hz effective is unacceptable; or the timer+DMA
   acquisition rewrite (perf-plan D4) which removes the busy-waits.

Measurement method: tools/hhkb bench flow, 30 s windows, flag 24 only
(/tmp/scan_only.py pattern; see perf-audit-2026-11.md for the audit).
