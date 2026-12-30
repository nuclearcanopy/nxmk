# docs/context

Durable knowledge for this repo. One topic per file; read only the file that
matches the task.

- `upstream-merge-keepout.md`: what stays ours when merging upstream dmk (BT
  keep-out, skipped workflows, kept scan/storage/RT work, upstream-wins tools,
  keep-delta tests, fork identity) and the merge procedure.
- `perf-audit-2026-11.md`: what the 2026-11 perf audit landed (LTO layout,
  sizes, ISR divide, keymap derivation), what was deliberately kept, and the
  hardware-gated Phase D items.
- `scan-deadline-saturation.md`: raw scan ~1.1 ms > 1 kHz deadline (774-786
  Hz effective), proven NOT caused by the audit, the upstream merge, or
  settings; reference points and open leads.
- `upstream-contribution-triage.md`: which audit changes belong upstream vs
  stay ours, dmk PR process facts (target `dev`, dprint reformat blocks
  cherry-picks), and the orphan hook-table finding.
