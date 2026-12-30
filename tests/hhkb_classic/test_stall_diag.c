/* Host test for the wrap-safe stall wake metric and the stall event ring.
 * Compiled by tests/run_all_tests.sh with -DHHKB_STALL_DIAG=1 against the
 * stub headers in tests/hhkb/stall_diag_mocks. */
#define CONFIG_H 1 /* skip the real keyboards/hhkb_pro/config.h body */
#include "stall_diag.h"
#include <assert.h>
#include <stdio.h>

TIM_mock_t mock_tim2; /* from the stm32l072xx.h mock */
TickType_t mock_tick; /* from the task.h mock */

int main(void) {
    /* (a) a 21 ms wake across the 16.384 ms TIM2 wrap reports 21000 us, not 4616. */
    mock_tick = 0;
    mock_tim2.CNT = 100;
    stall_mark_t ma = stall_mark();
    /* 21 ms later: 84000 TIM2 ticks, which wraps past 0xFFFF. */
    mock_tick = 21;
    mock_tim2.CNT = (uint16_t)(100 + 21000u * 4u);
    uint32_t raw = ((uint16_t)((uint16_t)mock_tim2.CNT - ma.cnt)) / 4U;
    assert(raw == 4616u);                 /* what the old raw subtraction showed */
    assert(stall_us_since(ma) == 21000u); /* wrap-safe: 21 ms, not ~4.6 ms */

    /* (b) 5 to 11 ms values keep the 0.25 us TIM2 resolution (not rounded to ms). */
    static const uint32_t us_cases[] = {5000u, 5250u, 7500u, 10250u, 11000u};
    for (unsigned i = 0; i < sizeof us_cases / sizeof us_cases[0]; i++) {
        uint32_t us = us_cases[i];
        mock_tick = 0;
        mock_tim2.CNT = 0;
        stall_mark_t mb = stall_mark();
        mock_tick = us / 1000u;      /* < 12 ms so the counter path is used */
        mock_tim2.CNT = us * 4u;     /* 4 ticks per us */
        assert(stall_us_since(mb) == us);
    }

    /* (c) at the 12 ms boundary the metric falls back to the 1 ms RTOS tick. */
    mock_tick = 0;
    mock_tim2.CNT = 0;
    stall_mark_t mc = stall_mark();
    mock_tick = 12;
    mock_tim2.CNT = 11200u * 4u; /* counter understates 11.2 ms */
    assert(stall_us_since(mc) == 12000u); /* tick path: 12 ms, not 11200 */
    /* just below the boundary the counter keeps its sub-ms resolution. */
    mock_tick = 0;
    mock_tim2.CNT = 0;
    stall_mark_t md = stall_mark();
    mock_tick = 11;
    mock_tim2.CNT = 11200u * 4u;
    assert(stall_us_since(md) == 11200u); /* counter path */

    /* (d) the ring keeps the newest 8 events and drops the oldest past 8. */
    stall_ring_t ring = {0};
    for (unsigned i = 0; i < 9; i++) {
        mock_tick = (TickType_t)i;
        stall_ring_push(&ring, (uint8_t)i, 10000u + i * 1000u); /* all >= 10 ms */
    }
    stall_event_t out[STALL_RING_CAP];
    uint8_t n = stall_ring_take(&ring, out);
    assert(n == 8u);
    /* The oldest (i=0) is dropped; the newest 8 (i=1..8) survive, oldest-first. */
    for (uint8_t k = 0; k < n; k++) {
        unsigned i = (unsigned)k + 1u;
        assert(out[k].us == 10000u + i * 1000u);
        assert(out[k].kind == (uint8_t)i);
        assert(out[k].tick_ms == i * portTICK_PERIOD_MS);
    }
    /* The ring is cleared once drained. */
    assert(stall_ring_take(&ring, out) == 0u);

    puts("stall_diag: ok");
    return 0;
}
