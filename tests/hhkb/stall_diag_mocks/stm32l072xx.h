#pragma once
// Minimal TIM2 surface for host-compiling stall_diag.h. The test drives CNT to
// exercise the 16-bit wrap (ARR 0xFFFF at 4 ticks/us, wrapping every 16.384 ms).
#include <stdint.h>
typedef struct { volatile uint32_t CNT; } TIM_mock_t;
extern TIM_mock_t mock_tim2;
#define TIM2 (&mock_tim2)
