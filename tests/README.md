# Host regression tests

From the repository root, with `clang` and `uv` installed:

```bash
bash tests/run_all_tests.sh
```

For a short core-only run, including both immediate and batched USB reports:

```bash
bash tests/run_runtime_tests.sh
DMK_TEST_SANITIZERS=1 bash tests/run_runtime_tests.sh
```

The runtime runner uses a temporary directory and removes its binaries on exit.
`CC` selects the compiler (clang by default). `DMK_TEST_SANITIZERS=1` enables
AddressSanitizer and UndefinedBehaviorSanitizer.

`run_all_tests.sh` compiles and runs the C tests (core, hold-tap, one-shot,
memory, Vial keycodes, and the HHKB tests for Rapid Trigger, scan processing,
travel curve, calibration requests, compact EEPROM storage, the SOF lock,
indicators and Grave Escape) and then the Python tests under `tests/`
(`python3 -m unittest discover`), which cover the HHKB flasher and HTML
patcher, VIA controls, reset scenarios and a check that the Hybrid sources
contain no radio code (`tests/hhkb_classic/test_no_bluetooth.py`).
Runtime coverage includes shared 6KRO key ownership, slot reuse, HT behavior, independent momentary/persistent layers, 20,000 deterministic model-based layer operations, One-Shot retapping, repeated lazy modifier activation, tick rollover, tracker exhaustion, `flash_journal` persistence, and `bounded_heap` allocation. HHKB tests (`tests/hhkb_classic/`) additionally exercise calibration, ANSI/JIS compact EEPROM persistence and interrupted writes, Rapid Trigger and scan processing, SOF phase lock, tickless clock, power/button/radio/USB retry state machines, VIA controls, HTML patcher, `hhkb_flasher.py`, and Grave Escape modifier/override combinations and release ordering. `tests/le_capybara/` checks the cross-task calibration request slot.

Pass `--all` or `--matrix` to `tests/run_all_tests.sh` to also run the multi-platform build matrix (`tests/test_build_matrix.sh`).

The **Core and HHKB Tests** workflow (`.github/workflows/core_hhkb_tests.yml`)
runs the full suite on Linux and the sanitizer run on Linux and macOS.

These are host tests with simulated peripherals. They do not establish ADC
settling, USB latency or current consumption. Physical validation is tracked
separately in the [hardware checklist](../docs/en/tests.md).
These are host tests with simulated peripheral inputs. They do not establish ADC settling, USB/Bluetooth latency, physical wake behavior, or current consumption. Firmware builds and hardware measurements remain separate checks.

External-platform selection tests are included in the host suite. To also clone the fixture config repository and compile its ARM firmware, run `DMK_TEST_EXTERNAL_ARM=1 uv run python3 -m unittest tests.test_external_platform` with Arm GCC/newlib and initialized SDK submodules. The dedicated CI external-platform job performs this build.

`node --test tests/test_editor.js tests/test_dia.js` runs Config Wizard and DIA (including SOCD) tests against mocked browser and VIA devices. `uv run python3 -m unittest tests.hhkb_classic.test_hhkb_flasher` exercises the HHKB Pro flasher with mocked HID (all `tests/**/test_*.py` suites run under `unittest discover` in `run_all_tests.sh`). The build wrapper tests use a CMake shim and do not touch the firmware build directories. Install PowerShell 7 to run the PowerShell cases locally, or set `DMK_REQUIRE_POWERSHELL=1` to fail when `pwsh` is unavailable.
