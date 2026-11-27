/* 500 Hz analog depth stream: one 32-byte frame per scan pass for the key
 * that is active (last one seen pressing). Pure C, host-testable: no
 * FreeRTOS, USB or board headers. See docs/en/via-debug.md for the frame
 * layout and the VIA ids 40/41 that gate it. */
#ifndef HHKB_DEPTH_STREAM_H
#define HHKB_DEPTH_STREAM_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* RAM only: off at boot and after every replug. */
bool hhkb_stream_enabled(void);
void hhkb_stream_set_enabled(bool enabled);

/* One scan pass: actuation point, per-key samples, then frame build. */
void hhkb_stream_pass_begin(uint16_t act_pm);
void hhkb_stream_feed(uint8_t col, uint8_t row, uint16_t raw, uint16_t travel_pm, bool pressed);
void hhkb_stream_pass_end(void);

/* Copy out the newest frame; false when nothing new is pending. */
bool hhkb_stream_take_frame(uint8_t out[32]);

#ifdef __cplusplus
}
#endif

#endif /* HHKB_DEPTH_STREAM_H */
