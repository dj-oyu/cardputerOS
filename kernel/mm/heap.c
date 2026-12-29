/* Kernel heap: TLSF (two-level segregated fit) allocator.
 *
 * O(1) malloc/free/memalign: free blocks are kept in 22 x 32 size classes
 * (first level = power of two, second level = 32 linear subdivisions) with
 * two bitmaps to find a non-empty class with a couple of bit scans.
 * Physically adjacent free blocks are always coalesced.
 *
 * Block layout (all blocks 32-byte aligned, sizes multiples of 32):
 *   [hdr 32 bytes][payload ...]
 *   hdr = { prev_phys, size|FREE, req, magic, seq }
 *   free blocks keep {next_free, prev_free} in the first 16 payload bytes.
 * Every pool ends with a zero-size "used" sentinel header so walking to the
 * next physical block never needs a bounds check.
 *
 * Two heaps: the cacheable main heap (one or two pools, see cz_heap_init)
 * and the non-cacheable DMA pool.  Operations are short, O(1), and hold one
 * lock with IRQs masked: worker cores may use the heap too (not cz_alloc_at()).
 * The same code is the heap of ELF apps (CZ_USER_LIB).
 */
#include <cz/kernel.h>
#include <cz/mem.h>
#include <cz/board.h>
#include <string.h>
#ifndef CZ_USER_LIB
#include "../arch/arch.h"
#else                    /* in an ELF app (lib/libcz): one pool, grown by system calls */
#include "ucz.h"
#endif

#define USED_MAGIC   0xC0DEB10Cu
#define FREE_MAGIC   0xF4EEB10Cu
#define SENT_MAGIC   0x5E4710E1u
#define ALIGN_LOG2   5
#define ALIGN        (1u << ALIGN_LOG2)       /* 32 */
#define HDR          32u
#define MIN_BLOCK    64u
#define F_FREE       1u
#define SIZE_MASK    (~(size_t)(ALIGN - 1))

#define SL_LOG2      5
#define SL_COUNT     (1u << SL_LOG2)          /* 32 */
#define FL_SHIFT     (SL_LOG2 + ALIGN_LOG2)   /* 10 */
#define SMALL_BLOCK  (1u << FL_SHIFT)         /* 1024 */
#define FL_MAX       31                       /* blocks < 2 GiB */
#define FL_COUNT     (FL_MAX - FL_SHIFT + 1)  /* 22 */
#define MAX_ALLOC    ((size_t)1 << 30)
#define MAX_POOLS    24          /* 3 are the kernel's; a private heap grows by pools */

typedef struct blk {
    struct blk *prev_phys;
    size_t      size;        /* total incl. header | F_FREE */
    size_t      req;         /* requested bytes (used blocks) */
    u32         magic;
    u32         seq;         /* allocation sequence number (debugging) */
} blk_t;
_Static_assert(sizeof(blk_t) == HDR, "header size");

typedef struct {
    blk_t *next_free, *prev_free;
} freelink_t;

typedef struct {
    u8 *start, *end;         /* [start, end): first block .. end of sentinel */
} pool_t;

typedef struct {
    const char *name;
    u32    fl_bitmap;
    u32    sl_bitmap[FL_COUNT];
    blk_t *heads[FL_COUNT][SL_COUNT];
    pool_t pools[MAX_POOLS];
    int    npools;
    size_t total, used, peak;
    u32    allocs, frees, seq;
} heap_t;

static heap_t main_heap = { .name = "heap" };
#ifndef CZ_USER_LIB
static u32 lock_word;
#define heap_lock()     cz__spin_lock(&lock_word)
#define heap_unlock(f)  cz__spin_unlock(&lock_word, f)
#else
#define heap_lock()     cz_irq_save()
#define heap_unlock(f)  cz_irq_restore(f)
#endif
#ifndef CZ_USER_LIB
static heap_t dma_heap = { .name = "dma" };
static cz_mem_layout_t layout;
#endif

#ifdef CZ_SELFTEST_ESBUILD
/* Global high-water delta during one benchmark, including other OS activity.
 * Do not reset the lifetime peak reported by cz_heap_stats. */
static bool measuring;
static size_t baseline, window_peak;

bool cz_heap_window_begin(void)
{
    cz_irqflags_t f = heap_lock();
    bool available = !measuring;
    if (available) {
        baseline = window_peak = main_heap.used;
        measuring = true;
    }
    heap_unlock(f);
    return available;
}

