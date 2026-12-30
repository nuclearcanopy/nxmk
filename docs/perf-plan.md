# Performance implementation plan (2026-11 audit)

Working tracker for the perf audit implementation. Check boxes as each item is
implemented AND verified. Hardware is unavailable: only items verifiable via
host tests, builds, image gates, or disassembly diffs are in scope now; the
rest sit in Phase D (deferred until the keyboard is back).

Baseline (commit d3ca326e): text 59100 / data 8 / bss 16272.
Verification builds go in /tmp/nxmk-impl*; never touch build/hhkb-script
(and NEVER `build_all.sh -c`). Gates: tools/nxmk/check_image.sh. Host tests:
`bash tests/run_all_tests.sh` under `nix shell` clang/nodejs/uv/cmake.

## Phase A: bug fixes + free CPU wins (no size/flag changes)

- [x] A1. Route VIA id 65 ("Bottom dead zone") past the `id > 29` reject in
      `keyboards/hhkb_pro/modules/via_settings/hhkb_via_controls.c:79`
      (handlers exist in ec_settings.c:740/760). Verify: host tests; add or
      extend a test if the suite covers via_controls dispatch.
- [x] A2. Remove the soft divide from the TIM2 ISR: precompute the frame
      count when the scan period changes (`update_scan_period`,
      keyboards/hhkb_pro/modules/ec/matrix.c:57) instead of
      `(nominal + 2000U) / 4000U` in `sof_lock_step` (sof_lock.c:85).
      Verify: host tests (scan_pipeline/sof tests), disasm shows no
      __aeabi_uidiv in TIM2 path.
- [x] A3. Early-out `combos_process_event` when no combo is defined, before
      the layer lookup + `to_via_keycode` (dmk_core/features/combos.c:269).
      Verify: host tests (combo tests must still pass).
- [x] A4. Replace the heartbeat divide `now / pdMS_TO_TICKS(500)` with a
      power-of-two mask (indicators_system.c:40). Verify: build + host tests.
- [x] A5. Fix battery wait ordering: the 100 ms battery wait is clamped back
      to 1 ms by the mounted check (app_usb_tinyusb.c:286-293). Logic-level
      fix now; flag as needs on-target battery test in Phase D.
- [x] A-commit: run full host test suite, build, gates; commit Phase A as
      separate logical commits; push.

## Phase B: scan-safe LTO (measured -2252 B; landed: -2228 B, text 56944)

- [x] B1. Rebuild post-Phase-A reference in /tmp/nxmk-impl-ref; disassemble
      scan/ISR TUs (classic_matrix, ec/matrix, rapid_trigger, sof_lock,
      dcd_stm32_fsdev, freertos port).
- [x] B2. Add global `-flto -fno-ipa-icf` (compile + link) and `-fno-lto`
      COMPILE_OPTIONS on the six scan/ISR TUs. (`-fno-ipa-icf` is required:
      gcc-arm 15.2 lto1 ICEs on mixed LTO/non-LTO without it.)
- [x] B3. Verify: build links, .bin produced, check_image.sh passes,
      scan/ISR instruction streams byte-identical to B1 (modulo addresses),
      vector table intact, RamFunc placement intact. Record new size.
- [x] B4. Host test suite still green. Commit + push.

## Phase C: safe size trims (landed: text 55896 / bss 16088 at d380bcea)

- [x] C1. Consumer-keycode switches -> one shared u16 table
      (vial.c:172-196, 263-290). Mapping preserved verbatim; verify via
      host test covering to/from_via_keycode round-trip (add if missing).
- [x] C2. Keymap layers 2/3 derived at init instead of stored
      (keyboards/hhkb_pro/config.h:225-250, vial_storage_init_default).
      FIRST check whether layers really differ only by the MO target
      (agents disagreed: "byte-identical" vs "except MO"); if the diff is
      messy, skip with a note. keymap_layers must stay 4.
