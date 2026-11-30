> Targets `dev` as the template asks.

## Summary

In `usb_device_task` the Hybrid battery branch picks a 100 ms wait and the STM32L072 enumeration clamp immediately overrides it:

```c
#ifdef HHKB_HYBRID
    if (battery_usb_off) wait = pdMS_TO_TICKS(100);
#endif
#if defined(MCU_stm32l072)
    if (!tud_mounted()) wait = pdMS_TO_TICKS(1);
    else if (wait > pdMS_TO_TICKS(2)) wait = pdMS_TO_TICKS(2);
#endif
```

When the keyboard drops to battery the task calls `tud_deinit(0)`, so `tud_mounted()` is false from then on and the clamp rewrites the 100 ms cadence to 1 ms. The USB task therefore spins at about 1 kHz on battery power, which is the opposite of the intent of that branch, until the matrix owner takes the device into STOP.

The clamp exists so enumeration control transfers keep progressing when an event notification coalesces with other task work. That reason does not apply once the device stack has been deinitialised, so the battery cadence moves after the clamp.

`battery_usb_off` is declared and used only inside `#ifdef HHKB_HYBRID` in this file, so the reorder is a no-op for every other keyboard and MCU.

## Affected areas

- [x] HHKB
- [ ] Other keyboard
- [x] DMK core
- [ ] Docs

The file is in `dmk_core`, but the affected path is Hybrid-only.

## Type of change

- [x] Bug fix
- [ ] New feature
- [ ] Other (refactoring, performance, maintenance, etc.)

## Testing

**Tested on:**

- Keyboard model: HHKB Professional HYBRID Type-S
- Hardware variant / revision: ANSI
- MCU / platform: STM32L072
- Firmware branch / commit: `dev` at `1376c67d`

**Verification performed:**

- [ ] Tested on physical hardware
- [x] Firmware builds successfully
- [x] Automated tests pass
- [x] Not tested

**Test results:**

No runtime measurement, but the override is provable from the source rather than merely plausible. The chain, all in `dev` at `1376c67d`:

1. `tud_mounted()` is `return _usbd_dev.cfg_num ? true : false;` (`usbd.c`).
2. The battery branch publishes `DCD_EVENT_UNPLUGGED`, drains it with `tud_task_ext(0, false)`, then calls `tud_deinit(0)`, and only then sets `battery_usb_off = true`. So `cfg_num` is zero by the time the flag is set.
3. Therefore `tud_mounted()` is false on every subsequent loop, and the clamp's `if (!tud_mounted()) wait = pdMS_TO_TICKS(1);` rewrites the 100 ms cadence unconditionally.

So the 100 ms branch is dead code as currently ordered. Hybrid ANSI builds on this branch and the host suite passes, 90 tests, 1 skipped.

I did **not** exercise the battery transition on hardware. A fork build carrying this change ran normally on USB power (enumeration, typing, VIA traffic, suspend and resume), which exercises the clamp itself but not the branch this reorders.

No host test covers `usb_device_task` wait selection, before or after this change: **none**.

## Not verified / Known limitations

- The battery path itself is untested. What needs verifying on a Hybrid with a battery installed: unplug USB, confirm the USB task wait becomes 100 ms rather than 1 ms before STOP entry, and confirm STOP entry and wake are unchanged.
- Power saving is the motivation and I have no measurement to quantify it. No power figure is claimed.
- If you would rather not take an untested-on-battery change, the reasoning above may still be worth keeping as a note in the code.

## Related issues

None.
