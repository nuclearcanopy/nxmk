# Analog Gamepad (`modules/analog/analog_gamepad`)

Drives the USB gamepad sticks and triggers from key travel, for example throttle, brake and steering in driving games.

## How It Works

- Keys mapped to `GP_LX_*`, `GP_LY_*`, `GP_RX_*`, `GP_RY_*`, `GP_LT` or `GP_RT` on the active layers become analog. Their digital press no longer jumps the axis to full.
- Travel maps linearly from `ANALOG_GAMEPAD_START_PM` (default 80, 8% of travel) to `ANALOG_GAMEPAD_FULL_PM` (default 950). Actuation point and Rapid Trigger do not affect it.
- Opposite keys subtract. If several keys drive the same direction, the deepest one wins.
- Reversing direction takes 4 of 127 counts, so jitter at part travel does not reach the host. Movement in one direction keeps full resolution.
- Leaving the layer returns its axes to zero.
- A report is sent only when an axis changes, at most every 4 ms from the module's timer or sooner when a key event wakes the keyboard task.
- Gamepad buttons and the D-pad keep working as before.
- Triggers are described to the host as 0..127, so a released trigger rests at zero.

## Integration

Include from a board's `module.cmake`:

```cmake
include("${DMK_ROOT}/modules/analog/analog_gamepad/module.cmake")
```

The gamepad must be enabled: do not define `NO_GAMEPAD`, or set the CMake variable `GAMEPAD` to override it. The core calls `analog_gamepad_tick()` from the keyboard task. The matrix driver publishes depth (0..1000) after each scan:

```c
for (uint8_t i = 0; i < analog_gamepad_count(); ++i) {
    uint8_t row, col;
    analog_gamepad_position(i, &row, &col);
    analog_gamepad_sample(i, depth[row][col]);
}
```

The matrix task must not run at a lower priority than the keyboard task, so it cannot be preempted by a binding change between these calls.

## Limits

- At most `ANALOG_GAMEPAD_MAX_KEYS` (default 16) axis keys on the active layers.
- This is a generic HID gamepad, not an XInput (Xbox) controller. Games that accept only XInput need a mapper such as Steam Input.
- USB only.
