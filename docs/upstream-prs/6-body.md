> Targets `dev` as the template asks.

## Summary

`configUSE_MUTEXES` and `configUSE_RECURSIVE_MUTEXES` are on for every target, but no mutex is created in an STM32L072 build. Gating both off for that MCU drops the priority-inheritance paths from the queue code.

Sent because of the RAM and flash pressure described in #8.

Every mutex user in the tree is an opt-in driver this platform does not pull in:

- `dmk_core/drivers/spi.c`, `split.c` (two), `i2c.c`, `rgb.c`, plus `platforms/raspberrypi/split.c`, all `xSemaphoreCreateMutexStatic` or the recursive variant
- each is gated by feature detection in `dmk_core/CMakeLists.txt`, and `keyboards/hhkb/config.h` matches none of the triggers (no SPLIT, SERIAL_PIN, RGB_NUM, I2C or SPI)
- `platforms/stm32l072/` has no `split.c`
- TinyUSB selects `osal_none.h` because `CFG_TUSB_OS` is never set, so its FreeRTOS mutexes never compile

The two options must move together: `FreeRTOS.h` errors if recursive mutexes are enabled while plain mutexes are not. MCU gating in this file is existing idiom; it already gates tickless idle, minimal stack size, time slicing, dynamic allocation, heap size and `INCLUDE_vTaskPrioritySet` on `MCU_stm32l072`.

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

- Keyboard model: HHKB Professional HYBRID Type-S (the only stm32l072 keyboard in tree)
- Hardware variant / revision: ANSI
- MCU / platform: STM32L072
- Firmware branch / commit: `dev` at `1376c67d`

**Verification performed:**

- [ ] Tested on physical hardware
- [x] Firmware builds successfully
- [x] Automated tests pass
- [ ] Not tested

**Test results:**

Absence of mutex users, method `arm-none-eabi-nm` on the linked ELF of `dev` at `1376c67d`, case-insensitive match for `mutex` and `semaphore`: **0 symbols**. That is what makes it safe to disable.

Size, method `arm-none-eabi-size`, Hybrid ANSI, this branch against its merge base, same toolchain and flags:

| build | text | bss |
| --- | ---: | ---: |
| `dev` at `1376c67d` | 64,900 | 15,872 |
| this branch | **64,740** | **15,840** |

**-160 bytes of flash and -32 bytes of RAM.** The RAM saving is the mutex bookkeeping in the static TCBs.

Host suite on this branch: 90 tests, 1 skipped, pass.

## Not verified / Known limitations

- **Not tested on physical hardware.** I ran the host suite and the build; I did not flash this specific branch. `vTaskPrioritySet` takes its non-inheritance path with this off, which is semantically identical here because nothing holds a mutex, but that reasoning is from the FreeRTOS source rather than from a measurement.
- Residual risk to accept or reject: an out-of-tree keyboard built with `--mcu stm32l072` that enables split, i2c, spi or rgb would now fail to compile at the mutex create site. That failure is loud rather than silent, and the combination is already impractical here (Bank 2 linker script, HHKB-specific post-build container, `configSUPPORT_DYNAMIC_ALLOCATION 0`). If you would rather not take it, the alternative is `#if configUSE_MUTEXES` guards inside those four drivers; say which shape you prefer and I will send that instead.
- Only the Hybrid ANSI configuration was built. Classic and JIS were not, though the change is layout independent.
- No CPU effect is claimed; the saving is flash and RAM.

## Related issues

Relates to #8, specifically the memory budget discussed there.
