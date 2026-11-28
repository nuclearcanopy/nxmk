/* Depth stream state machine; see depth_stream.h and docs/en/via-debug.md.
 * Pure C on purpose: the host test links this file alone. */
#include "depth_stream.h"

#define STREAM_COLS 15
#define STREAM_ROWS 4
#define STREAM_KEYS (STREAM_COLS * STREAM_ROWS) /* 60 */
#define STREAM_TRAVEL_MAX 1000

static bool s_enabled; /* RAM only: off at boot and after replug */
static uint8_t s_pressed[(STREAM_KEYS + 7) / 8]; /* pressed bitmap, 60 bits used */
static uint8_t s_active_col = 0xFF; /* 0xFF: no active key */
static uint8_t s_active_row = 0xFF;
static uint16_t s_act_pm;
static uint16_t s_raw;
static uint16_t s_travel_pm;
static bool s_key_pressed;
/* Publish contract: the producer (matrix task) builds the frame during the
 * scan at its elevated priority, above the USB consumer, and never blocks
 * mid-build, so pass_end's writes are never observed partial. The consumer
 * copies under PRIMASK (PendSV masked), freezing this task, so a copy never
 * races a rebuild. s_frame (incl. s_seq in byte 11) is written before
 * s_dirty = true, and take_frame's clear cannot drop a frame published during
 * the copy because none can be published while PRIMASK is set. */
static uint8_t s_frame[32];
static volatile bool s_dirty;
static uint8_t s_seq;

bool hhkb_stream_enabled(void) {
    return s_enabled;
}

void hhkb_stream_set_enabled(bool enabled) {
    if (enabled == s_enabled) return;
    s_enabled = enabled;
    if (enabled) {
        /* Fresh session: forget state left over from a previous run. */
        for (unsigned i = 0; i < sizeof(s_pressed); ++i) s_pressed[i] = 0;
        s_active_col = 0xFF;
        s_active_row = 0xFF;
        s_dirty = false;
    }
}

static bool pressed_get(uint8_t col, uint8_t row) {
    unsigned bit = (unsigned)col * STREAM_ROWS + row;
    return ((s_pressed[bit / 8] >> (bit % 8)) & 1u) != 0;
}

static void pressed_set(uint8_t col, uint8_t row, bool pressed) {
    unsigned bit = (unsigned)col * STREAM_ROWS + row;
    if (pressed) s_pressed[bit / 8] |= (uint8_t)(1u << (bit % 8));
    else s_pressed[bit / 8] &= (uint8_t)~(1u << (bit % 8));
}

void hhkb_stream_pass_begin(uint16_t act_pm) {
    if (!s_enabled) return;
    s_act_pm = act_pm;
}

void hhkb_stream_feed(uint8_t col, uint8_t row, uint16_t raw, uint16_t travel_pm, bool pressed) {
    if (!s_enabled) return;
    if (col >= STREAM_COLS || row >= STREAM_ROWS) return;
    bool was = pressed_get(col, row);
    pressed_set(col, row, pressed);
    if (pressed && !was) {
        /* A new press makes this key the active one. */
        s_active_col = col;
        s_active_row = row;
    }
    if (col == s_active_col && row == s_active_row) {
        /* The active key's sample is cached every fed pass. */
        s_raw = raw;
        s_travel_pm = travel_pm > STREAM_TRAVEL_MAX ? STREAM_TRAVEL_MAX : travel_pm;
        s_key_pressed = pressed;
    }
}

void hhkb_stream_pass_end(void) {
    if (!s_enabled) return;
    if (s_active_col == 0xFF) return;
    s_frame[0] = 0xA5; /* magic: VIA echoes start with 0x07/0x08/0x09 */
    s_frame[1] = 1;    /* version */
    s_frame[2] = s_key_pressed ? 0x01 : 0x00;
    s_frame[3] = s_active_col;
    s_frame[4] = s_active_row;
    s_frame[5] = (uint8_t)s_raw;
    s_frame[6] = (uint8_t)(s_raw >> 8);
    s_frame[7] = (uint8_t)s_travel_pm;
    s_frame[8] = (uint8_t)(s_travel_pm >> 8);
    s_frame[9] = (uint8_t)s_act_pm;
    s_frame[10] = (uint8_t)(s_act_pm >> 8);
    s_frame[11] = s_seq++; /* wraps */
    for (unsigned i = 12; i < 32; ++i) s_frame[i] = 0;
    s_dirty = true;
}

bool hhkb_stream_take_frame(uint8_t out[32]) {
    if (!s_dirty) return false;
    for (unsigned i = 0; i < 32; ++i) out[i] = s_frame[i];
    s_dirty = false;
    return true;
}
