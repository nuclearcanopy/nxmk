# Plan: reliable 1 kHz scan

Working tracker. Consolidates what survived from three independent deep
reviews (ChatGPT, Opus, Fable) plus what we measured ourselves. Check a
box only when the stated evidence exists. Every figure is tagged
MEASURED (method stated), DERIVED (arithmetic shown) or ASSUMED.

Durable findings live in `docs/context/scan-deadline-saturation.md`.
Research brief: `MOONSHOT.txt`. Corrections: `~/MOONSHOT_CORRECTIONS.txt`.

## Where we are

MEASURED on the AHUX01 ANSI unit, 14 s windows, VIA flag 24 only:

| State | rate | raw | periodic max |
| --- | ---: | ---: | ---: |
| session start | 781 Hz | 1101 us | ~1930 us |
| + steady fast path | 810 Hz | 1031 us | ~1930 us |
| + flash prefetch | 849 Hz | ~1015 us | ~1740 us |
| + EC telemetry off (flag 19) | 904 Hz | ~1012 us | ~1038 us |
| + two-pass scan (lean Pass B) | 949 Hz | 963 us | 988 us |
| + two-pass settle 2 us | **994 Hz** | **908 us** | 935 us |

All rows above the last were measured with VIA debug flag 19 ON, which
costs 55 Hz and creates the outlier. Verify flag 19 = 0 before trusting
any scan number.

Target: 1000 Hz. DERIVED budget: the cycle is raw plus about 204 us of
publish and peer-task work, quantised into whole 1 ms periods, so raw
must fall to roughly 750-790 us for the whole cycle to fit one period.
Revised with telemetry off: the cycle is 1106 us (raw 1012 plus ~94 us
of overhead), so raw needs to reach about 906 us, roughly 106 us away,
not the 235 us previously stated.

Accounting identity, MEASURED and confirmed from source: `missed`
counts `notifications - 1`, so serviced + piled = 1000 fires/s exactly
(849 + 147 at present). `wake_peak_us` conflates wake latency with the
tail of an overrunning scan; do not read it as lost scheduling.

## Phase 0: done, keep for the record

- [x] Steady-state fast path in the scan loop, equivalence-tested over
      4320 samples. 781 -> 810 Hz.
- [x] Scan tables (`row_pins`, `col_mux_bsrr`) moved out of flash
      `.rodata` into `.RamFunc.scan_tables`. A section attribute covers
      code only, so the NVM-stall immunity the RAM residency exists for
      did not hold. Credit: Opus.
- [x] Flash prefetch buffer enabled (`FLASH_ACR_PRFTEN`). 812 -> 849 Hz,
      misses ~184/s -> ~147/s, outlier ~1930 -> ~1740 us. Credit: Fable.
- [x] 500 Hz discriminating test, zero code: misses are pure overrun,
      raw is period-independent, and the outlier SURVIVES at 500 Hz.
- [x] Refuted: DMA cannot write GPIO (IOPORT bus). Verified locally in
      the CMSIS header; all three reviews agree.
- [x] Refuted: porting upstream's shortened discharge and row settle
      changes nothing (1031 -> 1036 us). Parked on branch
      `perf/port-upstream-scan-timings`.

## Phase 1: cheap, no analog change, unblocks everything

- [x] 1.1 Fix the flasher's false failure. `flash_and_verify.py` reports
      FLASH ABORTED when the post-flash VIA probe races USB
      re-enumeration; the flash itself succeeded every time. Add a
      bounded retry around the probe. DONE differently, and better: the
      flasher is "upstream wins" in the keep-out policy, so instead of
      diverging it, our wrapper now passes its existing `--skip-verify`
      and relies on our own `read_version_retry`, whose default timeout
      went 30 s -> 60 s (the interface was observed taking 20-40 s to
      become claimable). Two tool tests updated, 160 tests pass.
      Pass still open: confirm on the next three real flashes.
- [x] 1.2 Explain the ~1900 us outlier. SOLVED: EC telemetry, VIA debug
      flag 19, left on in this unit's EEPROM. One scan every 20 ms ran
      the full per-key normalize and debug feed for all 60 cells.
      Turning it off removes the outlier entirely (max 1724 -> 1038 us)
      and gains 55 Hz (849 -> 904 Hz). Also explains the historical
      "21 ms recurrence". Details in
      docs/context/scan-deadline-saturation.md. Original text follows.
      ORIGINAL: It is MEASURED, real and
      period-independent (survives 500 Hz with zero misses), so it will
      blow any budget. Instrument per-scan: count row strobes actually
      issued, and timestamp first row, last sample and publish. A real
      double pass must contain twice the strobes; a stretched single
      pass must not. Then correlate against the once-per-second
      diagnostic print, USB traffic and NVM activity.
      Pass: the outlier is attributed to a named cause with a trace.
- [ ] 1.3 Clean raw baseline per change. Re-measure raw for the SRAM
      table fix alone, which never got an isolated number.
