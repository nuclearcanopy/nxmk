> Targets `dev` as the template asks.

## Summary

On every key press `combos_process_event` resolves the keymap and translates the result to a VIA keycode before it can decide whether the key takes part in a combo:

```c
uint16_t via_kc = 0;
#ifdef VIAL
via_kc = to_via_keycode(layers_lookup_key(row, col));
#endif
if (!is_key_in_any_combo(row, col, via_kc)) { ... return false; }
```

`to_via_keycode` is the long switch cascade in `vial.c`, and `layers_lookup_key` walks the active layer stack. With no combo configured, which is the default for every keyboard, that work can only ever lead to the bypass branch: under `VIAL` without `CHORDS_COUNT`, `is_key_in_any_combo` returns true only from the `vial_combos` loop, which requires some entry with `output != 0`.

So an eight-entry `output != 0` probe over `vial_combos` (a RAM array) replaces a layer lookup plus a keycode translation on every press. Behaviour is unchanged by construction, including the `chords_flush` of any pending buffered key.

Gated `#ifndef CHORDS_COUNT` so chord keyboards (`nizkoteno`, `pncateho`) keep the original path, where `is_key_in_any_combo` can also match a compiled-in chord.

## Affected areas

- [ ] HHKB
- [ ] Other keyboard
- [x] DMK core
- [ ] Docs

## Type of change

- [ ] Bug fix
- [ ] New feature
- [x] Other (refactoring, performance, maintenance, etc.)

## Testing

**Tested on:**

- Keyboard model: N/A, host-only plus a size measurement
- Hardware variant / revision: size measured for Hybrid ANSI
- MCU / platform: STM32L072
- Firmware branch / commit: `dev` at `1376c67d`

**Verification performed:**

- [ ] Tested on physical hardware
- [x] Firmware builds successfully
- [x] Automated tests pass
- [ ] Not tested

**Test results:**

`combos_process_event` had no host coverage, so this adds `tests/test_combos.c`, wired into `run_all_tests.sh`. It compiles the production `dmk_core/features/combos.c` with stubbed collaborators and asserts:

1. with no combo configured, a press is reported unhandled, nothing buffers, and `layers_lookup_key` is never called (the perf invariant);
2. a configured two-key combo (A plus B to Enter) still buffers, fires with the mapped output, and releases on the first constituent release;
3. a key outside every combo bypasses while combos exist, flushing a pending buffered key first;
4. a buffered key released before the combo term flushes as a tap;
5. combo term expiry flushes the buffered key.

Mutation check on `dev`: with the early-out removed, assertion 1 fails on the lookup count while 2 through 5 still pass, which is exactly the claim (behaviour preserved, per-press work removed).

Size: Hybrid ANSI text 64,900 to 64,932, i.e. **32 bytes** for the probe. Full suite: 90 tests, 1 skipped, pass.

## Not verified / Known limitations

- **Not measured.** The work removed is one `layers_lookup_key` plus one `to_via_keycode`; I have no isolated on-hardware figure for it, so no time saving is claimed. A fork build carrying this change was used for ordinary typing without regression, which is a smoke test, not a measurement.
- Chord keyboards are excluded by the gate and were not built or tested; only `keyboards/hhkb` on stm32l072 was built.
- Trade-off: when combos **are** configured, the `output != 0` scan runs twice per press, once in the probe and once inside `is_key_in_any_combo`. That is eight comparisons over a RAM array. Folding the result into `is_key_in_any_combo` would avoid it at the cost of a wider signature; happy to reshape.
- The new test also documents current combo semantics, since there were none. If any assertion encodes something you consider incidental rather than intended, say which and I will adjust it.

## Related issues

None.
