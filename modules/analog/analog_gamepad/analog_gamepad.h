#pragma once

#include "FreeRTOS.h"
#include "keys.h"

#include <stdbool.h>
#include <stdint.h>

// Keys bound to the stick and trigger keycodes drive those axes by travel depth.
#ifndef ANALOG_GAMEPAD_MAX_KEYS
#define ANALOG_GAMEPAD_MAX_KEYS 16
#endif
#ifndef ANALOG_GAMEPAD_START_PM
#define ANALOG_GAMEPAD_START_PM 80 // Travel (permille) where the axis leaves zero.
#endif
#ifndef ANALOG_GAMEPAD_FULL_PM
#define ANALOG_GAMEPAD_FULL_PM 950 // Travel (permille) of full deflection.
#endif
#if ANALOG_GAMEPAD_START_PM < 0 || ANALOG_GAMEPAD_FULL_PM > 1000 || ANALOG_GAMEPAD_FULL_PM <= ANALOG_GAMEPAD_START_PM
#error "Analog gamepad travel must satisfy 0 <= START < FULL <= 1000"
#endif

static inline bool analog_gamepad_is_axis(uint32_t key) {
    return key >= GP_LX_L && key <= GP_RT;
}

// Matrix task: publish the depth of each bound key after a scan.
uint8_t analog_gamepad_count(void);
void analog_gamepad_position(uint8_t binding, uint8_t *row, uint8_t *col);
void analog_gamepad_sample(uint8_t binding, uint16_t depth);

// Keyboard task: follow the active layers, send changes, return the next wait.
TickType_t analog_gamepad_tick(TickType_t now);
