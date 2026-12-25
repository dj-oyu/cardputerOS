/* Private declarations of drivers/ir. */
#pragma once
#include <cz/ir.h>

#define IR_TAG "ir"

typedef struct {
    const char *name;
    int  (*rx_start)(void);          /* deliver edges through ir_rx_edge()   */
    void (*rx_stop)(void);
    /* Send d[0..n-1] (mark first) on a carrier of hz; blocks until it is out. */
    int  (*tx)(const u32 *d, int n, u32 hz, int duty);
} cz_ir_backend_t;
void cz_ir_register_backend(const cz_ir_backend_t *b);

/* The receiver output changed to mark / space at time now_us [IRQ-safe]. */
void ir_rx_edge(bool mark, u64 now_us);

/* ---- ir_ac.c (portable): the bytes of an air conditioner's code ------------ */
#define IR_AC_MAX_STATE 53
/* The number of bytes, or -CZ_EINVAL (no such brand). */
int  ir_ac_state(const cz_ir_ac_t *ac, bool was_on, u8 *out);

/* ---- ir_plan.c (portable): durations as whole carrier periods ------------- */
typedef struct {
    u32  periods;
    bool mark;
} ir_seg_t;
/* Splits long segments at max_periods.  The rounding error does not add up.
 * Returns the number of segments, -CZ_ENOSPC, or -CZ_EINVAL. */
int  ir_plan(const u32 *d, int n, u32 hz, u32 max_periods, ir_seg_t *out, int max);
