/* A clock for fixed-duration sprite frames. The owner supplies monotonic
 * milliseconds and sleeps until next_ms using its normal event wait. */
#pragma once
#include <cz/types.h>

typedef struct {
    u64 start_ms, next_ms;
    unsigned step_ms, count;
} ak_frame_loop_t;

static inline unsigned ak_frame_sample(ak_frame_loop_t *loop, u64 now, bool playing)
{
    if (!playing || !loop->step_ms || loop->count < 2) {
        loop->next_ms = 0;
        return 0;
    }
    u64 elapsed = now - loop->start_ms;
    loop->next_ms = now + loop->step_ms - elapsed % loop->step_ms;
    return (elapsed / loop->step_ms) % loop->count;
}
