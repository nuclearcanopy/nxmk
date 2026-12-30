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

## Fixed so far (2026-11-29, measured on hardware)

Steady-state fast path in `hhkb_matrix_scan_raw` (commit after e407d554):
when every cache cell is rebuilt, no key is mid mode-transition, mode
inputs are unchanged and no debug feed is active, per-key work collapses
to threshold compare + lockout. Measured per-scan processing 648 -> 472 us
(phase probes), raw 1101 -> 1032 us, effective 781 -> 810 Hz, and the SOF
lock now acquires (`[LAT] lock=1`, err +-2 ticks) where it never did before.
Equivalence is asserted bit-for-bit by tests/hhkb_classic/
test_scan_steady_path.py (4320 samples, ASAN/UBSAN) and typing was
confirmed on the unit.

Also found: the per-key phase probes themselves cost ~150 us/scan, so they
are now behind `HHKB_SCAN_PHASE_DIAG` (default 0). Any timing number taken
with them enabled is inflated.

## Tested and REFUTED: shortening the analog timings (2026-11-29)

Upstream dmk shipped `86fba293` (row settle 3 -> 2 us wired, discharge
timed from the PC8 assertion edge with a 2 us minimum instead of 4 us
from an earlier origin) and `1afeba47` (ADC stop-and-discard guard split
so the ADSTP wait overlaps settling, stale-completion discard still
immediately before ADSTART). Ported onto the fork scan path on branch
`perf/port-upstream-scan-timings`, host suite green, flashed and
measured: raw 1031 -> 1036 us, 810 -> 809 Hz. **No change beyond noise**
(band 1026-1038 us). The predicted ~60 us from the settle reduction did
not appear.

What that rules out: the IRQ-masked window (~450 us/scan, ~7.5 us/cell)
is NOT dominated by the settle spin, and the 4 us discharge window was
already fully absorbed by per-key processing (the measured residual
discharge wait was only 33 us/scan, 0.55 us/cell). So per-cell wall time
is dominated by something other than the two programmed delays:
candidates are peripheral register access cost on this bus (each TIM2,
ADC and GPIO access is an APB transaction), the EOC poll loop, and loop
overhead. Note upstream reports ~780-850 us raw on its own builds, so
either their measurement boundary differs or something else in our build
accounts for the difference.

Not merged to main: it changes the sampling instant for no measured
benefit. Reconsider only alongside a phase-probe breakdown.

## MEASURED: the two-pass scan reaches 949 Hz (2026-11-29)

`HHKB_TWO_PASS_SCAN=1`, telemetry off, 14 s windows, no root:

| build | rate | raw | max |
| --- | ---: | ---: | ---: |
| one-pass (default) | 904 Hz | 1013 us | 1037 us |
| two-pass, first cut | 807 Hz | 1143 us | 1173 us |
| two-pass, lean Pass B | **949 Hz** | **963 us** | 988 us |
| two-pass, settle 2 us | **994 Hz** | **908-911 us** | 935 us |

At 994 Hz the miss counter advances by about 1 per second, i.e. roughly
994 of 1000 timer fires are serviced. Cycle is 1006 us: raw 908 plus
about 98 us of publish and peer work, so it still spills a whole period
about six times a second. Calling this 1 kHz is fair in practice but
"zero missed generations" is NOT met; the honest statement is 994 Hz
with about 6 skipped fires per second.

Session total: 781 Hz -> 994 Hz.

10 minute soak, MEASURED (604 samples, telemetry off, no root):

  rate     min 849, median 994, max 996 Hz; below 980 Hz in 1 of 604
  raw      min 890, median 898, max 914 us
  scan max min 914, median 935, max 964 us
  miss     +744 total, 1.2/s
  q_full   0

The scan itself NEVER exceeds the 1 ms frame (worst 964 us over ten
minutes). The residual 1.2 misses/s come from the cycle, not the scan:
median raw 898 plus about 108 us of publish and peer work is 1006 us, so
it spills a period about once a second. Closing that is now publish-path
work, not scan work.

Under typing load, MEASURED over 40 s with the scan counters and
/dev/input/event2 read simultaneously (28 presses, 41 keys/min, light
typing):

| metric | idle | typing |
| --- | ---: | ---: |
| rate median | 994 Hz | 989 Hz |
| rate minimum | 849 Hz | 676 Hz |
| raw median | 898 us | 910 us |
| worst scan | 964 us | 968 us |
| miss | 1.2/s | 7.2/s |
| q_full | 0 | 0 |
| chatter | 0 | 0 |

