/* A computation with a stack of its own that can stop anywhere and go on on another core: a worker takes it up as a
 * resident (cz/resident.h), or a thread of core 0 does.  One core at a time; whoever hands it on does so with
 * something that orders memory (cz_res_start() and the end of a resident do). */
#pragma once
#include <cz/types.h>

#ifdef CZ_POOL_RESIDENT
typedef struct {
    u64 sp, back;                /* private, like the rest but `done` */
    void (*fn)(void *);
    void *arg;
    u8 *stack;
    bool done;                   /* fn has returned */
} cz_fiber_t;

#define CZ_FIBER_MIN 4096u       /* bytes of stack */
void cz_fiber_init(cz_fiber_t *f, void *stack, size_t size, void (*fn)(void *), void *arg);
/* Runs it until it pauses or ends.  Not after `done`. */
void cz_fiber_run(cz_fiber_t *f);
/* In the fiber: back to whoever runs it.  Returns in the next cz_fiber_run(), maybe on another core. */
void cz_fiber_pause(cz_fiber_t *f);
#endif
