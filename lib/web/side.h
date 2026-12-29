/* The way from a page's scripts to core 0 when they run on a core of their own (js.c): a queue that only the scripts fill
 * and only core 0 empties.  What needs no answer goes in and the script goes on; a call goes in too, so it finds everything
 * done that came before it, and the script leaves its core until core 0 has done it.
 *
 * formal/side/Join.lean is this file as a model, with proofs: nothing lost or out of turn, no race on ARM's memory, nobody
 * waits for ever.  tests/host/side replays what this code does on that model.  This file knows nothing of the kernel; js.c
 * and the test bring the five functions at the end. */
#pragma once
#include <cz/types.h>

#define SIDE_CALL (-1)                   /* .op of a call */
#ifndef SIDE_SLOTS
#define SIDE_SLOTS 256u                  /* a power of two */
#endif
#define SIDE_TEXT 88u                    /* longer: in a block of the scripts' memory */
#define SIDE_LENT (1u << 20)             /* in such blocks at a time; what is longer is a call */

typedef struct {
    i32 op, a[3];
    u32 sn, tn;
    union {
        u8 text[SIDE_TEXT];
        struct { void (*fn)(void *); void *arg; };
    };
    u8 *more;
} side_item_t;

typedef struct {
    /* the scripts' */
    __attribute__((aligned(64))) u32 wr;
    u32 rd_seen, told, freed;
    size_t lent;
    side_item_t item[SIDE_SLOTS];
    /* core 0's */
    __attribute__((aligned(64))) u32 rd;
} side_t;

/* The scripts' side.  s and t are copied.  False: too long, call instead. */
bool side_post(side_t *q, i32 op, const i32 *a, const void *s, size_t sn, const void *t, size_t tn);
/* Runs fn(arg) on core 0, after all that was posted.  arg may be on the caller's stack. */
void side_call(side_t *q, void (*fn)(void *), void *arg);
/* Core 0: does what is in the queue; how many.  Before the scripts get a core, and whenever side_kick() was called. */
u32 side_drain(side_t *q);

/* ---- not here ---- */
void  side_leave(side_t *q);             /* scripts: gives the core back; returns when core 0 has emptied the queue */
bool  side_at_home(void);                /* scripts: on core 0, on the thread that empties the queue */
void  side_kick(side_t *q);              /* scripts, not at home: there is something to do, but they go on */
void  side_do(side_t *q, const side_item_t *i, const u8 *s, const u8 *t);     /* core 0; a call's fn is called here */
void *side_block(void *p, size_t n);     /* scripts: memory of theirs, n = 0: gives it back */