The scan still never exceeds the 1 ms frame under load, and correctness
holds (no queue overflow, no chatter). What grows is the cycle, not the
scan: publishing real key events costs more than publishing none, so the
cycle spills a period about seven times a second instead of once, and
the worst single second fell to 676 Hz. That again points at the publish
path rather than acquisition. Note the typing was light; a faster typist
would load it harder, so treat 989 Hz as an upper-ish bound for this
test rather than a worst case.

Typing fidelity, MEASURED on the same build over 30 s of normal typing
read from /dev/input/event2: 170 presses, 169 releases, **0 suspected
chatter** (no same-key re-press under 15 ms), no key stuck repeating.

Model identity, finally settled: the stock PFU bootloader reports its
USB product string as "Happy Hacking Keyboard Professional HYBRID
Type-S", so the unit IS the Hybrid Type-S. The PD-KB401W in the original
brief was test-fixture data.

The first cut was SLOWER than one-pass. Cause, and a lesson worth
keeping: Pass B built its `scan_pending_t` with an aggregate
initialiser and called `scan_prepare_pending`/`scan_report_pending`
unconditionally. The one-pass loop deliberately assigns those fields
individually (there is a comment in the source saying GCC emits a
memset per key otherwise) and guards both helpers with
`__builtin_expect(feed_travel, 0)`. Matching that was worth **180 us
per scan**, i.e. 807 -> 949 Hz. Structure alone was not enough; the
per-cell constant factor mattered as much.

Remaining gap: cycle at 949 Hz is 1054 us, raw 963 plus about 91 us of
publish and peer work, so raw needs about 909 us. The sweep measured
each microsecond of row settle at about 56 us of raw, and upstream dmk
already ships a 2 us settle, so `HHKB_TWO_PASS_SETTLE_US` defaults to 2
and projects to roughly 907 us. Built and packaged, not yet measured.

## MEASURED: the delay sweep, and why two-pass is the answer (2026-11-29)

Method: HHKB_SCAN_PHASE_DIAG build, VIA ids 68 (discharge us), 69
(settle us), 70 (defer the per-key logic out of the window),
`keyboards/hhkb_pro/tools/scan_sweep.py`, 7 s per point, telemetry off, no root.
Reproduced twice within 5 us. NOTE: this build carries the per-cell
phase probes, which cost about 140 us per scan, so raw here is inflated
by that much against a shipping build.

One-pass (per-key logic inside the discharge window):

| nominal discharge | raw | rate |
| ---: | ---: | ---: |
| 2 us | 1149 us | 803 Hz |
| 4 us | 1152 us | 802 Hz |
| 6 us | 1157 us | 800 Hz |
| 8 us | 1153 us | 798 Hz |
| 10 us | 1222 us | 755 Hz |
| 12 us | 1334 us | 694 Hz |

Flat to 8 us, then linear. **That measures the in-window processing at
about 8 us**: below it the nominal window is dead weight, which is
exactly why porting upstream's shortened constants changed nothing.

Two-pass prototype (logic moved out, buffer classified afterwards):

| nominal discharge | raw | rate |
| ---: | ---: | ---: |
| 2 us | 986 us | 927 Hz |
| 3 us | 999 us | 915 Hz |
| 4 us | 1044 us | 874 Hz |
| 6 us | 1170 us | 790 Hz |
| 8 us | 1285 us | 719 Hz |

Now the discharge is pure spin and costs about 50 us of raw per
microsecond. Settle behaves the same: 2 us 990, 3 us 1046, 4 us 1121.

At equal nominal discharge (4 us) two-pass saves 108 us of raw. At its
best measured point (discharge 2, settle 3) it is 986 us instrumented,
which projects to about 846 us on a shipping build, i.e. a cycle near
939 us and **above 1 kHz with roughly 60 us of margin**. That is the
first configuration measured on this unit that clears the target.

### The analog gate passed

Two-pass shortens the REAL discharge from about 8 us to the nominal
value, so it is not analog-neutral and had to be checked. Method: EC
telemetry sampled for 25 s at discharge 2 and at 8, per-cell median of
(raw - calibrated baseline), matched by cell identity, 30 cells with at
least 3 samples each. Result: median difference **+0.8 counts**, range
-6 to +260 where the single large value is a key that was touched.
Against a press travel near 2400 counts that is no shift. Shortening
the real discharge to 2 us does not move the analog path on this unit.