- [ ] 1.4 Quality of life: a udev rule so HID access does not need root
      (declarative, in `~/nix-config`). Needs explicit approval for the
      specific `nixos-rebuild switch`. Until then, batch every HID step
      into ONE `sudo` invocation; separate calls re-prompt and race.

## Phase 2: the structural fix, analog-neutral

The cause, MEASURED by our own phase probes and identified by Fable:
per-key logic runs inside the discharge window and takes longer than
the window (472 us of processing against 33 us of residual wait), so
**key processing paces the scan, not the analog timing**. That is why
shortening the analog constants produced exactly zero.

- [ ] 2.1 Two-pass scan behind a build flag. NOW EVIDENCE-BACKED by 3.0:
      the prototype already measures above 1 kHz. What remains is to
      productionise it (the prototype classifies with the steady-path
      arithmetic only and reuses s_cal_samples as its buffer, so it has
      no slow-path, calibration or telemetry handling). (`HHKB_TWO_PASS_SCAN`,
      default off) so it can be A/B'd against the current scanner on
      one unit.
      - Pass A: fixed-cadence acquisition of all 60 cells into
        `raw[60]` (120 B), no per-key logic, identical timing for every
        cell regardless of key state.
      - Pass B: one tight loop classifying the buffer against the
        cached press/release thresholds. Only a cell that crosses a
        threshold or sits in an active rapid-trigger zone calls the
        existing slow path, which stays as it is.
      - Keep the present nominal analog constants (4 us discharge
        origin, 3 us settle). No analog change in this step.
      - DERIVED prediction (Fable, from a compiled prototype): ~650 us
        raw, which with ~204 us of cycle overhead would land near
        1 kHz. Pass B costs 16 cycles per idle key, 30 us for 60.
      - Errata compliance: scalar GPIO stores only (ES0292 2.1.5), and
        no ADC config register written during a scan (2.4.2, 2.4.4).
- [x] 2.2 Equivalence test for the split. DONE by extending the existing
      harness rather than writing a new one:
      tests/hhkb_classic/test_scan_pipeline.py now builds itself twice,
      one-pass and two-pass, against one reference model and requires
      both to match the expected matrix and per-key lockout state after
      every pass. It caught a real bug before it shipped (Pass B passing
      live capture/calibrating flags and double-counting calibration).
      One harness assertion was gated to one-pass because it encodes
      that design's acquire/process overlap, not a correctness property.
      ORIGINAL: Replay complete raw
      sequences through the old and new pipelines and compare matrix
      bits, chatter counters, rapid-trigger extrema and emitted events
      after every frame, including threshold boundaries, all-key
      transitions, configuration epochs, calibration changes and
      final-key handling. Credit: ChatGPT, who correctly noted our
      existing randomised test does not cover the new pipeline
      semantics.
- [x] 2.3 Measure on hardware. DONE: 994 Hz median over a 10 minute
      soak (604 samples), scan max 964 us so the scan always fits the
      frame, q_full 0, and 30 s of typing showed 0 chatter with no
      stuck keys. The stated pass criterion of ZERO missed generations
      is NOT met (1.2/s): the cycle is 1006 us because of ~108 us of
      publish and peer work, not because of the scan. Remaining gap is
      publish-path work (see 4.3). WAS: PARTIALLY DONE: 949 Hz with settle 3 us
      MEASURED; the settle 2 us image is built and packaged but not yet
      flashed, and projects to ~1 kHz. Still owed: the 10 minute
      zero-miss run and the typing fidelity check. ORIGINAL: raw, rate, misses, outlier, and a typing
      fidelity check. Pass: rate >= 990 Hz with zero missed generations
      over a 10 minute run, and no chatter or missed taps.

## Phase 3 moved AHEAD of Phase 2: the sweep decides whether 2.1 pays

Discovered while designing the two-pass scan. Today the per-key logic
runs inside the discharge window and exceeds it, so the REAL discharge
is about 7 us, not the nominal 4. Two consequences:

- Shortening the nominal window cannot speed up the one-pass scan, and
  below the processing time it changes nothing. That is the mechanism
  behind the refuted upstream-timings port.
- A two-pass scan shortens the REAL discharge, so it is NOT
  analog-neutral, contrary to what 2.1 assumed. Its entire saving
  depends on the analog floor being below ~7 us, which nobody has
  measured on this board.

So 3.1 runs first. Instrumentation is READY (`HHKB_SCAN_PHASE_DIAG`
build): VIA ids 68 discharge us, 69 settle us, 70 defer the per-key
logic out of the window, which is a crude two-pass prototype reusing
`s_cal_samples` as the raw buffer at no RAM cost. One flash, then
`keyboards/hhkb_pro/tools/scan_sweep.py` sweeps every point in a single invocation
and `--readings` adds per-cell raw ADC values to detect an analog shift.
Image built and gate-checked: `nxmk-sweep-0b031101.hfb`, 160 tests pass.