size_t cz_heap_window_end(void)
{
    cz_irqflags_t f = heap_lock();
    measuring = false;
    size_t delta = window_peak - baseline;
    heap_unlock(f);
    return delta;
}
#endif

static inline void record_peak(heap_t *h)
{
    if (h->used > h->peak) h->peak = h->used;
#ifdef CZ_SELFTEST_ESBUILD
    if (measuring && h == &main_heap && h->used > window_peak) window_peak = h->used;
#endif
}

/* ---- block helpers ---------------------------------------------------------- */
static inline size_t bsize(const blk_t *b) { return b->size & SIZE_MASK; }
static inline bool bfree(const blk_t *b) { return b->size & F_FREE; }
static inline blk_t *bnext(const blk_t *b) { return (blk_t *)((u8 *)b + bsize(b)); }
static inline freelink_t *blink(blk_t *b) { return (freelink_t *)((u8 *)b + HDR); }
static inline void *bpayload(blk_t *b) { return (u8 *)b + HDR; }
static inline blk_t *bfrom(void *p) { return (blk_t *)((u8 *)p - HDR); }

static inline int fls_sz(size_t x) { return 63 - __builtin_clzl(x); }

static inline void mapping(size_t size, int *fl, int *sl)
{
    if (size < SMALL_BLOCK) {
        *fl = 0;
        *sl = (int)(size >> ALIGN_LOG2);
    } else {
        int f = fls_sz(size);
        *sl = (int)((size >> (f - SL_LOG2)) ^ SL_COUNT);
        *fl = f - (FL_SHIFT - 1);
    }
}

/* round up so that every block in the resulting class is >= size */
static inline void mapping_search(size_t size, int *fl, int *sl)
{
    if (size >= SMALL_BLOCK)
        size += ((size_t)1 << (fls_sz(size) - SL_LOG2)) - 1;
    mapping(size, fl, sl);
}

static void insert_free(heap_t *h, blk_t *b)
{
    int fl, sl;
    mapping(bsize(b), &fl, &sl);
    b->size |= F_FREE;
    b->magic = FREE_MAGIC;
    b->req = 0;
    blk_t *head = h->heads[fl][sl];
    blink(b)->next_free = head;
    blink(b)->prev_free = NULL;
    if (head)
        blink(head)->prev_free = b;
    h->heads[fl][sl] = b;
    h->fl_bitmap |= 1u << fl;
    h->sl_bitmap[fl] |= 1u << sl;
}

static void remove_free(heap_t *h, blk_t *b)
{
    int fl, sl;
    mapping(bsize(b), &fl, &sl);
    blk_t *n = blink(b)->next_free, *p = blink(b)->prev_free;
    if (n)
        blink(n)->prev_free = p;
    if (p) {
        blink(p)->next_free = n;
    } else {
        h->heads[fl][sl] = n;
        if (!n) {
            h->sl_bitmap[fl] &= ~(1u << sl);
            if (!h->sl_bitmap[fl])
                h->fl_bitmap &= ~(1u << fl);
        }
    }
    b->size &= ~(size_t)F_FREE;
}

static blk_t *find_suitable(heap_t *h, size_t size)
{
    int fl, sl;
    mapping_search(size, &fl, &sl);
    if (fl >= FL_COUNT)
        return NULL;
    u32 slmap = h->sl_bitmap[fl] & (~0u << sl);
    if (!slmap) {
        u32 flmap = h->fl_bitmap & (~0u << (fl + 1));
        if (!flmap)
            return NULL;
        fl = __builtin_ctz(flmap);
        slmap = h->sl_bitmap[fl];
    }
    sl = __builtin_ctz(slmap);
    return h->heads[fl][sl];
}

static CZ_NORETURN void corrupt(heap_t *h, const char *what, void *p)
{
    blk_t *b = p;
    cz_panic("%s: %s at %p (magic %08x size %zx)", h->name, what, p, b->magic, b->size);
}

/* Split b (not on a free list) so that it is exactly `need` bytes; the tail
 * becomes a free block (merged with a following free block). */
