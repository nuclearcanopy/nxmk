# Upstream merge keep-out (dmk -> nxmk)

What stays ours when merging upstream dmk. Applied 2026-11-28: 20 upstream
commits, true merge `1bca3cd4`, landed ff-only at `4e380c3d`.

## Hard keep-out: BT removal (exactly 52 paths)
- 45 `lib/freertos/*` paths
- 6 `tests/hhkb_classic/test_hybrid_*` paths
- `tools/hhkb/measure_bt_hid.py`

Restore everything else from upstream. The count must stay exactly 52.

## Kept fork work (ours wins; port upstream fixes into it)
- `keyboards/hhkb/modules/ec/classic_matrix.c`: kept scan path. The ADSTP
  guard is a dmk fix, not a fork optimization: port it in.
- `platforms/stm32l072/stm32l072_bank2.ld`: `_Min_Stack_Size` 0x600 (0x800
  overflowed RAM; slack was 264 B as of the 26.11 merge).
- RT set: 3-way RT (VIA id 3), actuation 1.4 mm, device RT 1.3/0.4, release
  hysteresis 100 pm, scan rate id 13 = 4.
- `via.json`/`vial.json`: our menus and `!= 0` behavior win. Upstream wins for
  key label option lines, ANSI/JIS `layouts.labels`, hysteresis prose.
  Regenerate `vial.json` after editing `via.json`.

## Upstream wins (take dmk wholesale)
- `tools/hhkb/hhkb_flasher.py`, `tools/hhkb/patch_hybrid_hfb.py`,
  `tools/hhkb/hhkb.html`.
- Fork-only tools (`make_image.py`, `flash_and_verify.py`, `hhkb_via.py`,
  `console_capture.py`) adapt to `make_stm32_only(application, *, layout)`
  with `layout="ansi"`.

## Keep-delta tests
Where kept production code diverges from upstream, our test expectation wins:
compact_storage, hybrid_pd2, scan_pipeline, calibration trio,
background_optimizations, reset_scenarios, dmk_fmt, paranoid snippet
`char tmp[CONSOLE_PRINTF_MAX]`.

## Fork identity (never take upstream)
Root README, AGPL `LICENSE` + `NOTICE.md`, renamed USB product strings,
vendored tinyusb, Hybrid-only build restriction in CMake.

## Procedure and fixed points
- True merge branch, resolve, gate (`tests/run_all_tests.sh` under `nix shell
  clang nodejs uv cmake`), then ff-only landing onto `main`. No rebase.
- Pinned SHAs `b154d9f8`/`4606470b` stay in `docs/en/tests.md`.
- `dprint fmt` already fails on upstream `en/build.md`; style docs by hand.
- Never run `build_all.sh -c`: it wipes `build/hhkb-script/` including the
  demo `.hfb` copy. Backup lives at `/tmp/opencode/nxmk-demo-backup/`.