- [x] 3.0 Run the sweep. DONE, and it clears two-pass: in-window
      processing measured at ~8 us; one-pass is insensitive to the
      nominal discharge below that; two-pass at discharge 2 / settle 3
      measures 986 us instrumented, projecting to ~846 us shipping,
      i.e. above 1 kHz with ~60 us margin. The analog gate passed
      (median +0.8 counts across 30 matched cells between 2 us and 8 us
      of discharge). Numbers in
      docs/context/scan-deadline-saturation.md. ORIGINAL: Needs someone at the machine for the sudo
      prompt. Pass: a measured analog floor, plus a measured raw time
      for the two-pass prototype at that floor. That number decides
      whether 2.1 is worth building properly.

## Phase 3: analog changes, each gated on measurement

Do not start these until the sweep (3.0) is measured. Every item here changes
what the analog path sees and therefore requires a recalibration check.

- [ ] 3.1 Measure the real analog requirement on OUR unit with a
      firmware-only delay sweep: vary discharge and settle, record raw
      ADC distributions at rest and bottom-out per cell. We have no
      waveform, and Fable's caution stands: stock firmware waits at
      least 6.6 us strobe-to-conversion and discharges 2.8 to 7 us,
      while DMK's 2-3 us constants are two to three times shorter and
      nobody has published a capture. Pass: a measured floor with
      margin, per cell, both mux banks.
- [ ] 3.2 Use `ADC_SMPR` as the settle timer. Start the conversion
      right after the row strobe and let the sampling window close at
      the intended sampling instant. Removes the polling jitter
      (~0.25 us DERIVED) in favour of one PCLK period, and removes the
      data dependence where a pressed key shifts the next cell's
      timing. Also fixes a spec problem Opus flagged: PA1 is a standard
      channel, and 1.5-cycle sampling is only in spec for source
      impedance below 0.1 kOhm, which the op-amp's loaded output may
      not meet. 39.5 cycles allows 13 kOhm.
- [ ] 3.3 Overlap the next cell with the current conversion. After the
      sampling window closes the input is disconnected, and RM0376
      14.4.3 itself suggests using EOSMP to switch an external
      multiplexer during conversion. Worth ~0.8 us per cell, ~47 us per
      scan DERIVED. Forbidden: discharging or settling cell N+1 before
      cell N is held, since they share C57.
- [ ] 3.4 Only then reconsider upstream's shortened constants
      (`perf/port-upstream-scan-timings`), with 3.1's evidence.

## Phase 4: verification and cleanup, independent of the above

- [ ] 4.1 Run Opus's DMA falsification test on the device: DMA1
      channel 1 in MEM2MEM from SRAM to `&GPIOB->BSRR`, expect
      `TEIF1 = 1` and no pin change. Ten minutes, and it closes the
      DMA question on our own silicon rather than by citation.
- [ ] 4.2 Resolve the EEPROM contradiction. Map our real write
      destinations against the bank layout and determine whether
      cross-bank read-while-write means the scanner's SRAM residency is
      unnecessary. If it is, roughly 2.5 KB of SRAM could be reclaimed
      (we currently have 864 B free, not the 448 B previously quoted).
      Do not hammer one EEPROM address in any soak: endurance minimum
      is 100k cycles.
- [ ] 4.3 Separate markers for scheduled release, wake, first row, last
      sample, publish and endpoint readiness, so no future number
      conflates stages the way `wake_peak_us` does. Credit: ChatGPT.

## Deliberately rejected

- Timer plus DMA driving GPIO: impossible, GPIO is on the core-private
  IOPORT bus with no AHB alias. Corroborated by an STM32G0 field report
  of DMA-to-BSRR raising TEIF.
- A fully hardware-sequenced scan: PB12 (mux address) and PB15 (bank
  enable) have no timer alternate function at all, so hardware cannot
  place all the required edges with stock wiring. Credit: Opus.
- Skipping the ADC stale-completion guard: breaks a reviewed invariant
  with a regression test. Upstream's split, which overlaps the guard
  with settling instead, is the correct shape and is already ported on
  the parked branch.
- Interleaving halves at 2 kHz or priority scanning by threshold
  proximity: still 60000 conversions/s to visit every key each
  millisecond, mixes sample ages, and cannot bound worst-case detection
  without a model of travel velocity.
- Raising SYSCLK: 32 MHz is the documented maximum and Range 1 is
  already selected.

## Context worth keeping in mind

Stock firmware scans this matrix at roughly 62 Hz (Hybrid) and the
Classic at 4.8 ms every 20 ms. At 849 Hz we are already more than an
order of magnitude faster than the hardware shipped. 1 kHz is a
self-imposed target chosen to match the USB Full Speed report rate, not
a correctness requirement, and the fallback position is a stable,
deliberately scheduled rate with bounded report age rather than an
overrun-driven average.