static void split_tail(heap_t *h, blk_t *b, size_t need)
{
    size_t sz = bsize(b);
    if (sz - need < MIN_BLOCK)
        return;
    blk_t *rest = (blk_t *)((u8 *)b + need);
    rest->prev_phys = b;
    rest->size = sz - need;
    rest->seq = 0;
    b->size = need | (b->size & F_FREE);
    blk_t *nx = bnext(rest);
    if (bfree(nx)) {
        remove_free(h, nx);
        rest->size += bsize(nx);
        nx->magic = 0;
        nx = bnext(rest);
    }
    nx->prev_phys = rest;
    insert_free(h, rest);
}

static void *mark_used(heap_t *h, blk_t *b, size_t n)
{
    b->magic = USED_MAGIC;
    b->req = n;
    b->seq = ++h->seq;
    h->used += bsize(b);
    record_peak(h);
    h->allocs++;
    return bpayload(b);
}

static inline size_t block_need(size_t n)
{
    size_t need = CZ_ALIGN_UP(n + HDR, (size_t)ALIGN);
    return need < MIN_BLOCK ? MIN_BLOCK : need;
}

#ifdef CZ_USER_LIB
static bool heap_grow(heap_t *h, size_t need);
#else
static bool heap_grow(heap_t *h, size_t need) { return false; }
#endif

/* a free block of at least size bytes, or NULL */
static blk_t *find_or_grow(heap_t *h, size_t size)
{
    blk_t *b = find_suitable(h, size);
    return b || !heap_grow(h, size) ? b : find_suitable(h, size);
}

/* ---- core operations (IRQs masked by the callers) ---------------------------- */
static void *heap_alloc(heap_t *h, size_t n)
{
    if (n > MAX_ALLOC)
        return NULL;
    size_t need = block_need(n);
    blk_t *b = find_or_grow(h, need);
    if (!b)
        return NULL;
    if (b->magic != FREE_MAGIC)
        corrupt(h, "free list corrupted", b);
    remove_free(h, b);
    split_tail(h, b, need);
    return mark_used(h, b, n);
}

/* Uses n bytes at al, inside b, which is on no list any more. */
static void *carve(heap_t *h, blk_t *b, uintptr_t al, size_t n)
{
    uintptr_t pay = (uintptr_t)bpayload(b);
    if (al != pay) {
        size_t gap = al - pay;
        blk_t *nb = (blk_t *)(al - HDR);
        nb->prev_phys = b;
        nb->size = bsize(b) - gap;
        bnext(nb)->prev_phys = nb;
        b->size = gap;
        insert_free(h, b);             /* b's physical predecessor is used */
        b = nb;
    }
    split_tail(h, b, block_need(n));
    return mark_used(h, b, n);
}

static void *heap_memalign(heap_t *h, size_t align, size_t n)
{
    if (align <= ALIGN)
        return heap_alloc(h, n);
    if (align & (align - 1))
        align = (size_t)1 << (fls_sz(align) + 1);
    if (n > MAX_ALLOC || align > MAX_ALLOC)
        return NULL;
    size_t need = block_need(n);
    blk_t *b = find_or_grow(h, need + align + MIN_BLOCK);
    if (!b)
        return NULL;
    if (b->magic != FREE_MAGIC)
        corrupt(h, "free list corrupted", b);
    remove_free(h, b);
    uintptr_t pay = (uintptr_t)bpayload(b);
    uintptr_t al = CZ_ALIGN_UP(pay, align);
    if (al != pay && al - pay < MIN_BLOCK)
        al += align;                   /* leading gap must hold a free block */
    return carve(h, b, al, n);
}

#ifndef CZ_USER_LIB
static void *heap_alloc_at(heap_t *h, uintptr_t al, size_t n)
{
    if (!al || al & (ALIGN - 1) || n > MAX_ALLOC)
        return NULL;
    size_t need = block_need(n);
    int fl, sl;
    mapping(need, &fl, &sl);           /* the smallest class with blocks of that size */
    for (; fl < (int)FL_COUNT; fl++, sl = 0)
        for (; sl < (int)SL_COUNT; sl++)
            for (blk_t *b = h->heads[fl][sl]; b; b = blink(b)->next_free) {
                uintptr_t pay = (uintptr_t)bpayload(b);
                if (al < pay || al - HDR + need > (uintptr_t)bnext(b))
                    continue;
                if (al != pay && al - pay < MIN_BLOCK)
                    return NULL;
                if (b->magic != FREE_MAGIC)
                    corrupt(h, "free list corrupted", b);
                remove_free(h, b);
                return carve(h, b, al, n);
            }
    return NULL;
}
#endif

