/* A thread whose computation goes to another core while it computes, and comes home for everything else.
 *
 * It has a stack of its own and is a fiber (cz/fiber.h).  A worker takes it up as a resident (cz/resident.h); whatever it needs
 * of the kernel it asks for with cz_away_call(): it leaves the worker, and the thread, on core 0, does it.  So the thread waits
 * while its computation is away, and never for something else.  Without a free core the thread computes itself, and looks again later.
 * Trips that are not worth it (a call comes soon) keep it at home for a while. */
#pragma once
#include <cz/fiber.h>
#include <cz/resident.h>

#ifdef CZ_POOL_RESIDENT
typedef struct cz_away {
    /* Set these before cz_away_run(); the rest is private and zero. */
    cz_group_t *group;                   /* without a queue */
    const void *from, *to;               /* its code: it may be stopped at any instruction in it (cz_fiber_watch); or NULL */
    void (*arrive)(struct cz_away *);    /* before it goes on, on any core: registers that belong to a core.  Or NULL */
    void (*rest)(struct cz_away *);      /* core 0: others have it for a while; NULL: cz_yield() */
    bool here;                           /* never leave core 0 */

    cz_fiber_t f;
    cz_resident_t r;
    int (*fn)(void *);
    void *arg;
    int rc;
    void (*call)(void *);
    void *call_arg;
    bool stay, serving;
    u32 calls, seen, visit_us, shorts;
    u64 since;
    u32 trips, home;                     /* times that it went away, and that it computed at home */
} cz_away_t;

/* A thread of core 0: runs fn(arg) to its end on `stack` and returns what it does.  The thread's own stack is for the calls. */
int  cz_away_run(cz_away_t *a, void *stack, size_t size, int (*fn)(void *), void *arg);
/* The rest is for fn, on any core.  call: fn(arg) on core 0, on the thread; it may block. */
void cz_away_call(cz_away_t *a, void (*fn)(void *), void *arg);
/* Now and then in a long computation: goes to a core that is free, or home if somebody else needs this one; at home it lets
 * others run.  Cheap. */
void cz_away_look(cz_away_t *a);
#endif

/* The short form, in every kernel: runs fn(arg) that way, with a stack of `stack` bytes for it, and returns its result.  fn may only
 * compute, use the heap and call cz_breathe(); all programs together get two cores for this.  (cz_offload() costs less, for up to 100 ms.) */
int  cz_away(int (*fn)(void *), void *arg, size_t stack);
/* In a long computation, wherever it runs, every ms or so: others get the CPU of core 0, cz_away() changes the core.  Nothing in an item. */
void cz_breathe(void);
