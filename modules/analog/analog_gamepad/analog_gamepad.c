#include "analog_gamepad.h"
#include "config.h"
#include "gamepad.h"
#include "layers.h"
#include "task.h"

#include <string.h>

enum {
    AXIS_KEYS = GP_RT - GP_LX_L + 1,
    AXES = 6,
    AXIS_MAX = 127,
    REVERSE_STEP = 4, // Jitter at part travel must not reverse the axis.
    REPORT_MS = 4,
    REBIND_MS = 100, // Pick up keymap edits made while the axes are active.
};
_Static_assert(AXIS_KEYS == 10 && GP_LT == GP_LX_L + 8, "Axis keycodes must stay contiguous");

typedef struct {
    uint8_t row, col, axis_key;
} binding_t;

static binding_t bindings[ANALOG_GAMEPAD_MAX_KEYS];
static volatile uint8_t values[ANALOG_GAMEPAD_MAX_KEYS];
static volatile uint8_t binding_count;
static TickType_t last_rebind;
static bool started, pending;
static uint8_t owned; // Axes driven by this module, so digital users keep the others.
static int8_t sent[AXES];
static bool falling[AXES]; // Direction of the last accepted change.

uint8_t analog_gamepad_count(void) {
    return binding_count;
}

void analog_gamepad_position(uint8_t binding, uint8_t *row, uint8_t *col) {
    *row = bindings[binding].row;
    *col = bindings[binding].col;
}

void analog_gamepad_sample(uint8_t binding, uint16_t depth) {
    uint8_t value = 0;
    if (depth >= ANALOG_GAMEPAD_FULL_PM)
        value = AXIS_MAX;
    else if (depth > ANALOG_GAMEPAD_START_PM)
        value = (uint8_t)(((uint32_t)(depth - ANALOG_GAMEPAD_START_PM) * AXIS_MAX) /
                          (ANALOG_GAMEPAD_FULL_PM - ANALOG_GAMEPAD_START_PM));
    values[binding] = value;
}

static uint8_t key_axis(uint8_t axis_key) {
    return axis_key < 8 ? axis_key / 2 : axis_key - 4;
}

static void rebind(void) {
    binding_t next[ANALOG_GAMEPAD_MAX_KEYS] = {0};
    uint8_t count = 0;
    for (unsigned i = 0; i < NUM_KEYS && count < ANALOG_GAMEPAD_MAX_KEYS; ++i) {
        uint32_t key = layers_lookup_key_by_index(i);
        if (analog_gamepad_is_axis(key))
            next[count++] = (binding_t){keyboard_layout[i][0], keyboard_layout[i][1], (uint8_t)(key - GP_LX_L)};
    }
    if (count == binding_count && !memcmp(next, bindings, sizeof(bindings)))
        return;

    // The matrix task must never pair an old depth with a new key.
    taskENTER_CRITICAL();
    memcpy(bindings, next, sizeof(bindings));
    memset((void *)values, 0, sizeof(values));
    binding_count = count;
    taskEXIT_CRITICAL();
}

static void update_axes(void) {
    uint8_t keys[AXIS_KEYS] = {0};
    uint8_t active = 0;
    for (unsigned i = 0; i < binding_count; ++i) {
        uint8_t axis_key = bindings[i].axis_key;
        if (values[i] > keys[axis_key])
            keys[axis_key] = values[i];
        active |= 1U << key_axis(axis_key);
    }

    int8_t next[AXES];
    for (unsigned axis = 0; axis < 4; ++axis)
        next[axis] = (int8_t)(keys[axis * 2 + 1] - keys[axis * 2]);
    next[4] = (int8_t)keys[8];
    next[5] = (int8_t)keys[9];

    // Released axes return to zero once; after that their value is not ours.
    uint8_t update = active | owned;
    owned = active;
    const gamepad_state_t *state = gamepad_get_state();
    int8_t output[AXES] = {state->x, state->y, state->z, state->rz, state->rx, state->ry};
    for (unsigned axis = 0; axis < AXES; ++axis) {
        if (!(update & (1U << axis)))
            continue;
        int delta = next[axis] - sent[axis];
        bool end_stop = !next[axis] || next[axis] == AXIS_MAX || next[axis] == -AXIS_MAX;
        bool same_way = (delta < 0) == falling[axis];
        if (delta && (end_stop || same_way || delta >= REVERSE_STEP || delta <= -REVERSE_STEP)) {
            falling[axis] = delta < 0;
            sent[axis] = next[axis];
            pending = true;
        }
        output[axis] = sent[axis];
    }
    gamepad_set_axis_left(output[0], output[1]);
    gamepad_set_axis_right(output[2], output[3]);
    gamepad_set_triggers(output[4], output[5]);
}

TickType_t analog_gamepad_tick(TickType_t now) {
    static uint16_t previous_layers;
    uint16_t layers = layers_get_state() | layers_get_default();
    if (!started || layers != previous_layers || (TickType_t)(now - last_rebind) >= pdMS_TO_TICKS(REBIND_MS)) {
        started = true;
        previous_layers = layers;
        last_rebind = now;
        rebind();
    }
    if (!binding_count && !owned && !pending)
        return portMAX_DELAY;

    update_axes();
    if (pending && gamepad_send())
        pending = false;
    if (!binding_count && !pending)
        return portMAX_DELAY;
    TickType_t wait = pdMS_TO_TICKS(REPORT_MS);
    return wait ? wait : 1;
}
