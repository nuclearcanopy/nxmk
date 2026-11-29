# Upstream contribution triage (2026-11 audit)

Which 2026-11 perf-audit changes belong upstream (`aroum/dmk` `dev`) and
which stay ours. Drafts live in `~/hhkb-test/prs/` (see
`README-perf-audit-2026-11-29.md` there); nothing is posted.

## Process facts (verified 2026-11-29)

- Upstream has only `main` and `dev`. PRs target `dev`; the template in
  upstream says so, ours says `nxmk` because the fork adapted it.
- The maintainer cherry-picks and then closes: PRs #13-#17 are CLOSED with
  a comment naming the cherry-picked SHAs, not rejected. New PRs welcome.
- Upstream reformatted all C with dprint in `a3ade7ce`. The fork kept the
  older compact style, so **no fork hunk cherry-picks textually**; every
  upstream branch must be regenerated in upstream formatting.
- Fork size numbers come from an LTO build; upstream does not use global
  LTO, so deltas differ. Re-measure on upstream's tree before quoting.

## Upstream-suitable (drafted)

id 65 VIA route (bug), SOF-lock ISR divide, combos no-combo fast path,
battery wait ordering, consumer keycode table, l072 mutex gate, l072
TinyUSB endpoint/queue trim (needs an MCU gate: upstream moved the file
to `platforms/stm32_common`), HHKB derived default layers 2/3 (JIS
unverified, weakest of the set).

## Stays ours, with reasons

- Heartbeat mask: upstream `b686226b` throttles the whole indicator tick
  to 250 ms instead. **On the next upstream merge, prefer upstream's
  throttle and drop our mask.**
- Vial rgblight `NO_RGB` guard: 64 B, but a GET on the qmk_rgblight
  channel then returns the request echo rather than an explicit zero.
  Upstream `2346ac9c` also merged the two blocks, so the patch no longer
  applies there.
- Global LTO: unsafe upstream (vendored SDKs inherit it before
  `project()`, other platforms' ISRs and `.RamFunc` unshielded, orphan
  hook table, `-fno-ipa-icf` taxed on every target).
- Steady-state scan fast path: depends on fork-only `rt_keymask.h`,
  `scan_transition.h`, `rt_lockout` and the 8-arg cache snapshot.
- `[STK]` diag: portable but `hhkb_matrix_stack_hwm` does not exist
  upstream, so it is a new feature, not a port.

## Found while triaging: upstream latent bug

`DMK_HOOK_SUBSCRIBER` emits section `dmk_hooks` (no dot) while
`stm32l072_bank2.ld:89-95` keeps `.dmk_hooks` (dot). Measured on our
image: `dmk_hooks` 0x90 bytes, `.dmk_hooks` 0 bytes,
`__dmk_hooks_start == __dmk_hooks_end`. The table survives only by
implicit orphan placement, which is why enabling LTO or `--gc-sections`
broadly is risky. Issue draft: `issue-dmk-hooks-section.md`.