static bool in_heap(heap_t *h, const void *p)
{
    for (int i = 0; i < h->npools; i++)
        if ((const u8 *)p >= h->pools[i].start && (const u8 *)p < h->pools[i].end)
            return true;
    return false;
}

static blk_t *checked_block(heap_t *h, void *p)
{
    blk_t *b = bfrom(p);
    if (((uintptr_t)p & (ALIGN - 1)) || !in_heap(h, b))
        cz_panic("%s: free/realloc of non-heap pointer %p", h->name, p);
    if (b->magic != USED_MAGIC || bfree(b))
        cz_panic("%s: %s %p (magic %08x)", h->name,
                 b->magic == FREE_MAGIC ? "double free of" : "bad free of / corrupted block", p, b->magic);
    blk_t *nx = bnext(b);
    if (nx->prev_phys != b)
        corrupt(h, "block overrun (next header clobbered)", nx);
    return b;
}

static void heap_free_block(heap_t *h, blk_t *b)
{
    h->used -= bsize(b);
    h->frees++;
    b->seq = 0;
    blk_t *pv = b->prev_phys;
    if (pv && bfree(pv)) {
        remove_free(h, pv);
        pv->size = bsize(pv) + bsize(b);
        b->magic = 0;
        b = pv;
    }
    blk_t *nx = bnext(b);
    if (bfree(nx)) {
        remove_free(h, nx);
        b->size = bsize(b) + bsize(nx);
        nx->magic = 0;
    }
    bnext(b)->prev_phys = b;
    insert_free(h, b);
}

static void heap_add_pool(heap_t *h, uintptr_t start, uintptr_t end)
{
    uintptr_t s = CZ_ALIGN_UP(start, (uintptr_t)ALIGN);
    uintptr_t e = CZ_ALIGN_DOWN(end, (uintptr_t)ALIGN);
    if (e <= s || e - s < 4 * MIN_BLOCK || h->npools >= MAX_POOLS)
        return;
    blk_t *first = (blk_t *)s;
    blk_t *sent = (blk_t *)(e - HDR);
    first->prev_phys = NULL;
    first->size = (uintptr_t)sent - s;
    first->seq = 0;
    sent->prev_phys = first;
    sent->size = 0;
    sent->req = 0;
    sent->magic = SENT_MAGIC;
    sent->seq = 0;
    insert_free(h, first);
    h->pools[h->npools].start = (u8 *)s;
    h->pools[h->npools].end = (u8 *)e;
    h->npools++;
    h->total += bsize(first);
}

#if defined(CZ_OXIDE_WORKERS) || defined(CZ_WEB) || defined(CZ_SELFTEST)
// A single owner, allocated and released as one block by the parent.
void *cz_private_heap_init(void *base,size_t bytes)
{
    heap_t *h=base;
    memset(h,0,sizeof(*h));
    h->name="worker";
    heap_add_pool(h,(uintptr_t)(h+1),(uintptr_t)base+bytes);
    return h;
}
void *cz_private_resize(void *heap,void *p,size_t n)
{
    heap_t *h=heap;
    if (!p) return heap_alloc(h,n);
    blk_t *b=bfrom(p);
    if (!n) { heap_free_block(h,b); return NULL; }
    if (n<=bsize(b)-HDR) { b->req=n; return p; }
    void *q=heap_alloc(h,n);
    if (q) { memcpy(q,p,b->req); heap_free_block(h,b); }
    return q;
}
size_t cz_private_peak(void *heap) { return ((heap_t *)heap)->peak; }
size_t cz_private_used(void *heap) { return ((heap_t *)heap)->used; }
size_t cz_private_total(void *heap) { return ((heap_t *)heap)->total; }
// More room, a block of its own.  False: it has too many already.
bool cz_private_add(void *heap,void *base,size_t bytes)
{
    heap_t *h=heap;
    int n=h->npools;
    heap_add_pool(h,(uintptr_t)base,(uintptr_t)base+bytes);
    return h->npools>n;
}
// A block that cz_private_add() was given and that is empty: it is no longer part of the heap.  NULL: there is none.
void *cz_private_release(void *heap)
{
    heap_t *h=heap;
    for (int i=h->npools-1; i>0; i--) {
        blk_t *b=(blk_t *)h->pools[i].start;
        if (!bfree(b) || bnext(b)!=(blk_t *)(h->pools[i].end-HDR)) continue;
        remove_free(h,b);
        h->total-=bsize(b);
        h->pools[i]=h->pools[--h->npools];
        return b;
    }
    return NULL;
}
// Gives up the free block at the end. Returns how many bytes from base are still in use.
size_t cz_private_trim(void *heap)
{
    heap_t *h=heap;
    blk_t *b=((blk_t *)(h->pools[0].end-HDR))->prev_phys;
    if (bfree(b) && b->prev_phys) {
        remove_free(h,b);
        h->total-=bsize(b);
        b->size=b->req=0;
        b->magic=SENT_MAGIC;
        h->pools[0].end=(u8 *)b+HDR;
    }
    return (size_t)(h->pools[0].end-(u8 *)heap);
}
#endif

