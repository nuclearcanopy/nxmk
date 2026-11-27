#pragma once
// Minimal FreeRTOS surface for host-compiling stall_diag.h.
#include <stdint.h>
typedef uint32_t TickType_t;
#define pdMS_TO_TICKS(x) (x)
#define portTICK_PERIOD_MS 1u