Caveat: thresholds were calibrated under the old timing, so a
production switch should still be followed by a calibration check.

## EEPROM writes cost deadline misses, and SRAM residency is not enough

MEASURED on the two-pass build, telemetry off, scan counters only, no
stall-diag build available: toggling a stored setting (LED mode, which
marks the settings record dirty) roughly doubles the deadline-miss rate,
from about 44/s at baseline to 86-99/s, while the per-scan `max` stays
near 1000 us.

That signature matters: scans are being SKIPPED, not stretched. A
stretched scan would raise `max`. So the NVM stall is blocking
flash-resident code BETWEEN scans (the publish path in matrix.c,
FreeRTOS, the USB task), not the RAM-resident acquisition itself.
Making the scanner SRAM-resident therefore does not buy immunity on its
own, which is the same lesson as the flash-resident scan tables.

Our EEPROM fragment offsets, from hhkb_compact_storage.inc, relative to
0x08080000: 0x480, 0x524, 0x5b4 in the first 3 KB, and 0xda0, 0xd00,
0x1370, 0x170c beyond it, plus status 0x348 and CRC 0x370. If the bank
split is at 0xC00 as reviewed, writes are spread across both EEPROM
banks while code executes from flash bank 2, so some writes should be
cross-bank safe and some not. Attributing that needs a stall-diag build
(`flash_max_us` and the write-call counter), which is still owed.

## Measurements need no root (2026-11-29)

`hhkb_via.py` uses hidapi built against libusb, which needs
/dev/bus/usb and therefore sudo, and the askpass prompt killed most
measurement attempts this session. The kernel hidraw nodes already
carry a logind ACL granting the seat user rw, so
`keyboards/hhkb_pro/tools/via_hidraw.py` talks to them directly: settings and
console diagnostics now need no root at all. Flashing still does,
because the PFU path is upstream's `hhkb_flasher.py`.

Interface order matters and is not the hidraw numbering, and the node
numbers SHIFT across re-enumerations: interface 1 was /dev/hidraw2 at
one point in the session and /dev/hidraw1 later. Always select by USB
interface number, never by node order.

Also useful: the nixpkgs `hidapi` python package ships BOTH backends,
`hid` built against libhidapi-libusb (needs /dev/bus/usb, i.e. root)
and `hidraw` built against libhidapi-hidraw (works through the ACL).
So an unmodified tool that does `import hid` can be pointed at the
root-free backend with a one-file shim on PYTHONPATH. That makes the
flashing path technically runnable without root too, but flashing is a
privileged, hardware-writing action and the project rule is to run it
under `sudo -A`; do not route around that gate without asking.

Trap worth knowing: an unimplemented VIA id is NOT rejected visibly.
`vial_process_packet` has already copied the request into the response,
so a GET of an unknown id echoes back and reads as a plausible value of
0. `ViaHidraw.handled()` probes with a known byte to tell a real value
from an echo. Without that, a sweep against the wrong firmware build
silently "works" and reports nonsense.

## Clean A/B/A baseline on one build (2026-11-29, MEASURED)

prefetch + SRAM tables build, 14 s windows, no root, telemetry toggled
in-place so the comparison is on one image:

| condition | rate | raw | max |
| --- | ---: | ---: | ---: |
| 1 kHz, telemetry OFF | 904 Hz | 1012-1016 us | 1037-1045 us |
| 1 kHz, telemetry ON | 849 Hz | 1012-1014 us | 1717-1724 us |
| 500 Hz, telemetry OFF | 498 Hz | 1000-1001 us | 1028 us |

With telemetry off, max minus raw is about 25 us: the scan is
consistent and the outlier is entirely telemetry. At 500 Hz the miss
counter is frozen (zero misses). Cycle at 904 Hz is 1106 us, i.e. raw
1013 plus about 93 us of publish and peer work, so raw needs to reach
roughly 907 us for 1 kHz, about 106 us away.

## SOLVED: the ~1900 us outlier was EC telemetry (2026-11-29)

VIA debug flag 19 (DEBUG_FLAG_TOPRE, "EC Matrix Diagnostics") was ON in
this unit's saved settings. When set, one scan every 20 ms runs the full
per-key normalize and debug-feed path for all 60 cells inside
hhkb_matrix_scan_raw. MEASURED, same unit, 14 s windows, flag 24 only:

