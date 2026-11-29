> Targets `dev` as the template asks.

## Summary

Two TinyUSB device sizes are larger than any STM32L072 configuration needs. Sent because of the RAM pressure described in #8.

- `CFG_TUD_ENDPPOINT_MAX` is 8. The highest endpoint any configuration actually uses is **5**: keyboard IN `0x81`, Vial `0x04`/`0x82`, console `0x83`, MIDI `0x03`/`0x83`, PFU `0x05`/`0x84`. It sizes two `[N][2]` tables in `usbd.c` at 16 B per entry. PMA and BTABLE sizing use `CFG_TUSB_FSDEV_PMA_SIZE` and the driver's own `FSDEV_EP_COUNT`, so they are unaffected.
- `CFG_TUD_TASK_QUEUE_SZ` is unset and defaults to 16 `dcd_event_t` entries. The USB task drains the queue on every wake, at most 2 ms apart on this MCU.

Both are gated on `MCU_stm32l072`, because the file became shared with stm32f072 in `129a8fb1`. `le_capybara` peaks at endpoint 4, so an ungated 6 would also work today, but the gate leaves its headroom untouched.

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

Size, method `arm-none-eabi-size` and `arm-none-eabi-nm --size-sort -S` on the linked ELF, Hybrid ANSI with VIAL, debug console and the PFU channel all enabled, this branch against its merge base:

| | text | bss |
| --- | ---: | ---: |
| `dev` at `1376c67d` | 64,900 | 15,872 |
| this branch | 64,900 | **15,704** |

**-168 bytes of RAM**, text unchanged. Per symbol:

| symbol | before | after |
| --- | ---: | ---: |
| `xfer_status` | 0x100 (256 B) | 0xc0 (192 B) |
| `_usbd_qdef_buf` | 0xc0 (192 B) | 0x60 (96 B) |

That is 64 B from the endpoint tables and 96 B from the event queue; the remaining 8 is alignment. Host suite on this branch: 90 tests, 1 skipped, pass.

## Not verified / Known limitations

- **Not tested on physical hardware for this branch.** I have run an equivalent change on a fork build on a Hybrid Type-S ANSI, where all four HID interfaces enumerated and a firmware reflash through the PFU channel itself succeeded, which exercises endpoints `0x05` and `0x84`. I did not reflash this specific branch.
- Queue depth under adversarial load: 8 entries were not stress-tested against a burst larger than the drain interval. If you would rather keep 16 for enumeration margin, the endpoint half still carries 64 B on its own.
- Endpoint 6 leaves **zero headroom** on HHKB Hybrid. Any future interface on l072 needs this raised again; 7 may be the safer number if you expect to add one.
- MIDI was not built on l072 (`keyboards/hhkb/config.h` defines `NO_MIDI`); the MIDI endpoint numbers above are read from the descriptor source, not from a built image.
- stm32f072 (`le_capybara`) was not built or tested; the gate is what keeps it out of scope.

## Related issues

Relates to #8, specifically the RAM budget discussed there.