#ifdef CZ_USER_LIB
/* The new pages follow the pool: its end marker becomes a block with them, which is then freed. */
static bool heap_grow(heap_t *h, size_t need)
{
    need += need / SL_COUNT + 4 * MIN_BLOCK;            /* find_suitable() rounds up */
    size_t n = CZ_ALIGN_UP(need, (size_t)256 * 1024);
    u8 *m = cz__u_grow(n);
    if (!m && !(m = cz__u_grow(n = CZ_ALIGN_UP(need, (size_t)4096))))
        return false;
    if (!h->npools) {
        heap_add_pool(h, (uintptr_t)m, (uintptr_t)m + n);
        return true;
    }
    blk_t *b = (blk_t *)(h->pools[0].end - HDR);
    b->size = n;
    b->magic = USED_MAGIC;
    blk_t *sent = bnext(b);
    memset(sent, 0, sizeof(*sent));
    sent->prev_phys = b;
    sent->magic = SENT_MAGIC;
    h->pools[0].end += n;
    h->total += n;
    h->used += n;
    h->frees--;
    heap_free_block(h, b);
    return true;
}

static heap_t *heap_of(void *p) { return &main_heap; }
#else
static heap_t *heap_of(void *p)
{
    if ((uintptr_t)p >= CZ_DMA_BASE && (uintptr_t)p < CZ_DMA_BASE + CZ_DMA_SIZE)
        return &dma_heap;
    return &main_heap;
}

/* ---- public API ----------------------------------------------------------------- */
void cz_heap_init(void)
{
    extern u8 __image_start[], __heap_start[];
    uintptr_t ram = cz_arm_ram_size();
    bool hw = cz_platform() == CZ_PLATFORM_HW;
    if (!ram)
        ram = hw ? CZ_DMA_BASE + CZ_DMA_SIZE : CZ_PV_BASE + CZ_PV_SIZE;   /* mailbox failed: be conservative */
    if (ram < CZ_DMA_BASE + CZ_DMA_SIZE || (!hw && ram < CZ_PV_BASE + CZ_PV_SIZE))
        cz_panic("ARM RAM is only %u MiB: the DMA pool (0x%lx) would be in GPU memory; "
                 "set gpu_mem=64 (max) and start_x=1 in config.txt", (unsigned)(ram >> 20),
                 (unsigned long)CZ_DMA_BASE);
    memset(&layout, 0, sizeof(layout));
    layout.ram_size = ram;
    layout.image_start = (uintptr_t)__image_start;
    layout.image_end = (uintptr_t)__heap_start;
    layout.heap_start = (uintptr_t)__heap_start;
    layout.heap_end = CZ_HEAP_END;
    layout.dma_start = CZ_DMA_BASE;
    layout.dma_end = CZ_DMA_BASE + CZ_DMA_SIZE;
    if (hw) {
        uintptr_t e = CZ_ALIGN_DOWN(ram, (uintptr_t)(2u << 20));   /* MMU maps 2 MiB blocks */
        if (e > CZ_PV_BASE) {
            layout.heap2_start = CZ_PV_BASE;
            layout.heap2_end = e;
        }
    } else {
        layout.pv_start = CZ_PV_BASE;
        layout.pv_end = CZ_PV_BASE + CZ_PV_SIZE;
    }
    heap_add_pool(&main_heap, layout.heap_start, layout.heap_end);
    if (layout.heap2_end)
        heap_add_pool(&main_heap, layout.heap2_start, layout.heap2_end);
    heap_add_pool(&dma_heap, layout.dma_start, layout.dma_end);
}

