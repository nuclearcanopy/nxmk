# Upstream contribution plan (aroum/dmk)

Every nxmk change assessed for upstream viability, checked against what
upstream already has and against its OPEN ISSUES, not just open PRs.

State checked 2026-11-29: `upstream/dev` at `1376c67d`. **No open PRs**,
so no third-party PR collision. Six open issues, three of which our work
touches directly.

## The context that drives priority

Issue **#8** ("matrix scan takes longer than 1 ms, 1000 Hz drops to
about 500 Hz") is the live, active issue, 8 comments, and it is exactly
what we spent today on. Two things in that thread set our priorities:

1. The maintainer: *"I'm running dangerously low on both RAM and
   flash."* He has since dropped automatic migration of old VIA settings
   to buy space. **Every byte we can hand him is directly useful**, which
   promotes our size work from "nice" to "wanted".
2. His latest ask is a fresh measurement on **Hybrid ANSI**, which is
   the exact hardware we have and measured today. The other contributor
   (blandjelly) reports Classic ANSI; nobody has posted current Hybrid
   ANSI numbers.

Upstream is also actively working the same scan path right now
(`e2f6cee6` idle short-circuit, `f1bdbda8` phase profiling,
`3d26b689` JIS profiling CI). So anything that rewrites the scan
structure must be offered carefully, not dropped on him as a surprise
diff against code he is mid-rewrite on.

## Issue mapping

| Issue | Ours that touches it | Action |
| --- | --- | --- |
| #8 scan under 1 ms | prefetch, scan tables in flash, telemetry outlier, two-pass scan, phase sweep data | comment with Hybrid ANSI data + the cheap PRs; offer the rewrite rather than push it |
| #11 per-key RT, bottom dead zone | VIA id 65 unreachable (still broken upstream at `hhkb_via_controls.c:188`) | PR the fix, reference #11 |
| #12 easier calibration | our calibration-sag notes, deferred bookkeeping already upstream | no PR, comment only if asked |
| #19 scan dead after suspend | upstream already has `70b61f74`; we hold the same fix | no PR. We could add hardware confirmation (label is needs-hw-testing) |
| #27 WebHID configurator | upstream's own prototype `c4069f82` | nothing |
| #28 SOCD | unrelated | nothing |

## Send list, in order

Highest value first, each independently useful, no overlap between them.

| # | PR | Why upstream wants it | Evidence | Risk |
| --- | --- | --- | --- | --- |
| 1 | `perf(stm32l072)`: enable the flash prefetch buffer | one line, helps every stm32l0 target, relates to #8 | MEASURED 812 -> 849 Hz, misses 184/s -> 147/s | very low |
| 2 | `fix(hhkb)`: keep the scan tables in SRAM | the `.RamFunc` scanner reads `row_pins`/`col_mux_bsrr` from flash `.rodata`, so its NVM-stall immunity does not hold; still broken upstream | verified by `nm` before/after | low |
| 3 | `fix(hhkb)`: route VIA id 65 | bottom dead zone is unreachable; open issue #11 | hardware round-trip + regression test | very low |
| 4 | `perf(vial)`: share one consumer keycode table | -248 B flash, and he is out of flash | measured, round-trip test | low |
| 5 | `perf(hhkb)`: derive default layers 2 and 3 | -464 B flash on ANSI | measured, new test; JIS reasoned not tested | medium (JIS) |
| 6 | `perf(stm32l072)`: compile out unused mutex support | -240 B flash, -32 B bss | measured, `nm` proof | low |
| 7 | `perf(stm32l072)`: size the TinyUSB endpoint table and queue | -168 B bss, and he is out of RAM | measured, per-symbol proof | low |
| 8 | `perf(core)`: skip combo work when none defined | per-press work on every VIAL keyboard | new test, mutation-checked | low |
| 9 | `fix(usb)`: keep the battery wait cadence | 1 kHz polling on battery before STOP | static, battery path untested | low |
| 10 | `perf(hhkb)`: move the SOF frame-count divide out of the ISR | soft divide in the TIM2 ISR every tick | objdump before/after | low |

Items 4 to 7 together are about **1.1 KB of flash and 200 B of RAM**,
which is the thing he said he needs.

## Offered, not pushed

- **Two-pass scan** (994 Hz MEASURED on Hybrid ANSI, scan always inside
  the frame, 0 chatter). This is the answer to #8, but it restructures a
  file upstream is actively rewriting, and it shortens the real
  discharge so it needs a recalibration pass. Right move: post the
  measurements and the mechanism on #8, say the branch exists, and let
  the maintainer decide whether he wants the diff or just the idea.
- **The telemetry finding.** The ~1900 us outlier and the "~2.9 ms
  outliers" discussed in #8 are, on our unit, the EC telemetry debug
  flag: one scan every 20 ms runs the full per-key normalize and feed
  for all 60 cells. Costs 55 Hz and creates the outlier. That is a
  measurement-hygiene trap for everyone profiling this, worth a comment
  on #8 rather than a PR.
- **Delay sweep tooling and `via_hidraw.py`.** Useful but fork-shaped;
  upstream just added its own `HHKB_SCAN_PHASE_PROFILE`. Mention it,
  do not push it.

