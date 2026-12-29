/* Optional kernel benchmark. The caller owns the buffer until end(). */
#pragma once
#include <cz/types.h>

#ifdef CZ_V3D_STALL_BENCH
#include <cz/kernel.h>
typedef struct {
    /* Slot i is VideoCore IV table 82 event 14+i, separately for CT0 and CT1. */
    u32 bin[16], render[16];
} cz_v3d_stall_t;

/* Pair on the same thread, without nesting. Only the caller and its optional
 * worker count. The worker slot may be populated lazily during the frame.
 * Synchronize with the worker before ending. A negative result invalidates the entire capture. */
void cz_v3d_stall_begin(cz_v3d_stall_t *buf, unsigned capacity, cz_thread_t *const *worker);
int cz_v3d_stall_end(void);
#endif