void cz_mem_layout(cz_mem_layout_t *out) { *out = layout; }
#endif

#ifdef CZ_USER_LIB
#define cz__core0_only(what) ((void)0)   /* an app has no other core */
#endif

#ifdef CZ_FRAME_STATS
/* Test build only. All users of the main heap, including non-JS tasks. */
volatile size_t cz_frame_heap_calls;
cz_thread_t *cz_frame_threads[2];
volatile size_t cz_frame_thread_calls[2];
static void count_frame_alloc(void)
{
    cz_frame_heap_calls++;
    if (cz_frame_threads[0]) {
        cz_thread_t *self=cz_thread_self();
        for (int i=0; i<2; i++)
            if (self == cz_frame_threads[i]) cz_frame_thread_calls[i]++;
    }
}
#endif

void *cz_malloc(size_t size)
{
    cz_irqflags_t f = heap_lock();
    void *p = heap_alloc(&main_heap, size);
#ifdef CZ_FRAME_STATS
    if (p) count_frame_alloc();
#endif
    heap_unlock(f);
    return p;
}

void cz_free(void *p)
{
    if (!p)
        return;
    heap_t *h = heap_of(p);
    cz_irqflags_t f = heap_lock();
    heap_free_block(h, checked_block(h, p));
    heap_unlock(f);
}

void *cz_memalign(size_t align, size_t size)
{
    cz_irqflags_t f = heap_lock();
    void *p = heap_memalign(&main_heap, align, size);
#ifdef CZ_FRAME_STATS
    if (p) count_frame_alloc();
#endif
    heap_unlock(f);
    return p;
}

#ifndef CZ_USER_LIB
void *cz_alloc_at(uintptr_t addr, size_t size)
{
    cz__core0_only("cz_alloc_at()");
    cz_irqflags_t f = heap_lock();
    void *p = heap_alloc_at(&main_heap, addr, size);
#ifdef CZ_FRAME_STATS
    if (p) count_frame_alloc();
#endif
    heap_unlock(f);
    return p;
}
#endif

void *cz_calloc(size_t n, size_t size)
{
    if (size && n > (size_t)-1 / size)
        return NULL;
    void *p = cz_malloc(n * size);
    if (p)
        memset(p, 0, n * size);
    return p;
}

size_t cz_malloc_usable_size(void *p)
{
    if (!p)
        return 0;
    heap_t *h = heap_of(p);
    cz_irqflags_t f = heap_lock();
    size_t n = bsize(checked_block(h, p)) - HDR;
    heap_unlock(f);
    return n;
}

void *cz_realloc(void *p, size_t size)
{
    if (!p)
        return cz_malloc(size);
    if (!size) {
        cz_free(p);
        return NULL;
    }
    if (size > MAX_ALLOC)
        return NULL;
    heap_t *h = heap_of(p);
    cz_irqflags_t f = heap_lock();
#ifdef CZ_FRAME_STATS
    count_frame_alloc();
#endif
    blk_t *b = checked_block(h, p);
    size_t need = block_need(size);
    size_t cur = bsize(b);
    if (need > cur) {
        /* grow in place into a free successor */
        blk_t *nx = bnext(b);
        if (bfree(nx) && cur + bsize(nx) >= need) {
            remove_free(h, nx);
            nx->magic = 0;
            b->size = cur + bsize(nx);
            bnext(b)->prev_phys = b;
            h->used += bsize(b) - cur;
            cur = bsize(b);
        }
    }
    if (need <= cur) {
        split_tail(h, b, need);
        h->used -= cur - bsize(b);
        record_peak(h);
        b->req = size;
        heap_unlock(f);
        return p;
    }
    size_t old = b->req;
    void *n = heap_alloc(h, size);
    heap_unlock(f);
    if (!n)
        return NULL;
    memcpy(n, p, old < size ? old : size);
    cz_free(p);
    return n;
}

#ifndef CZ_USER_LIB
void *cz_dma_alloc(size_t size, size_t align)
{
    cz_irqflags_t f = heap_lock();
    void *p = heap_memalign(&dma_heap, align < ALIGN ? ALIGN : align, size);
    heap_unlock(f);
    return p;
}

void cz_dma_free(void *p) { cz_free(p); }
#endif

