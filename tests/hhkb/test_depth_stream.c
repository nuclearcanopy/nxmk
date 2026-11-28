/* Host test for the pure-C depth stream state machine.
 * Links depth_stream.c only: no FreeRTOS, USB or board code. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include "depth_stream.h"

static uint16_t le16(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static unsigned s_next_seq; /* expected seq of the next taken frame */

static void take_checked(uint8_t frame[32]) {
    assert(hhkb_stream_take_frame(frame));
    assert(frame[11] == (uint8_t)s_next_seq);
    ++s_next_seq;
}

int main(void) {
    uint8_t frame[32];

    /* Default off: feeds and passes build nothing. */
    assert(!hhkb_stream_enabled());
    hhkb_stream_pass_begin(350);
    hhkb_stream_feed(3, 1, 2000, 600, true);
    hhkb_stream_pass_end();
    assert(!hhkb_stream_take_frame(frame));

    /* Enable. */
    hhkb_stream_set_enabled(true);
    assert(hhkb_stream_enabled());
    hhkb_stream_set_enabled(true); /* idempotent */
    assert(hhkb_stream_enabled());

    /* No active key yet: nothing is built. */
    hhkb_stream_pass_begin(350);
    hhkb_stream_pass_end();
    assert(!hhkb_stream_take_frame(frame));

    /* Press at (3,1) with travel 600 and actuation 350 pm. */
    hhkb_stream_pass_begin(350);
    hhkb_stream_feed(3, 1, 2000, 600, true);
    hhkb_stream_pass_end();
    take_checked(frame);
    assert(frame[0] == 0xA5);
    assert(frame[1] == 1);
    assert(frame[2] & 0x01);
    assert(frame[3] == 3 && frame[4] == 1);
    assert(le16(&frame[5]) == 2000);
    assert(le16(&frame[7]) == 600);
    assert(le16(&frame[9]) == 350);
    for (unsigned i = 12; i < 32; ++i) assert(frame[i] == 0);
    assert(!hhkb_stream_take_frame(frame)); /* nothing new */

    /* The active key's sample is cached on every fed pass. */
    hhkb_stream_pass_begin(350);
    hhkb_stream_feed(3, 1, 1500, 800, true);
    hhkb_stream_feed(5, 0, 2400, 100, false); /* not active: ignored */
    hhkb_stream_pass_end();
    take_checked(frame);
    assert(le16(&frame[5]) == 1500 && le16(&frame[7]) == 800);
    assert(frame[3] == 3 && frame[4] == 1);

    /* A later press at (5,0) switches the active key. */
    hhkb_stream_pass_begin(350);
    hhkb_stream_feed(3, 1, 1500, 800, true);
    hhkb_stream_feed(5, 0, 2400, 100, true);
    hhkb_stream_pass_end();
    take_checked(frame);
    assert(frame[3] == 5 && frame[4] == 0);
    assert(frame[2] & 0x01);
    assert(le16(&frame[7]) == 100);

    /* Release keeps emitting with pressed = 0. */
    hhkb_stream_pass_begin(350);
    hhkb_stream_feed(5, 0, 2900, 20, false);
    hhkb_stream_pass_end();
    take_checked(frame);
    assert(frame[3] == 5 && frame[4] == 0);
    assert(!(frame[2] & 0x01));
    assert(le16(&frame[7]) == 20);

    /* Out-of-range col/row is ignored: no active switch, no crash. */
    hhkb_stream_pass_begin(350);
    hhkb_stream_feed(15, 0, 1, 1, true);
    hhkb_stream_feed(3, 4, 1, 1, true);
    hhkb_stream_feed(3, 1, 1200, 300, false);
    hhkb_stream_pass_end();
    take_checked(frame);
    assert(frame[3] == 5 && frame[4] == 0);
    assert(!(frame[2] & 0x01));
    assert(le16(&frame[7]) == 20);

    /* Seq increments per built frame and wraps at 256. */
    for (unsigned i = 0; i < 300; ++i) {
        hhkb_stream_pass_begin(350);
        hhkb_stream_feed(5, 0, 1000, (uint16_t)i, false);
        hhkb_stream_pass_end();
        take_checked(frame);
    }
    assert(s_next_seq == 305);

    /* Travel is clamped to the 1000 pm full scale (STREAM_TRAVEL_MAX). */
    hhkb_stream_pass_begin(350);
    hhkb_stream_feed(5, 0, 2000, 2500, true); /* over-range travel clamps */
    hhkb_stream_pass_end();
    take_checked(frame);
    assert(frame[2] & 0x01);
    assert(le16(&frame[7]) == 1000);

    /* A key pressed again after release becomes active again. */
    hhkb_stream_pass_begin(750);
    hhkb_stream_feed(3, 1, 900, 700, true);
    hhkb_stream_pass_end();
    take_checked(frame);
    assert(frame[3] == 3 && frame[4] == 1);
    assert(frame[2] & 0x01);
    assert(le16(&frame[9]) == 750);
    assert(!hhkb_stream_take_frame(frame));

    /* Two builds before one take: the newest frame wins and the seq gap
     * shows the overwritten one. */
    hhkb_stream_pass_begin(350);
    hhkb_stream_feed(3, 1, 500, 100, true);
    hhkb_stream_pass_end();
    hhkb_stream_pass_begin(350);
    hhkb_stream_feed(3, 1, 600, 200, true);
    hhkb_stream_pass_end();
    ++s_next_seq; /* the overwritten frame still consumed a seq */
    take_checked(frame);
    assert(le16(&frame[5]) == 600 && le16(&frame[7]) == 200);
    assert(!hhkb_stream_take_frame(frame));

    /* Disabling stops frame building; nothing new is left behind. */
    hhkb_stream_set_enabled(false);
    assert(!hhkb_stream_enabled());
    hhkb_stream_pass_begin(350);
    hhkb_stream_feed(3, 1, 900, 700, true);
    hhkb_stream_pass_end();
    assert(!hhkb_stream_take_frame(frame));
    return 0;
}
