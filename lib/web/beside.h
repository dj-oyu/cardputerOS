/* A page's scripts on a core of their own: beside.c.  "The scripts" is the code that the engine runs, wherever it does. */
#pragma once
#include <cz/types.h>
#include <cz/resident.h>

#define WEB_SIDE_STACK (1u << 20)        /* lib/oxide/lib.rs counts on it */
extern uintptr_t web_side_stack;         /* where it is; 0: no scripts */
extern cz_group_t web_cores;             /* the cores of a page: the scripts, and those that parse */

/* Runs entry() on a stack of its own to its end, on a worker while there is one (wanted) and it computes. */
int  web_side_run(int (*entry)(void), bool wanted);
/* For the scripts, on any core.  post: core 0 does it some time, before the next call; false: call instead.  call: fn(arg)
 * on core 0, on the thread that called web_side_run(). */
bool web_side_post(i32 op, const i32 *a, const char *s, size_t sn, const char *t, size_t tn);
void web_side_kick(void);                /* on a worker: core 0 is to look now, not when there is more */
void web_side_call(void (*fn)(void *), void *arg);
/* The short way for the scripts at home: true, and they are core 0 until web_side_leave(). */
bool web_side_enter(void);
void web_side_leave(void);
void web_side_move(void);                /* to a worker, if there is one now; or back, if somebody else needs the core */
bool web_side_scripts(void);             /* are we the scripts? */
/* Core 0: do the scripts run on another core at this moment? */
bool web_side_away(void);

/* js.c: the others have the CPU for a while.  And: does what was posted. */
void web_js_yield(void);
void web_js_posted(i32 op, const i32 *a, const char *s, size_t sn, const char *t, size_t tn);