- [x] C3. `configUSE_MUTEXES 0` + `configUSE_RECURSIVE_MUTEXES 0` gated to
      MCU_stm32l072 (FreeRTOSConfig.h:98-99). Verify: no mutex symbol in
      ELF before (confirm) and link success after.
- [x] C4. `CFG_TUD_ENDPPOINT_MAX 6`, `CFG_TUD_TASK_QUEUE_SZ 8`
      (keyboards/hhkb_pro/modules/stm32/include/tusb_config.h). Verify: build + gates.
- [x] C5. `#define NO_RGB` for the HHKB build; guard the vial rgblight
      channel blocks (vial.c:1060-1146) and confirm the keyboard.c RGB
      branch (keyboard.c:142-158) compiles out, removing the spurious
      vial_eeprom_save on RGB keycodes. Verify: host tests + size.
- [x] C6. KEPT, not removed: ids 20/21/22 are used by keyboards/hhkb_pro/tools/hhkb_via.py
      (ID_KEY/RAW/TRAVEL) and id 12 is covered by
      test_dmk_fmt_and_via_controls; they are not dead.
- [x] C7. SKIPPED with reason: vPortUpdateSysTickClock is already dropped by
      --gc-sections (0 flash bytes, verified via nm) and has a keep-delta
      test (test_tickless_clock.py); the SystemCoreClock check costs ~3
      instructions and documents a clock invariant. Removal would only add
      upstream divergence.
- [x] C8. Final: full host suite, fresh build, gates, record final size
      table delta vs baseline; update the measured size table in the hhkb
      docs if one is recorded there. Commit(s) + push.

## Phase D: deferred (hardware or owner decision required)

2026-11-29 hardware session: audit image flashed and verified (id 65 works,
settings retained, no scan regression vs baseline or pre-merge, marginally
faster). Discovered pre-existing scan saturation: raw ~1.1 ms > 1 kHz
deadline on ALL tested images; see docs/context/scan-deadline-saturation.md.
D4 (timer+DMA scan) is now the structural fix for a real, measured problem,
not just a CPU optimization.

- [ ] D1. Task stack trims (matrix 384->256 w, usb/keyboard after HWM).
      [STK] HWM diag line landed (usb_descriptors.c, prints free words for
      all three tasks under HHKB_SCAN_DIAGNOSTICS); flash + readout pending.
- [ ] D2. USB task 2 ms wait clamp relax + tickless engagement: needs
      enumeration/replug/suspend soak on hardware.
- [ ] D3. Full-LTO variant (-4432 B): needs on-target scan timing check
      ([SCAN]/[LAT] diag) before adopting over scan-safe LTO.
- [ ] D4. Timer+DMA-sequenced acquisition (~40% CPU): design doc first;
      scope + jitter validation on hardware; weigh upstream-merge cost.
- [ ] D5. Discharge-window deferred work (~10% scan CPU): hardware timing
      validation.
- [ ] D6. EEPROM bank-2 RWW placement (save-time jitter): verify RM0376 +
      HHKB_STALL_DIAG on hardware.
- [ ] D7. Release build variant with DEBUG_CONSOLE/SCAN_DIAGNOSTICS off
      (~2.5-3.5 KB): owner decision on shipping config.
- [ ] D8. NO_MOUSE / NO_ONESHOT / legacy-migration removal: owner decision
      (user-visible Vial feature loss).
- [ ] D9. HHKB_IDLE_SLOW_SCAN=1: owner decision (first-press latency
      trade-off).
- [ ] D10. ADC SMPR settle-fold (~7% scan): scope A/B required, recal risk.

## Housekeeping

- [x] H1. README: drop `-c` from the build example (it wipes
      build/hhkb-script incl. irreplaceable .hfb artifacts; keep-out doc
      forbids it). Note the demo .hfb backup is in /tmp (volatile).
- [x] H2. Update docs/context: perf-audit summary topic file + INDEX line.