## Not viable upstream

| Change | Why not |
| --- | --- |
| global LTO | unsafe as written: `add_compile_options` before `project()` so vendored pico-sdk, nrfx and the STM32 HAL inherit it, including the 256-byte-exact rp2040 boot stage; other platforms' ISRs and `.RamFunc` unshielded; risks the orphan `dmk_hooks` table; `-fno-ipa-icf` taxes every target for one toolchain's ICE |
| rgblight `NO_RGB` guard | upstream merged the two handler blocks; and it changes a GET on the qmk_rgblight channel from an explicit zero to the request echo, for 64 B |
| heartbeat divide to mask | upstream solved it better in `b686226b` by throttling the whole tick to 250 ms |
| `[STK]`/phase instrumentation | upstream now has its own `HHKB_SCAN_PHASE_PROFILE` |
| flasher verify retry, hidraw backend | our wrapper and fork-only tools; `hhkb_flasher.py` is upstream-wins. The 15 s post-flash probe IS too short upstream too, so it could be a small separate PR later |
| nxmk identity, docs, plans, keep-out | fork-only by definition |

## Standards this project expects

From `.github/PULL_REQUEST_TEMPLATE.md` and the six prior PRs:

- Target **`dev`**, never `main`.
- Keep the template sections: Summary, Affected areas, Type of change,
  Testing with "Tested on" and "Verification performed" checkboxes,
  Test results, Not verified / Known limitations, Related issues.
- State the measurement method before any number; mark untested
  platforms unchecked rather than omitting them.
- Conventional Commit subject with a scope.
- One concern per PR.
- The maintainer cherry-picks and closes rather than merging, so a PR is
  a proposal, not a merge request. Prior PRs #13-#17 were all closed
  with a comment naming the cherry-picked SHAs.
- Upstream reformatted all C with dprint in `a3ade7ce`, so **no fork
  hunk applies textually**: every branch must be written against current
  `dev` in upstream formatting, then built and tested there.

## Execution checklist per PR

1. `git worktree add` a branch off `upstream/dev`.
2. Write the change by hand against current `dev` (not a cherry-pick).
3. `dprint fmt` the touched files if the repo's config covers them.
4. Build `-b hhkb -d HHKB_HYBRID`, run `tests/run_all_tests.sh`.
5. Re-measure any size figure on upstream's tree (no LTO there), quote
   that number, and keep the fork's as secondary.
6. `gh pr create --base dev` with the drafted body.
7. Record the PR number here.

## Approval rule learned the hard way

CLAUDE.md says: never post or edit a PR or issue without explicit
approval FOR THAT SPECIFIC ACTION. A blanket "send them" given before
the drafts existed does not satisfy it. PRs #29-#32 and the #8 comment
went out under that blanket instruction; everything after it waits for
per-item approval, with the body shown first.

## Status

- [x] 1 prefetch -> **PR #29**
- [x] 2 scan tables in SRAM -> **PR #30**
- [x] 3 VIA id 65 -> **PR #31** (relates to #11)
- [ ] 4 consumer keycode table
- [ ] 5 derived layers
- [x] 6 mutex gate -> **PR #33**
- [x] 7 TinyUSB sizes -> **PR #34**
- [x] 8 RESHAPED to test-only -> **PR #36**. The optimisation was
      measured and dropped: it skips 50-100 cycles per press (2-3 us)
      for +32 B of flash, which is a bad trade when #8 says he has a few
      hundred bytes free. The test it carried has independent value
      (combos_process_event had zero coverage) and costs no flash, so it
      went alone with the micro-opt described but not sent.
- [x] 9 battery wait order -> **PR #37**. Reasoning upgraded from
      "static" to provable: tud_mounted() is cfg_num != 0, and the
      battery path deinits before setting the flag, so the 100 ms branch
      is dead code as ordered. Battery hardware still untested.
- [x] 10 SOF ISR divide -> **PR #35**

5 (derived keymap layers) deliberately NOT prepared: JIS cannot be
tested here and it is the only item whose correctness argument rests on
reading upstream's macro rather than on a measurement. Left for a JIS
owner or for an ANSI-only variant if the maintainer wants it.

Every READY branch is pushed to the fork, written by hand against
`dev` at `1376c67d` in upstream formatting, builds Hybrid ANSI, and
passes upstream's own 90-test suite. Each is one `gh pr create` away.
- [x] comment on #8 with Hybrid ANSI measurements -> issuecomment-7262615876

### Workflow notes for the remaining PRs

- Upstream's stm32l072 build needs TinyUSB from the nested
  `platforms/raspberrypi/pico-sdk/lib/tinyusb` submodule, which our
  clone does not initialise (our fork vendors TinyUSB instead). Init it
  once with `git submodule update --init --depth 1` for pico-sdk and
  then for `lib/tinyusb` inside it. Submodules are per-worktree, so use
  ONE upstream worktree and switch branches rather than one worktree per
  PR.
- Upstream's own host suite is 90 tests; ours is 167. Run upstream's.
- Upstream Hybrid ANSI baseline at `1376c67d`: text 64,900 of 65,536,
  so **636 bytes free**. Quote upstream numbers in PR bodies.
