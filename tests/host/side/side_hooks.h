/* Included before lib/web/side.c too: with SIDE_TRACE its accesses to the positions are also lines of the trace. */
#pragma once
#define CZ_HOST_TEST
#include <stdio.h>
#include <string.h>
void trace_lock(void);
void trace_unlock(void);
void trace(const char *what, long n);
#ifdef SIDE_TRACE
static inline unsigned traced_load(const unsigned *p, const char *what)
{
    trace_lock();
    unsigned v = __atomic_load_n(p, __ATOMIC_ACQUIRE);
    trace(what, v);
    trace_unlock();
    return v;
}
static inline void traced_store(unsigned *p, unsigned v, const char *what)
{
    trace_lock();
    trace(what, -1);
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
    trace_unlock();
}
/* What was done with an item is told together with the new position. */
extern char *trace_applied;
#define SIDE_LOAD(p, what)     traced_load(p, what)
#define SIDE_STORE(p, v, what) traced_store(p, v, !strcmp(what, "applied") ? trace_applied : what)
#define SIDE_NOTE(what, n)     (trace_lock(), trace(what, n), trace_unlock())
#define trace_value(what, v)   snprintf(trace_applied, 40, "applied %s %ld", what, (long)(v))
#else
#define trace_value(what, v)   ((void)0)
#endif
