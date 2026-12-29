/* Memory management API. */
#pragma once
#include <cz/types.h>

/* General purpose heap (cacheable): TLSF allocator, O(1) malloc/free,
 * 32-byte aligned results, 32-byte header per allocation.  Thread safe; the
 * operations mask IRQs briefly, so they also work with IRQs masked (still
 * avoid allocating in IRQ handlers).  Bad/double frees panic.             */
void *cz_malloc(size_t size);
void *cz_calloc(size_t n, size_t size);
void *cz_realloc(void *p, size_t size);
void  cz_free(void *p);
void *cz_memalign(size_t align, size_t size);
/* These bytes and no others (addr: a multiple of 32), for code that is linked to an address; NULL if any is in use.  The heap
 * fills from below, so its upper end is free the longest.  Not for small pieces: it looks at all free blocks that are as large. */
void *cz_alloc_at(uintptr_t addr, size_t size);

typedef struct {
    size_t total, used, free, largest_free, peak_used;
    u32    allocs, frees;
} cz_heap_stats_t;
void cz_heap_stats(cz_heap_stats_t *st);          /* main heap */
#ifdef CZ_SELFTEST_ESBUILD
bool cz_heap_window_begin(void);
size_t cz_heap_window_end(void);
#endif
void cz_dma_stats(cz_heap_stats_t *st);           /* DMA pool  */
/* Walk the main heap and the DMA pool and verify every block header, the
 * physical chain and the free lists.  Returns 0 if consistent, -CZ_EIO on
 * corruption (details are logged).  O(number of blocks). */
int  cz_heap_check(void);
/* Usable size of an allocation (>= requested size). */
size_t cz_malloc_usable_size(void *p);

/* Physical memory layout decided at boot (ARM RAM size from the firmware
 * mailbox, tag 0x00010005).  See docs/modules/kernel.md.  End addresses are
 * exclusive; unused ranges are 0. */
typedef struct {
    uintptr_t ram_size;                   /* ARM-visible RAM (0..ram_size)      */
    uintptr_t image_start, image_end;     /* kernel image + boot stacks + PTs   */
    uintptr_t heap_start, heap_end;       /* main heap, region 1                */
    uintptr_t heap2_start, heap2_end;     /* main heap, region 2 (HW only: RAM above the DMA pool) */
    uintptr_t dma_start, dma_end;         /* non-cacheable DMA pool             */
    uintptr_t pv_start, pv_end;           /* PV window (QEMU/emulator only)     */
} cz_mem_layout_t;
void cz_mem_layout(cz_mem_layout_t *out);

/* DMA-safe memory from the non-cacheable pool at CZ_DMA_BASE.
 * Returned pointers are physical == virtual; use CZ_PHYS_TO_BUS() for DMA
 * engines.  align must be a power of two (>= 32 recommended for DMA CBs). */
/* VideoCore bus address for DMA-pool pointers (L2-uncached 0xC0000000
 * alias).  All V3D/VCHIQ-visible buffers must go through this. */
#define CZ_DMA_BUS(p)       CZ_PHYS_TO_BUS(p)

void *cz_dma_alloc(size_t size, size_t align);
void  cz_dma_free(void *p);

/* Cache maintenance for DMA on cacheable buffers (by virtual address range). */
void cz_dcache_clean(const void *addr, size_t len);       /* write back      */
void cz_dcache_invalidate(void *addr, size_t len);        /* discard         */
void cz_dcache_clean_invalidate(const void *addr, size_t len);
/* Make code just written to [addr, addr+len) executable: cleans the data
 * cache to the point of unification and invalidates the instruction cache
 * for the range, on every core (loaders: services/elf). */
void cz_icache_sync(const void *addr, size_t len);
/* Heap memory is not executable.  A loader or compiler of the kernel allows it
 * for its code with cz_exec_add(), and takes that back with the same range
 * before it frees the memory.  Counted, in units of 2 MiB (4 KiB below 16 MiB):
 * the neighbours in the same block become executable too.  Never for code at
 * EL0.  Thread context or an Oxide worker VM. */
void cz_exec_add(const void *addr, size_t len);
void cz_exec_remove(const void *addr, size_t len);