| flag 19 | rate | raw | max |
| --- | ---: | ---: | ---: |
| ON | 849 Hz | 1013 us | 1724 us |
| OFF | **904 Hz** | 1012 us | **1038 us** |

So it accounts for the entire outlier (max collapses to raw + 26 us, the
scan becomes consistent) and for 55 Hz. It also explains the historical
"~21 ms recurrence": a 20 ms wall-clock gate plus the scan duration.
Period-independent, which is why it survived the 500 Hz test.

The flag defaults to 0 in code (`ec_settings.c:116`, `:418`) and is
restored from EEPROM (`:441`), so this was a stale persisted setting,
not a code default.

**Measurement hygiene rule: verify flag 19 is 0 before trusting any
scan number.** Every figure recorded earlier in this session, including
the 781 / 810 / 849 Hz progression, was taken with it ON.

## The 500 Hz discriminating test (2026-11-29, MEASURED)

Set scan rate id 13 = 3 (2000 us period) over VIA, read the same
counters, restore id 13 = 4. Zero code. Results:

- `miss` STOPS GROWING entirely at 500 Hz (frozen count across all
  readings) and actual settles at 498-499 Hz. So the deadline misses at
  1 kHz are pure overrun, not a scheduling pathology.
- raw is 1016 us at 500 Hz vs 1024-1031 us at 1 kHz, i.e. the raw scan
  is period-independent real work.
- **The ~1900 us outlier PERSISTS at 500 Hz** (max 1879-1919 us) with
  zero misses. That refutes the "coalesced double scan" and
  "overrun artifact" explanations: something genuinely stretches an
  individual scan pass by ~900 us, independent of the period. Still
  unexplained; it is now the top open question.

Accounting identity, confirmed from the source: `missed` counts
`notifications - 1`, i.e. piled-up timer fires. 810 serviced + 190
piled = exactly 1000 fires/s, so the cycle is quantised into whole 1 ms
periods. The "204 us outside raw" is publish plus peer-task work, and
`wake_peak_us` (~1000 us MEASURED) conflates wake latency with the
remainder of an overrunning scan, because the ISR latches its mark on a
fire that lands mid-scan. Do not read it as a millisecond of lost
scheduling.

## Flash prefetch was off (2026-11-29, FIXED, MEASURED)

`platform_init` set only `FLASH_ACR_LATENCY`. Enabling
`FLASH_ACR_PRFTEN` with it: **812 -> 849 Hz**, misses ~184/s -> ~147/s,
periodic max ~1930 -> ~1740 us, raw unchanged (the scan is already in
SRAM, so the gain is in flash-resident publish/peer code). One line.

## Scan tables were in flash (2026-11-29, FIXED)

`row_pins[]` and `col_mux_bsrr[]` were `static const` and therefore in
flash `.rodata` (0x0801cf44, 0x0801cf4c), read on every cell by the
`.RamFunc` scanner. A section attribute covers code only. The NVM-stall
immunity the RAM residency exists for did not hold. Now placed in
`.RamFunc.scan_tables` (0x2000095c, 0x20000920).

## Remaining gap to 1 kHz (~32 us plus margin)

Per-scan budget after the fix, 60 cells: IRQ-masked acquisition ~450 us
(3 us row settle = 180 us, ADC ~53 us, GPIO/ADSTP/EOC the rest), key
processing ~320 us, discharge wait ~33 us, and ~230 us of loop and
prologue/epilogue overhead (mux writes, TIM2 reads, snapshot,
scan_prepare_pass, final flush, publish).

Candidates, cheapest first:
1. REJECTED: skipping the ADSTP spin and stale-EOC clear in
   `adc_start_sample` unless a prior sample timed out saves only ~12-30
   us/scan and breaks the reviewed invariant asserted by
   test_review_regressions.test_adc_timeout_does_not_return_stale_dr
   (a stale completion must always be discarded). Not worth it.
2. Trim the fixed prologue/epilogue (revision-gate the per-scan snapshot
   and cfg prep, perf-audit F5).
3. Row settle 3 -> 2 us (180 -> 120 us) ONLY with a scope A/B: the audit
   rates this HIGH risk for signal integrity and recalibration.
4. Timer+DMA-sequenced acquisition (perf-plan D4): removes the masked
   window entirely, the only change that reaches 1 kHz with real margin.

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
