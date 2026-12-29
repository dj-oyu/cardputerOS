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
        if (s->heap)
            cz_private_resize(s->heap, p, 0);
        else
            cz_free(p);
    }
    memset(s, 0, sizeof *s);
}

#include "ahead.inc"

/* ---- the heap of a page's scripts: theirs alone, on whatever core they are.  It grows by blocks that core 0 gets. */
#define PAGE_FIRST (4u << 20)
extern bool cz_private_add(void *, void *, size_t);
extern void *cz_private_release(void *);
extern size_t cz_private_used(void *), cz_private_total(void *);

typedef struct { launch_t *r; size_t n; bool ok; } grow_t;
static void page_grow_here(void *arg)
{
    grow_t *g = arg;
    void *h = g->r->small.heap;
    const size_t need = g->n + g->n / 16 + 4096, more = CZ_MAX(need, CZ_MAX((size_t)PAGE_FIRST, cz_private_total(h) / 2));
    size_t n = more;
    u8 *p = cz_malloc(n);
    if (!p && more > need)
        p = cz_malloc(n = need);
    for (int i = 0; p && i < PAGE_BLOCKS; i++)
        if (!g->r->block[i] && cz_private_add(h, p, n)) {
            g->r->block[i] = p;
            g->ok = true;
            return;
        }
    cz_free(p);
}
static bool page_grow(launch_t *r, size_t n)
{
    grow_t g = { r, n, false };
    web_side_call(page_grow_here, &g);
    return g.ok;
}
static void *page_resize(launch_t *r, void *p, size_t n)
{
    void *q = cz_private_resize(r->small.heap, p, n);
    return q || !n || !page_grow(r, n) ? q : cz_private_resize(r->small.heap, p, n);
}
/* side.c: a copy of something for core 0 */
void *side_block(void *p, size_t n) { return page_resize(current_vm(), p, n); }

/* Core 0, while they rest: blocks that are empty now go back. */
void oxide_page_spare(void)
{
    launch_t *r = current_vm();
    for (void *p; (p = cz_private_release(r->small.heap)) != NULL; ) {
        for (int i = 0; i < PAGE_BLOCKS; i++)
            if (r->block[i] == p)
                r->block[i] = NULL;
        cz_free(p);
    }
}

/* For lib.rs, which knows the size of a block (and its old size when it grows). */
void *oxide_take(size_t n)
{
    ahead_t *a = ahead_self();
    if (a)
        return ahead_alloc(a, n);
    launch_t *r = page_vm();
    if (!r || n > SMALL)
        return take(n);
    if (++r->allocations == 0 && !cz_res_on_worker() && cz_should_yield())
        web_js_yield();
    void *p = small_take(&r->small, n);
    if (!p && page_grow(r, SLAB))
        p = small_take(&r->small, n);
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
