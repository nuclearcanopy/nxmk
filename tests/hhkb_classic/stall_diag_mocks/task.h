#pragma once
// Minimal task surface for host-compiling stall_diag.h. The test controls the
// tick through mock_tick so it can drive the wrap-safe wake metric deterministically.
#include "FreeRTOS.h"
extern TickType_t mock_tick;
#define xTaskGetTickCount() (mock_tick)
