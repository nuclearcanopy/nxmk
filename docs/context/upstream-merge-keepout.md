# Upstream merge keep-out (dmk -> nxmk)

What stays ours when merging upstream dmk (remote `upstream`, push disabled).
Merge `upstream/main`: it is a superset of `dev` after each release.
Last merges: `4e380c3d` (2026-11-28); upstream `d4c0bf5d` (2026-12-30).

## Hard keep-out: BT removal
- 45 `lib/freertos/*` paths
- BT-only `tests/hhkb_classic/test_hybrid_*`. `test_hybrid_button.py` stays as
  a shim exporting `ROOT` and `function()` to upstream tests.
- `keyboards/hhkb_pro/tools/measure_bt_hid.py`
- BT calls in shared code (`USB_HID_SendRepeat`), `id_hhkb_bt*` in `via.json`.

## Also not taken
- Workflows `build_keyboards.yml` (other boards) and `publish-tools.yml`
  (deploys a public Pages site).
- Classic MIDI and JIS profiles: `test_midi_keymap.py` dropped, module sources
  left inert.
- Upstream's packed/split scanner (`scan_acquire_matrix`, `HHKB_SCAN_*` modes).

## Kept fork work (ours wins; port upstream fixes into it)
- `ec/classic_matrix.c` scan path, lockout, deadband, per-key RT mask.
  Upstream deep repeat and analog snapshots are ported into it; the steady
  path is off while deep repeat is active.
- `ec_settings.c`: rejected calibration keys are `CAL_BASE_REJECTED`, since
  upstream made a zero baseline valid. Finish still needs half travel.
- Compact storage: 12-byte mask trailer, so capacity is `C_CAPACITY -
  C_TRAILER_BYTES` (also for key overrides).
- Scan sweep VIA ids are 160-162; upstream owns 68-143.
- `modules/stm32/stm32l072_bank2.ld`: minimum IRQ stack 0x600.
- RT set: 3-way RT (VIA id 3), actuation 1.4 mm, device RT 1.3/0.4, release
  hysteresis 100 pm, scan rate id 13 = 4.
- `via.json`: our menus win. Then regenerate `vial.json` and the
  `hhkbDemoDefinition` snapshot in `tools/web/dia/index.html` (escape `<`).

## Upstream wins
- `hhkb_flasher.py`, `patch_hybrid_hfb.py`, `hhkb_pro-flasher-patcher.html`,
  `hhkb_pro/docs`. Fork-only tools adapt to their APIs.

## Keep-delta tests
compact_storage, scan_pipeline, calibration trio, background_optimizations,
reset_scenarios, build_wrappers, dmk_fmt, `CONSOLE_PRINTF_MAX` snippet.

## Fork identity (never take upstream)
Root README, AGPL `LICENSE` + `NOTICE.md`, USB product strings, vendored
tinyusb, Hybrid-only guard in CMake, `build_all.sh`.

## Procedure
- True merge branch in a worktree, gate with `tests/run_all_tests.sh`, a
  firmware build and `tools/nxmk/check_image.sh`, then ff-only onto `main`.
- After a reformat, clang-format all three sides and `git merge-file` them.
- Pinned SHAs `b154d9f8`/`4606470b` stay in `docs/en/tests.md`.
- Never run `build_all.sh -c` in the main tree: it wipes the demo `.hfb`.
