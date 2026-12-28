/* Memory for a page's scripts (shell.c).  The engine and its compiler take and give back small blocks all the time: a
 * quarter of the time to compile went into the kernel's heap, which looks for a fitting block, checks it and joins its
 * neighbours.  Blocks of up to SMALL bytes are cut from slabs here and come back to a list for each size.  The slabs go
 * with the page.  Only Rust uses this: it says the size when it gives a block back. */
#define SMALL 512u
#define SLAB  16384u
extern void *cz_private_resize(void *, void *, size_t);

static void *small_take(small_t *s, size_t n)
{
    size_t k = n ? (n + 15) / 16 : 1;
    void **p = s->free[k];
    if (p) {
        s->free[k] = *p;
    } else {
        if ((size_t)(s->end - s->at) < k * 16) {
            u8 *slab = s->heap ? cz_private_resize(s->heap, NULL, SLAB) : cz_malloc(SLAB);
            if (!slab)
                return NULL;
            size_t rest = (size_t)(s->end - s->at) / 16;
            if (rest) {                  /* less than was asked for, so there is a list for it */
                *(void **)s->at = s->free[rest];
                s->free[rest] = s->at;
            }
            *(void **)slab = s->slabs;
            s->slabs = slab;
            s->at = slab + 16;
            s->end = slab + SLAB;
            s->bytes += SLAB;
        }
        p = (void **)s->at;
        s->at += k * 16;
    }
    s->out++;
    return p;
}

static void small_give(small_t *s, void *p, size_t n)
{
    size_t k = n ? (n + 15) / 16 : 1;
    *(void **)p = s->free[k];
    s->free[k] = p;
    s->out--;
}

static void small_end(small_t *s)
{
    if (s->out) {                        /* something is still in use: better lost than used after it is gone */
        CZ_LOGW("oxide", "%u small blocks are left", (unsigned)s->out);
        return;
    }
    for (void *p = s->slabs, *next; p; p = next) {
        next = *(void **)p;
        cz_free(p);
    }
    memset(s, 0, sizeof *s);
}

#include "ahead.inc"

/* For lib.rs, which knows the size of a block (and its old size when it grows). */
void *oxide_take(size_t n)
{
    ahead_t *a = ahead_self();
    if (a)
        return ahead_alloc(a, n);
    launch_t *r = page_vm();
    if (!r || n > SMALL)
        return take(n);
    if (++r->allocations == 0 && cz_should_yield())
        web_js_yield();
    size_t had = r->small.bytes;
    void *p = small_take(&r->small, n);
    r->live += r->small.bytes - had;
    if (r->live > r->peak)
        r->peak = r->live;
    return p;
}

void oxide_give(void *p, size_t n)
{
    ahead_t *a = ahead_self();
    if (a || ahead_has(p)) {
        ahead_give(a ? a : ahead.taken, p, n);
        return;
    }
    launch_t *r = page_vm();
    if (r && n <= SMALL)
        small_give(&r->small, p, n);
    else
        give(p);
}

void *oxide_grow(void *p, size_t old, size_t n)
{
    ahead_t *a = ahead_self();
    if (a && old > SMALL && n > SMALL)
        return cz_private_resize(a->heap, p, n);
    if (!a && !ahead_has(p) && (!page_vm() || (old > SMALL && n > SMALL)))
        return oxide_resize(p, n);
    if (old <= SMALL && n <= SMALL && old && n && (old + 15) / 16 == (n + 15) / 16)
        return p;
    void *q = oxide_take(n);
    if (q) {
        memcpy(q, p, CZ_MIN(old, n));
        oxide_give(p, old);
    }
    return q;
}
