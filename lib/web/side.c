/* The queue of side.h. */
#if (defined(CZ_WEB) && defined(CZ_OXIDE_SHELL)) || defined(CZ_HOST_TEST)
#include "side.h"
#include <string.h>

/* The test puts its own in their place, which also write a trace. */
#ifndef SIDE_LOAD
#define SIDE_LOAD(p, what)     __atomic_load_n(p, __ATOMIC_ACQUIRE)
#define SIDE_STORE(p, v, what) __atomic_store_n(p, v, __ATOMIC_RELEASE)
#define SIDE_NOTE(what, n)     ((void)0)
#endif

/* What core 0 has done is ours again. */
static void look(side_t *q)
{
    q->rd_seen = SIDE_LOAD(&q->rd, "look");
    for (; q->freed != q->rd_seen; q->freed++) {
        side_item_t *i = &q->item[q->freed % SIDE_SLOTS];
        if (i->more) {
            q->lent -= i->sn + i->tn;
            side_block(i->more, 0);
            i->more = NULL;
        }
    }
}

/* Core 0 is to work.  At home that is us. */
static void rest(side_t *q)
{
    if (side_at_home())
        side_drain(q);
    else
        side_leave(q);
    q->told = q->wr;
}

/* A free place.  Only a fresh look may send us to sleep. */
static side_item_t *place(side_t *q)
{
    while (q->wr - q->rd_seen == SIDE_SLOTS) {
        look(q);
        if (q->wr - q->rd_seen == SIDE_SLOTS)
            rest(q);
    }
    return &q->item[q->wr % SIDE_SLOTS];
}

static void publish(side_t *q)
{
    SIDE_NOTE("fill", -1);
    SIDE_STORE(&q->wr, q->wr + 1, "publish");
}

bool side_post(side_t *q, i32 op, const i32 *a, const void *s, size_t sn, const void *t, size_t tn)
{
    const size_t n = sn + tn;
    u8 *more = NULL;
    if (sn > SIDE_LENT || tn > SIDE_LENT)
        return false;
    if (n > SIDE_TEXT) {
        if (q->lent + n > SIDE_LENT)
            look(q);
        if (q->lent + n > SIDE_LENT || !(more = side_block(NULL, n)))
            return false;
        q->lent += n;
    }
    SIDE_NOTE("issue", a[0]);
    side_item_t *i = place(q);
    u8 *to = more ? more : i->text;
    if (sn)
        memcpy(to, s, sn);
    if (tn)
        memcpy(to + sn, t, tn);
    i->op = op;
    memcpy(i->a, a, sizeof i->a);
    i->sn = (u32)sn;
    i->tn = (u32)tn;
    i->more = more;
    publish(q);
    if ((q->wr - q->told >= SIDE_SLOTS / 4 || more) && !side_at_home()) {
        q->told = q->wr;
        side_kick(q);
    }
    return true;
}

void side_call(side_t *q, void (*fn)(void *), void *arg)
{
    SIDE_NOTE("ask", -1);
    side_item_t *i = place(q);
    i->op = SIDE_CALL;
    i->sn = i->tn = 0;
    i->fn = fn;
    i->arg = arg;
    i->more = NULL;
    publish(q);
    for (;;) {                           /* done when core 0 has passed it: that also shows us what fn wrote */
        look(q);
        if (q->rd_seen == q->wr)
            return;
        rest(q);
    }
}

u32 side_drain(side_t *q)
{
    u32 n = 0;
    while (q->rd != SIDE_LOAD(&q->wr, "seeWr")) {
        const side_item_t *i = &q->item[q->rd % SIDE_SLOTS];
        SIDE_NOTE("begin", -1);
        const u8 *s = i->more ? i->more : i->text;
        side_do(q, i, s, s + i->sn);
        SIDE_STORE(&q->rd, q->rd + 1, "applied");       /* i is no longer ours */
        n++;
    }
    return n;
}
#endif