static void stats_of(heap_t *h, cz_heap_stats_t *st)
{
    cz_irqflags_t f = heap_lock();
    st->total = h->total;
    st->used = h->used;
    st->free = h->total - h->used;
    st->peak_used = h->peak;
    st->allocs = h->allocs;
    st->frees = h->frees;
    size_t largest = 0;
    if (h->fl_bitmap) {
        int fl = 31 - __builtin_clz(h->fl_bitmap);
        int sl = 31 - __builtin_clz(h->sl_bitmap[fl]);
        for (blk_t *b = h->heads[fl][sl]; b; b = blink(b)->next_free)
            if (bsize(b) > largest)
                largest = bsize(b);
    }
    heap_unlock(f);
    st->largest_free = largest > HDR ? largest - HDR : 0;
}

void cz_heap_stats(cz_heap_stats_t *st) { stats_of(&main_heap, st); }
#ifndef CZ_USER_LIB
void cz_dma_stats(cz_heap_stats_t *st) { stats_of(&dma_heap, st); }
#endif

/* ---- consistency check ------------------------------------------------------------ */
#define CHK(cond, what, at) do { if (!(cond)) { err = what; bad = (void *)(at); goto fail; } } while (0)

static int check_heap(heap_t *h)
{
    const char *err = NULL;
    void *bad = NULL;
    size_t used = 0, nfree_phys = 0, nfree_list = 0;
    for (int i = 0; i < h->npools; i++) {
        blk_t *prev = NULL;
        blk_t *b = (blk_t *)h->pools[i].start;
        blk_t *sent = (blk_t *)(h->pools[i].end - HDR);
        for (;;) {
            CHK((u8 *)b >= h->pools[i].start && b <= sent, "block outside pool", b);
            CHK(b->prev_phys == prev, "prev_phys link broken", b);
            if (b == sent) {
                CHK(b->magic == SENT_MAGIC && b->size == 0, "pool sentinel clobbered", b);
                break;
            }
            size_t sz = bsize(b);
            CHK(sz >= MIN_BLOCK && (sz & (ALIGN - 1)) == 0 && (u8 *)b + sz <= (u8 *)sent,
                "bad block size", b);
            if (bfree(b)) {
                CHK(b->magic == FREE_MAGIC, "free block magic", b);
                CHK(!prev || !bfree(prev), "adjacent free blocks not merged", b);
                int fl, sl;
                mapping(sz, &fl, &sl);
                CHK(h->sl_bitmap[fl] & (1u << sl), "free block class not in bitmap", b);
                nfree_phys++;
            } else {
                CHK(b->magic == USED_MAGIC, "used block magic (overrun from previous block?)", b);
                CHK(b->req <= sz - HDR, "requested size larger than block", b);
                used += sz;
            }
            prev = b;
            b = bnext(b);
        }
    }
    for (int fl = 0; fl < FL_COUNT; fl++) {
        CHK(!!(h->fl_bitmap & (1u << fl)) == !!h->sl_bitmap[fl], "first level bitmap mismatch", (uintptr_t)fl);
        for (int sl = 0; sl < (int)SL_COUNT; sl++) {
            blk_t *b = h->heads[fl][sl];
            CHK(!!b == !!(h->sl_bitmap[fl] & (1u << sl)), "second level bitmap mismatch", b);
            blk_t *p = NULL;
            for (; b; p = b, b = blink(b)->next_free) {
                CHK(in_heap(h, b), "free list points outside heap", b);
                CHK(b->magic == FREE_MAGIC && bfree(b), "used block on free list", b);
                CHK(blink(b)->prev_free == p, "free list back link broken", b);
                int f2, s2;
                mapping(bsize(b), &f2, &s2);
                CHK(f2 == fl && s2 == sl, "free block in wrong size class", b);
                CHK(++nfree_list <= nfree_phys, "free list longer than free blocks (cycle?)", b);
            }
        }
    }
    CHK(nfree_list == nfree_phys, "free block missing from free lists", NULL);
    CHK(used == h->used, "used byte counter mismatch", (uintptr_t)used);
    return 0;
fail:
    CZ_LOGE("heap", "%s: CORRUPTION: %s (%p)", h->name, err, bad);
    return -CZ_EIO;
}

int cz_heap_check(void)
{
    cz_irqflags_t f = heap_lock();
    int r = check_heap(&main_heap);
#ifndef CZ_USER_LIB
    r = check_heap(&dma_heap) ? -CZ_EIO : r;
#endif
    heap_unlock(f);
    return r;
}
