/* A computation with a stack of its own that can stop anywhere and go on on another core: a worker takes it up as a
 * resident (cz/resident.h), or a thread of core 0 does.  One core at a time; whoever hands it on does so with
 * something that orders memory (cz_res_start() and the end of a resident do). */
#pragma once
#include <cz/types.h>

#ifdef CZ_POOL_RESIDENT
typedef struct cz_fiber {
    u64 sp, back;                /* private, like the rest but `done` */
    void (*fn)(void *);
    void *arg;
    u8 *stack;
    size_t size;
    uintptr_t from, to;          /* cz_fiber_watch() */
    bool (*wanted)(struct cz_fiber *);
    void (*bend)(struct cz_fiber *);
    bool done;                   /* fn has returned */
} cz_fiber_t;

#define CZ_FIBER_MIN 4096u       /* bytes of stack */
void cz_fiber_init(cz_fiber_t *f, void *stack, size_t size, void (*fn)(void *), void *arg);
/* Runs it until it pauses or ends.  Not after `done`. */
void cz_fiber_run(cz_fiber_t *f);
/* In the fiber: back to whoever runs it.  Returns in the next cz_fiber_run(), maybe on another core. */
void cz_fiber_pause(cz_fiber_t *f);

/* For a fiber that computes for long without asking whether it should stop: an interrupt asks wanted(), on a worker every
 * 5 ms, on core 0 after each one that comes anyway.  If so, the fiber calls fn() where it is, which may pause it or
 * yield, and then goes on as if nothing had been.  Only between instructions in [from, to): code that has no lock, masks no
 * interrupts and keeps nothing that belongs to a core, so no kernel code; elsewhere it is tried again soon.
 * wanted() is called with interrupts masked and may not block.  Core 0, while the fiber does not run.  False: too many (CZ_FIBERS_WATCHED).
 * cz_fiber_unwatch() before its memory goes. */
#define CZ_FIBERS_WATCHED 8
bool cz_fiber_watch(cz_fiber_t *f, const void *from, const void *to, bool (*wanted)(cz_fiber_t *), void (*fn)(cz_fiber_t *));
void cz_fiber_unwatch(cz_fiber_t *f);
#endif
