> Targets `dev` as the template asks.

## Summary

`sof_lock_step` runs in `TIM2_IRQHandler` on every scan tick and converts the nominal period from timer ticks back to milliseconds at runtime:

```c
uint16_t ms = (uint16_t)((nominal + 2000U) / 4000U);
```

Cortex-M0+ has no divide instruction, so this compiles to a call into `__udivsi3` **inside the ISR**. The dividend is always one of seven compile-time period values, so the quotient can be precomputed where the period is chosen.

This adds a `period_ms` table next to the existing `period_us` table in `update_scan_period`, stores it alongside `s_scan_period_ticks`, and passes it to `sof_lock_step` as a third parameter.

Rounding is unchanged: for all seven rates (10000, 8000, 4000, 2000, 1000, 5000 and 11000 us at `HHKB_SCAN_TIMER_TICKS_PER_US` 4) the old expression and the table agree exactly (10, 8, 4, 2, 1, 5, 11).

## Affected areas

- [x] HHKB
- [ ] Other keyboard
- [ ] DMK core
- [ ] Docs

## Type of change

- [ ] Bug fix
- [ ] New feature
- [x] Other (refactoring, performance, maintenance, etc.)

## Testing

**Tested on:**

- Keyboard model: HHKB Professional HYBRID Type-S
- Hardware variant / revision: ANSI
- MCU / platform: STM32L072, 32 MHz
- Firmware branch / commit: `dev` at `1376c67d`

**Verification performed:**

- [ ] Tested on physical hardware
- [x] Firmware builds successfully
- [x] Automated tests pass
- [ ] Not tested

**Test results:**

Codegen, method `arm-none-eabi-objdump -d` on Hybrid ANSI builds of this branch and its merge base, restricted to the `sof_lock_step` symbol:

| | calls inside `sof_lock_step` |
| --- | --- |
| `dev` at `1376c67d` | `bl 8013c04 <__udivsi3>` present |
| this branch | no division helper; only the call to `fresh()` |

That is the whole claim this PR makes, and it is verified. `test_calibration_monitor`, which compiles the production `update_scan_period`, now also asserts the precomputed `s_scan_period_ms`. Full suite: 90 tests, 1 skipped, pass.

A fork build carrying the equivalent change ran on a Hybrid Type-S ANSI with the SOF lock acquiring and holding (`[LAT] lock=1`, reported phase error within +-2 timer ticks over a 45 s window at 1 kHz).

## Not verified / Known limitations

- **No cycle measurement.** On M0+ a `__udivsi3` call for these operands is on the order of 100 to 300 cycles, about 3 to 9 us per 1 ms tick in interrupt context, but I did not isolate it on hardware: it sits below the noise of the scan-time counters. Treat that range as an estimate from the instruction sequence, not a measurement.
- Scan rates other than 1 kHz were exercised only in the host test, not on hardware.
- JIS and Classic were not tested; the change is layout independent and touches no analog timing.
- This branch itself was not flashed; the hardware observation above is from a fork build.

## Related issues

Relates to #8 only in the sense that it removes ISR-context work; it is not a measurable part of the scan budget.
