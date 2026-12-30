# Performance audit 2026-11 (what landed, what's deferred)

Full tracker: `docs/perf-plan.md`. Baseline d3ca326e: text 59100 / bss 16272.
After landing (d380bcea + docs): text 55896 (-3204) / bss 16088 (-184),
448 B RAM unallocated. Scan/ISR objects byte-identical; not hardware-tested.

## Landed

- VIA id 65 (bottom dead zone) was unreachable (`id > 29` gate); now routed.
- SOF-lock divide moved out of the TIM2 ISR (`s_scan_period_ms` precomputed
  in `update_scan_period`; `sof_lock_step` gained a third parameter).
- `combos_process_event` early-outs before the layer lookup +
  `to_via_keycode` when no Vial combo is defined.
- Indicator heartbeat uses a 512 ms mask, not a divide.
- Battery 100 ms USB wait no longer clobbered by the l072 1 ms clamp.
- Global LTO with six scan/ISR TUs on `-fno-lto` (classic_matrix, ec matrix,
  rapid_trigger, sof_lock, dcd_stm32_fsdev, freertos port). `-fno-ipa-icf`
  is REQUIRED: gcc-arm 15.2 lto1 segfaults on mixed LTO/non-LTO without it.
- Consumer keycodes 0x00A8..0x00BE: one shared table in vial.c.
- Keymap layers 2/3 derived at init (weak `keymap_default_key`); the static
  keymap stores 2 layers in VIAL builds, `keymap_layers` stays 4.
- L072: `configUSE_MUTEXES 0`, Vial rgblight handlers under `#ifndef NO_RGB`,
  `CFG_TUD_ENDPPOINT_MAX 6`, `CFG_TUD_TASK_QUEUE_SZ 8`.

## Deliberately NOT removed

- VIA ids 20/21/22: used by `keyboards/hhkb_pro/tools/hhkb_via.py` (ID_KEY/RAW/TRAVEL);
  id 12 is test-covered. Not dead.
- `vPortUpdateSysTickClock`: dead caller, but gc-sections already drops it
  (0 flash bytes) and `test_tickless_clock.py` covers it. Left in source.
- Combos, mouse, oneshot, legacy storage migration: user-visible features.

## Deferred until hardware is back (see perf-plan Phase D)

Stack trims after HWM readout; USB 2 ms wait clamp relax (enables tickless);
full LTO (-4.4 KB total, changes scan codegen); timer+DMA scan (~40% CPU);
EEPROM bank-2 RWW; diagnostics-off release variant; SMPR settle-fold.
Scan budget: ~530-570 us/ms at 1 kHz, ~390 us busy-wait; details in the
audit findings inside perf-plan and the 2026-11-29 session.
